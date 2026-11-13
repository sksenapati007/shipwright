"""otadata entry codec and bank selection (plan 2.8). Pure logic, no I/O.

Entry (32 bytes): seq u32le | 20 x 0xFF | state u32le | crc u32le,
crc = crc32_le(0xFFFFFFFF, seq bytes), which is zlib.crc32(seq_bytes, 0xFFFFFFFF).
Bank index = (seq - 1) % 2. Shared test vectors: docs/protocol/otadata-vectors.json.
"""
from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass
from typing import List, Optional, Tuple

SECTOR_SIZE = 0x1000
ENTRY_SIZE = 32
STATE_NEW = 0
STATE_PENDING_VERIFY = 1
STATE_VALID = 2
STATE_INVALID = 3
STATE_ABORTED = 4
STATE_UNDEFINED = 0xFFFFFFFF
STATE_NAMES = {0: "NEW", 1: "PENDING_VERIFY", 2: "VALID", 3: "INVALID", 4: "ABORTED", 0xFFFFFFFF: "UNDEFINED"}


def crc_for_seq(seq: int) -> int:
    return zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF) & 0xFFFFFFFF


def encode_entry(seq: int, state: int) -> bytes:
    return struct.pack("<I", seq) + b"\xff" * 20 + struct.pack("<II", state, crc_for_seq(seq))


def encode_sector(seq: int, state: int) -> bytes:
    """A whole 0x1000 sector holding one entry; the rest erased (0xFF)."""
    return encode_entry(seq, state).ljust(SECTOR_SIZE, b"\xff")


@dataclass(frozen=True)
class Entry:
    seq: int
    state: int
    crc_ok: bool

    @property
    def live(self) -> bool:
        """CRC matches, seq is a real sequence number, and state is not INVALID or ABORTED."""
        return self.crc_ok and self.seq not in (0, 0xFFFFFFFF) and self.state not in (STATE_INVALID, STATE_ABORTED)

    @property
    def bank(self) -> int:
        return (self.seq - 1) % 2

    @property
    def state_name(self) -> str:
        return STATE_NAMES.get(self.state, hex(self.state))


def decode_entry(raw: bytes) -> Entry:
    if len(raw) < ENTRY_SIZE:
        raise ValueError("otadata entry needs 32 bytes")
    seq, state, crc = struct.unpack("<I20xII", raw[:ENTRY_SIZE])
    return Entry(seq, state, crc == crc_for_seq(seq))


def decode_sectors(data: bytes) -> List[Entry]:
    """Entries of the two sectors of the 0x2000-byte otadata partition."""
    if len(data) < 2 * SECTOR_SIZE:
        raise ValueError("otadata needs 0x2000 bytes")
    return [decode_entry(data[0:ENTRY_SIZE]), decode_entry(data[SECTOR_SIZE:SECTOR_SIZE + ENTRY_SIZE])]


def live_sector(entries: List[Entry]) -> Optional[int]:
    """Index of the sector holding the live entry with the highest seq, else None."""
    best: Optional[int] = None
    for i, e in enumerate(entries):
        if e.live and (best is None or e.seq > entries[best].seq):
            best = i
    return best


def live_bank(entries: List[Entry]) -> int:
    """The bank the bootloader would pick; bank 0 when no live entry exists."""
    i = live_sector(entries)
    return 0 if i is None else entries[i].bank


def plan_write(entries: List[Entry], target_bank: int) -> Tuple[int, int]:
    """(seq, sector) for a new entry selecting target_bank: next seq with the right parity, in the
    sector that does not hold the current maximum live entry."""
    if target_bank not in (0, 1):
        raise ValueError("target bank must be 0 or 1")
    i = live_sector(entries)
    if i is None:
        return (1 if target_bank == 0 else 2), 0
    seq = entries[i].seq + 1
    if (seq - 1) % 2 != target_bank:
        seq += 1
    return seq, 1 - i
