"""Flash layout helpers for the Shipwright installer: partition table parse and
recognition (plan 2.7, S2), app image acceptance (plan 2.8), flash reads.

Everything here is read-only. The one flash write path is tools/safe_write.py.
Pure stdlib, no serial access: the caller supplies a `runner` (see RunnerError).
"""
from __future__ import annotations

import hashlib
import os
import re
import struct
import tempfile
from dataclasses import dataclass, field
from typing import Dict, List, Optional

FLASH_SIZE = 16 * 1024 * 1024
TABLE_OFFSET = 0x8000
TABLE_SIZE = 0x1000
MIN_WRITE_OFFSET = 0x9000  # S2: nothing below this is ever written
SECTOR = 0x1000
CHUNK = 0x100000  # 1 MB pieces for reads and image writes
CHIP_ID_ESP32S3 = 9
CHIP_ID_ESP32C3 = 5
BOARD = "x4c"
SHIPWRIGHT_MARKER = b"SHIPWRIGHT-BOARD-V1:x4c;"

TYPE_APP = 0x00
TYPE_DATA = 0x01
SUB_APP_FACTORY = 0x00
SUB_APP_OTA0 = 0x10
SUB_APP_OTA1 = 0x11
SUB_APP_TEST = 0x20
SUB_DATA_OTA = 0x00
SUB_DATA_NVS = 0x02


class RunnerError(Exception):
    """A tool invocation (esptool or the eFuse reader) failed or was interrupted."""


class ImageError(Exception):
    """An app image failed acceptance."""


class TableError(Exception):
    """The partition table could not be parsed."""


# ---------------------------------------------------------------- flash reads
def read_flash(runner, offset: int, size: int, retries: int = 3) -> bytes:
    """Read [offset, offset+size) through the injectable runner; retry runner errors."""
    last: Optional[Exception] = None
    for _ in range(max(1, retries)):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "r.bin")
            try:
                runner.run_esptool(["read-flash", hex(offset), hex(size), path])
                with open(path, "rb") as f:
                    data = f.read()
            except (RunnerError, OSError) as e:
                last = e
                continue
        if len(data) == size:
            return data
        last = RunnerError("short read at %s: %d of %d bytes" % (hex(offset), len(data), size))
    raise RunnerError("read of %s+%s failed after %d tries: %s" % (hex(offset), hex(size), retries, last))


# ------------------------------------------------------------ partition table
@dataclass(frozen=True)
class Partition:
    name: str
    type: int
    subtype: int
    offset: int
    size: int
    flags: int = 0

    @property
    def end(self) -> int:
        return self.offset + self.size


@dataclass
class PartitionTable:
    entries: List[Partition]
    md5_present: bool
    md5_ok: bool
    raw: bytes = b""

    def find(self, name: str) -> Optional[Partition]:
        for p in self.entries:
            if p.name == name:
                return p
        return None

    def otadata(self) -> Optional[Partition]:
        for p in self.entries:
            if p.type == TYPE_DATA and p.subtype == SUB_DATA_OTA:
                return p
        return None

    def banks(self) -> Dict[int, Partition]:
        """{0: ota_0 partition, 1: ota_1 partition} for whichever exist."""
        out: Dict[int, Partition] = {}
        for p in self.entries:
            if p.type == TYPE_APP and p.subtype == SUB_APP_OTA0:
                out[0] = p
            elif p.type == TYPE_APP and p.subtype == SUB_APP_OTA1:
                out[1] = p
        return out


def parse_table(data: bytes) -> PartitionTable:
    """Parse the 0x1000-byte table region (entries, then the MD5 line)."""
    if len(data) < 32:
        raise TableError("partition table region too short")
    entries: List[Partition] = []
    md5_present = False
    md5_ok = False
    pos = 0
    while pos + 32 <= len(data):
        raw = data[pos:pos + 32]
        if raw == b"\xff" * 32:
            break
        if raw[0:2] == b"\xeb\xeb":
            md5_present = True
            md5_ok = raw[2:16] == b"\xff" * 14 and raw[16:32] == hashlib.md5(data[:pos]).digest()
            break
        magic, ptype, sub, off, size, label, flags = struct.unpack("<HBBII16sI", raw)
        if magic != 0x50AA:
            raise TableError("bad partition entry magic at table offset %d" % pos)
        name = label.split(b"\x00", 1)[0].decode("ascii", "replace")
        entries.append(Partition(name, ptype, sub, off, size, flags))
        pos += 32
    return PartitionTable(entries, md5_present, md5_ok, bytes(data))


