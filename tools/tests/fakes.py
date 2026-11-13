"""FakeFlash: a 16 MB bytearray behind the same runner interface the installer uses.

The runner replaces esptool and the eFuse reader. It can fail at a given write call or flash offset
(power loss: the target sectors are erased and only `tear` bytes get programmed), return flaky reads,
and report a configurable chip, flash, PSRAM, security and eFuse state.
"""
import hashlib
import os
import random
import struct
import zlib

import otadata
from ptable import FLASH_SIZE, Partition, RunnerError, encode_table

SW_MARKER = b"SHIPWRIGHT-BOARD-V1:x4c;"
CP_MARKER = b"CROSSPOINT-BOARD-V1:x4c;"

# The real device table (plan 2.7). Its MD5 line is b32dcdb83b1674af27768c92b1f88a62.
REAL_ENTRIES = [
    Partition("nvs", 1, 0x02, 0x009000, 0x005000),
    Partition("otadata", 1, 0x00, 0x00E000, 0x002000),
    Partition("app0", 0, 0x10, 0x010000, 0x640000),
    Partition("app1", 0, 0x11, 0x650000, 0x640000),
    Partition("spiffs", 1, 0x82, 0xC90000, 0x360000),
    Partition("coredump", 1, 0x03, 0xFF0000, 0x010000),
]
APP0 = 0x10000
APP1 = 0x650000
OTADATA = 0xE000
NVS = 0x9000
BANK_SIZE = 0x640000


def build_image(chip_id=9, size=200_000, markers=(CP_MARKER,), version="1.0.0", seed=1, hash_appended=True,
                bad_checksum=False, bad_sha=False, magic=0xE9):
    """A structurally valid ESP app image: header, app desc + markers segment, data segment, checksum, sha256."""
    rnd = random.Random(seed)
    desc = struct.pack("<II8s32s32s16s16s", 0xABCD5432, 0, b"", version.encode(), b"fake".ljust(32, b"\0"), b"", b"")
    seg0 = desc + b"".join(m + b"\0" for m in markers)
    seg0 += b"\0" * (-len(seg0) % 4)
    seg1 = rnd.randbytes(max(16, size - len(seg0) - 64))
    seg1 += b"\0" * (-len(seg1) % 4)
    header = bytearray(24)
    header[0] = magic
    header[1] = 2
    struct.pack_into("<I", header, 4, 0x40380000)
    struct.pack_into("<H", header, 12, chip_id)
    header[23] = 1 if hash_appended else 0
    body = bytes(header)
    for load, seg in ((0x3C020020, seg0), (0x3FC90000, seg1)):
        body += struct.pack("<II", load, len(seg)) + seg
    # independent of ptable.xor_reduce, so a bug there cannot hide itself
    csum = _xor_fast(seg1, _xor_fast(seg0, 0xEF))
    pad = (-(len(body) + 1)) % 16
    body += b"\0" * pad + bytes([csum ^ 1 if bad_checksum else csum])
    if hash_appended:
        digest = hashlib.sha256(body).digest()
        if bad_sha:
            digest = bytes([digest[0] ^ 1]) + digest[1:]
        body += digest
    return body


def _xor_fast(b, init):
    # independent of ptable.xor_reduce: 8-byte words via struct, then fold
    n8 = len(b) // 8 * 8
    x = 0
    for (w,) in struct.iter_unpack("<Q", b[:n8]):
        x ^= w
    for i in range(8):
        init ^= (x >> (8 * i)) & 0xFF
    for v in b[n8:]:
        init ^= v
    return init


def efuse_text(overrides=None):
    fields = {
        "DIS_DOWNLOAD_MODE": 0, "DIS_USB_SERIAL_JTAG": 0, "DIS_USB_SERIAL_JTAG_DOWNLOAD_MODE": 0,
        "DIS_FORCE_DOWNLOAD": 0, "SECURE_BOOT_EN": 0, "SPI_BOOT_CRYPT_CNT": 0, "STRAP_JTAG_SEL": 0,
        "USB_PHY_SEL": 0,
    }
    fields.update(overrides or {})
    lines = ["Security fuses:"]
    for k, v in fields.items():
        if k == "SPI_BOOT_CRYPT_CNT":
            lines.append("%s (BLOCK0)  Enables flash encryption when 1 or 3 bits are set  = %s R/W (0b%s)"
                         % (k, "Disable" if v == 0 else "Enable", format(v, "03b")))
        else:
            lines.append("%s (BLOCK0)  some description of the fuse  = %s R/W (0b%d)" % (k, bool(v), v))
    lines.append("USER_DATA (BLOCK3)  User data  = 58 34 43 00 R/W")
    return "\n".join(lines) + "\n"


