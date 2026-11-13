"""The only code that writes device flash (plan S2).

safe_write refuses unless the whole range lies inside the otadata partition or one of the two
ota_* app partitions of the table that was just read from the device, and unconditionally refuses
any offset below 0x9000. After writing it reads the range back and compares sha256.
"""
from __future__ import annotations

import hashlib
import os
import tempfile

from ptable import MIN_WRITE_OFFSET, SECTOR, PartitionTable, read_flash, recognise_dual_ota


class SafeWriteRefused(Exception):
    """The write was refused before touching the device (zero writes)."""


class SafeWriteVerifyError(Exception):
    """The write ran but the read-back did not match."""


def check_range(table: PartitionTable, offset: int, length: int) -> str:
    """Name of the partition the whole range lies in; SafeWriteRefused otherwise."""
    if offset < MIN_WRITE_OFFSET:
        raise SafeWriteRefused("offset %s is below 0x9000 (bootloader and partition table are never written)" % hex(offset))
    if length <= 0:
        raise SafeWriteRefused("empty write")
    if offset % SECTOR or length % SECTOR:
        raise SafeWriteRefused("write must be 4 KB aligned (offset %s, length %s)" % (hex(offset), hex(length)))
    problems = recognise_dual_ota(table)
    if problems:
        raise SafeWriteRefused("partition table is not a recognised dual-OTA layout: " + "; ".join(problems))
    allowed = {}
    ota = table.otadata()
    if ota is not None:
        allowed[ota.name] = ota
    for idx, p in table.banks().items():
        allowed[p.name] = p
    for name, p in allowed.items():
        if offset >= p.offset and offset + length <= p.end:
            return name
    raise SafeWriteRefused("range %s+%s is not inside otadata or one of the two ota app partitions" % (hex(offset), hex(length)))


def safe_write(runner, offset: int, data: bytes, table: PartitionTable) -> str:
    """Write `data` at `offset`, then read it back and compare sha256. Returns the partition name.

    `runner` is the injectable esptool front end (carries the port). `table` is the partition table
    read from the device in this run.
    """
    name = check_range(table, offset, len(data))
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "w.bin")
        with open(path, "wb") as f:
            f.write(data)
        runner.run_esptool(["write-flash", hex(offset), path])
    back = read_flash(runner, offset, len(data))
    if hashlib.sha256(back).digest() != hashlib.sha256(data).digest():
        raise SafeWriteVerifyError("read-back sha256 mismatch at %s+%s (%s)" % (hex(offset), hex(len(data)), name))
    return name