def encode_table(entries: List[Partition]) -> bytes:
    """Build a 0x1000 table region with a valid MD5 line (used by tests and tooling)."""
    body = b"".join(
        struct.pack("<HBBII16sI", 0x50AA, p.type, p.subtype, p.offset, p.size, p.name.encode("ascii"), p.flags)
        for p in entries
    )
    md5 = b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(body).digest()
    return (body + md5).ljust(TABLE_SIZE, b"\xff")


def recognise_dual_ota(table: PartitionTable, image_size: int = 0) -> List[str]:
    """Problems that make the table not a 'recognised dual-OTA' layout (S2). Empty list = recognised."""
    problems: List[str] = []
    if not table.md5_present:
        problems.append("partition table has no MD5 line")
    elif not table.md5_ok:
        problems.append("partition table MD5 does not match its entries")
    otas = [p for p in table.entries if p.type == TYPE_DATA and p.subtype == SUB_DATA_OTA]
    if len(otas) != 1:
        problems.append("expected exactly one otadata partition, found %d" % len(otas))
    elif otas[0].size != 0x2000:
        problems.append("otadata size is %s, expected 0x2000" % hex(otas[0].size))
    apps = [p for p in table.entries if p.type == TYPE_APP]
    subs = sorted(p.subtype for p in apps)
    if any(p.subtype in (SUB_APP_FACTORY, SUB_APP_TEST) for p in apps):
        problems.append("factory or test app partition present")
    if subs != [SUB_APP_OTA0, SUB_APP_OTA1]:
        problems.append("expected exactly two app partitions (ota_0, ota_1), found subtypes %s" % [hex(s) for s in subs])
    for p in table.entries:
        if p.size == 0 or p.end > FLASH_SIZE:
            problems.append("partition %s lies outside the 16 MB flash or is empty" % p.name)
        if p.offset < MIN_WRITE_OFFSET:
            problems.append("partition %s overlaps the bootloader/table area" % p.name)
    ents = sorted(table.entries, key=lambda p: p.offset)
    for a, b in zip(ents, ents[1:]):
        if a.end > b.offset:
            problems.append("partitions %s and %s overlap" % (a.name, b.name))
    if image_size:
        for idx, p in table.banks().items():
            if p.size < image_size:
                problems.append("bank app%d (%s bytes) is smaller than the image (%s bytes)" % (idx, p.size, image_size))
    return problems


# ----------------------------------------------------------------- app images
_TAG_RE = re.compile(rb"(CROSSPOINT|SHIPWRIGHT)-BOARD-V1:([A-Za-z0-9_]+);")


@dataclass
class ImageInfo:
    length: int
    chip_id: int
    tags: List[str] = field(default_factory=list)  # e.g. ["CROSSPOINT:x4c"]
    shipwright_markers: int = 0  # exact SHIPWRIGHT-BOARD-V1:x4c; occurrences
    version: str = ""

    @property
    def is_shipwright(self) -> bool:
        return self.chip_id == CHIP_ID_ESP32S3 and self.shipwright_markers >= 1


def image_extent(buf) -> Optional[int]:
    """Length of the image in `buf` (header, segments, checksum, appended sha256).

    None when `buf` is too short to tell yet; ImageError when it is not an app image.
    """
    if len(buf) < 1:
        return None
    if buf[0] != 0xE9:
        raise ImageError("bad image magic 0x%02x (expected 0xe9)" % buf[0])
    if len(buf) < 24:
        return None
    nseg = buf[1]
    if nseg == 0 or nseg > 16:
        raise ImageError("implausible segment count %d" % nseg)
    pos = 24
    for _ in range(nseg):
        if len(buf) < pos + 8:
            return None
        seglen = struct.unpack_from("<I", buf, pos + 4)[0]
        if seglen > 0x1000000:
            raise ImageError("implausible segment length")
        pos += 8 + seglen
    end = (pos | 15) + 1
    if buf[23] == 1:
        end += 32
    if len(buf) < end:
        return None
    return end