class FakeFlash:
    def __init__(self, app0=None, app1=None, ota=((5, otadata.STATE_VALID), (4, otadata.STATE_UNDEFINED)),
                 table_entries=None, chip="ESP32-S3 (QFN56) (revision v0.2)", flash="16MB", psram="8MB",
                 secure_boot="Disabled", flash_enc="Disabled", efuses=None, mac="aa:bb:cc:dd:ee:01"):
        self.flash = bytearray(b"\xff" * FLASH_SIZE)
        rnd = random.Random(99)
        self.flash[0:0x8000] = bytes(rnd.getrandbits(8) for _ in range(0x100)) * 0x80  # stand-in bootloader
        entries = table_entries or REAL_ENTRIES
        self.flash[0x8000:0x9000] = encode_table(entries)
        self.flash[NVS:NVS + 0x5000] = bytes(rnd.getrandbits(8) for _ in range(0x100)) * 0x50
        for i, (seq, state) in enumerate(ota):
            if seq is None:
                continue
            sec = otadata.encode_sector(seq, state)
            self.flash[OTADATA + i * 0x1000:OTADATA + (i + 1) * 0x1000] = sec
        if app0 is None:
            app0 = build_image(9, 200_000, (CP_MARKER,), "crosspoint-2.0.0", seed=11)
        if app1 is None:
            app1 = build_image(5, 60_000, (), "c3-old", seed=12)
        self.put(APP0, app0)
        self.put(APP1, app1)
        self.flash[0xC90000:0xC90000 + 0x2000] = bytes(0x2000)
        self.chip, self.flash_size, self.psram = chip, flash, psram
        self.secure_boot, self.flash_enc = secure_boot, flash_enc
        self.efuses = dict(efuses or {})
        self.mac = mac
        # call log and fault injection
        self.writes = []  # (offset, length)
        self.cmds = []
        self.resets = []
        self.fail_at_write_call = None
        self.fail_at_offset = None
        self.tear = 0
        self.read_hook = None  # fn(offset, size, data) -> data
        self.read_failures = {}  # offset -> remaining RunnerErrors
        self.corrupt_write_at = None  # offset: program wrong byte (verify must catch it)
        self.talk_fail = False

    def put(self, offset, data):
        self.flash[offset:offset + len(data)] = data

    def get(self, offset, size):
        return bytes(self.flash[offset:offset + size])

    # ---- runner interface
    def run_esptool(self, args, after="no-reset"):
        self.cmds.append((args[0], after))
        if after == "hard-reset":
            self.resets.append(args[0])
        if self.talk_fail:
            raise RunnerError("A fatal error occurred: Failed to connect")
        cmd = args[0].replace("_", "-")
        if cmd == "flash-id":
            feats = "Features: WiFi, BLE, Embedded PSRAM %s (AP_1v8)" % self.psram if self.psram else "Features: WiFi, BLE"
            return "Chip type:          %s\n%s\nDetected flash size: %s\n" % (self.chip, feats, self.flash_size)
        if cmd == "read-mac":
            return "MAC: %s\n" % self.mac
        if cmd == "get-security-info":
            return ("Security Information:\nFlags: 0x00000000\nSecure Boot: %s\nFlash Encryption: %s\n"
                    "SPI Boot Crypt Count (SPI_BOOT_CRYPT_CNT): 0x0\n" % (self.secure_boot, self.flash_enc))
        if cmd == "read-flash":
            off, size, path = int(args[1], 0), int(args[2], 0), args[3]
            left = self.read_failures.get(off, 0)
            if left:
                self.read_failures[off] = left - 1
                raise RunnerError("read glitch at %s" % hex(off))
            data = self.get(off, size)
            if self.read_hook:
                data = self.read_hook(off, size, data)
            with open(path, "wb") as f:
                f.write(data)
            return ""
        if cmd.startswith("write-"):
            off = int(args[1], 0)
            with open(args[2], "rb") as f:
                data = f.read()
            return self._program(off, data)
        raise RunnerError("FakeFlash: unsupported command %s" % args[0])

    def run_module(self, module, args):
        self.cmds.append((module, "-"))
        if self.talk_fail:
            raise RunnerError("cannot connect")
        return efuse_text(self.efuses)

    def _program(self, off, data):
        n = len(self.writes) + 1
        assert off % 0x1000 == 0, "esptool erases whole sectors; callers must align"
        end = off + len(data)
        self.writes.append((off, len(data)))
        die_at = None
        if self.fail_at_write_call == n:
            die_at = self.tear
        if self.fail_at_offset is not None and off <= self.fail_at_offset < end and die_at is None:
            die_at = self.fail_at_offset - off
        # erase the covered sectors
        e_end = (end + 0xFFF) // 0x1000 * 0x1000
        self.flash[off:e_end] = b"\xff" * (e_end - off)
        if die_at is not None:
            self.flash[off:off + die_at] = data[:die_at]
            raise RunnerError("power lost during write at %s" % hex(off + die_at))
        self.flash[off:end] = data
        if self.corrupt_write_at is not None and off <= self.corrupt_write_at < end:
            self.flash[self.corrupt_write_at] ^= 0x01
        return ""

    # ---- inspection helpers
    def live(self):
        ents = otadata.decode_sectors(self.get(OTADATA, 0x2000))
        return ents, otadata.live_bank(ents)