def xor_reduce(b: bytes) -> int:
    """XOR of all bytes (fast: folds a big integer in halves)."""
    if not b:
        return 0
    n = 1
    while n < len(b):
        n *= 2
    x = int.from_bytes(bytes(b).ljust(n, b"\0"), "little")
    while n > 1:
        n //= 2
        x = (x & ((1 << (8 * n)) - 1)) ^ (x >> (8 * n))
    return x


def check_image(data: bytes, max_size: Optional[int] = None, expect_chip: Optional[int] = None,
                require_one_marker: bool = False) -> ImageInfo:
    """Image acceptance (plan 2.8): magic, chip id, checksum, appended sha256, size, marker count."""
    if max_size is not None and len(data) > max_size:
        raise ImageError("image is %d bytes, larger than the bank (%d bytes)" % (len(data), max_size))
    ext = image_extent(data)
    if ext is None:
        raise ImageError("image is truncated")
    nseg = data[1]
    chip = struct.unpack_from("<H", data, 12)[0]
    if expect_chip is not None and chip != expect_chip:
        raise ImageError("image chip id is %d, expected %d (ESP32-S3)" % (chip, expect_chip))
    if data[23] != 1:
        raise ImageError("image has no appended sha256")
    pos = 24
    csum = 0xEF
    for _ in range(nseg):
        seglen = struct.unpack_from("<I", data, pos + 4)[0]
        csum ^= xor_reduce(data[pos + 8:pos + 8 + seglen])
        pos += 8 + seglen
    cs_pos = pos | 15
    if data[cs_pos] != csum:
        raise ImageError("image checksum mismatch")
    if hashlib.sha256(data[:cs_pos + 1]).digest() != data[cs_pos + 1:ext]:
        raise ImageError("image appended sha256 mismatch")
    body = bytes(data[:ext])
    tags = ["%s:%s" % (m.group(1).decode(), m.group(2).decode()) for m in _TAG_RE.finditer(body)]
    markers = body.count(SHIPWRIGHT_MARKER)
    if require_one_marker and markers != 1:
        raise ImageError("expected exactly one %s marker, found %d" % (SHIPWRIGHT_MARKER.decode(), markers))
    version = ""
    if ext >= 32 + 48 and struct.unpack_from("<I", data, 32)[0] == 0xABCD5432:
        version = data[32 + 16:32 + 48].split(b"\x00", 1)[0].decode("ascii", "replace")
    return ImageInfo(ext, chip, tags, markers, version)


@dataclass
class BankInfo:
    index: int
    part: Partition
    state: str  # "image" | "empty" | "invalid"
    info: Optional[ImageInfo] = None
    error: str = ""
    data: bytes = b""  # the image extent, when state == "image" or checksum failed after a full read

    @property
    def bootable(self) -> bool:
        """Holds a valid image that this chip (ESP32-S3) can boot."""
        return self.state == "image" and self.info is not None and self.info.chip_id == CHIP_ID_ESP32S3

    @property
    def shipwright(self) -> bool:
        return self.state == "image" and self.info is not None and self.info.is_shipwright

    def describe(self) -> str:
        if self.state != "image" or self.info is None:
            return "%s%s" % (self.state, (": " + self.error) if self.error else "")
        i = self.info
        return "chip id %d, %d bytes, tags %s%s" % (i.chip_id, i.length, ",".join(i.tags) or "none",
                                                      (", version " + i.version) if i.version else "")


def inspect_bank(runner, index: int, part: Partition) -> BankInfo:
    """Read a bank's image (1 MB at a time until its extent is known) and run acceptance, no chip rule."""
    # ponytail: reads the whole image over serial (a few MB), upgrade: hash only the first and last chunk if this proves slow
    buf = bytearray()
    try:
        while True:
            n = min(CHUNK, part.size - len(buf))
            if n <= 0:
                return BankInfo(index, part, "invalid", error="image runs past the end of the bank")
            buf += read_flash(runner, part.offset + len(buf), n)
            ext = image_extent(buf)
            if ext is not None:
                data = bytes(buf[:ext])
                return BankInfo(index, part, "image", check_image(data), data=data)
    except ImageError as e:
        if len(buf) and buf[0] == 0xFF and all(b == 0xFF for b in buf[:64]):
            return BankInfo(index, part, "empty")
        return BankInfo(index, part, "invalid", error=str(e))
