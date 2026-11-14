"""Read-only preflight (plan S3). Reads only: flash-id, get-security-info, the eFuse summary,
the partition table, otadata and the two app banks. Never writes.
"""
from __future__ import annotations

import json
import re
from dataclasses import dataclass, field
from typing import Dict, List, Optional

import otadata
from ptable import (BOARD, TABLE_OFFSET, TABLE_SIZE, BankInfo, PartitionTable, RunnerError, TableError,
                    inspect_bank, parse_table, read_flash, recognise_dual_ota)

# eFuse summary fields that must read 0 (S3). The summary is read-only; nothing is ever burned.
EFUSE_REQUIRED_ZERO = (
    "DIS_DOWNLOAD_MODE",
    "DIS_USB_SERIAL_JTAG",
    "DIS_USB_SERIAL_JTAG_DOWNLOAD_MODE",
    "DIS_FORCE_DOWNLOAD",
    "SECURE_BOOT_EN",
    "SPI_BOOT_CRYPT_CNT",
    "STRAP_JTAG_SEL",
    "USB_PHY_SEL",
)
EFUSE_USER_DATA_FIELDS = ("USER_DATA", "CUSTOM_MAC")


class PreflightRefused(Exception):
    def __init__(self, failures: List[str]):
        super().__init__("preflight refused: " + "; ".join(failures))
        self.failures = failures


@dataclass
class PreflightReport:
    failures: List[str] = field(default_factory=list)
    notes: List[str] = field(default_factory=list)  # human-readable facts, printed by check/status
    chip: str = ""
    flash: str = ""
    psram: str = ""
    mac: str = ""
    efuses: Dict[str, int] = field(default_factory=dict)
    user_data: str = ""
    table: Optional[PartitionTable] = None
    ota_raw: bytes = b""
    ota_entries: List[otadata.Entry] = field(default_factory=list)
    live_bank: int = 0
    banks: Dict[int, BankInfo] = field(default_factory=dict)
    board_tag: str = ""  # "confirmed", "none", "other:<board>"

    @property
    def ok(self) -> bool:
        return not self.failures

    def require_ok(self) -> None:
        if self.failures:
            raise PreflightRefused(self.failures)

    def fail(self, msg: str) -> None:
        self.failures.append(msg)


def _json_fields(text: str) -> Optional[dict]:
    """The JSON object in `espefuse summary --format json` output (a banner line precedes it)."""
    i = 0 if text.lstrip().startswith("{") else text.find("\n{")
    if i < 0:
        return None
    try:
        obj, _ = json.JSONDecoder().raw_decode(text[i:].lstrip())
    except ValueError:
        return None
    return obj if isinstance(obj, dict) else None


def _parse_efuse_json(obj: dict) -> Dict[str, int]:
    out: Dict[str, int] = {}
    for name, f in obj.items():
        raw = f.get("raw_value") if isinstance(f, dict) else None
        if isinstance(raw, str) and re.fullmatch(r"0x[0-9a-fA-F]+", raw):
            out[name] = int(raw, 16)
    return out


def _joined_text_lines(text: str) -> List[str]:
    """The fuse reader wraps values longer than 20 characters onto a continuation line that starts with
    whitespace and '= ...'; join those back onto their field line."""
    lines: List[str] = []
    for line in text.splitlines():
        if lines and re.match(r"^\s+=\s", line):
            lines[-1] = lines[-1].rstrip() + " " + line.strip()
        else:
            lines.append(line)
    return lines


def parse_efuse_summary(text: str) -> Dict[str, int]:
    """{field: raw value} from `espefuse summary --format json` (preferred; exact raw values). Falls back to
    the text summary (continuation lines joined) if no JSON is present. Anything unparseable yields no entry,
    and the caller refuses on a missing required field (fail closed)."""
    obj = _json_fields(text)
    if obj is not None:
        return _parse_efuse_json(obj)
    out: Dict[str, int] = {}
    for line in _joined_text_lines(text):
        m = re.match(r"^\s*([A-Z0-9_]+)\s+\(BLOCK\d+\).*?=\s*(.*?)\s+[R-][/-][W-]\s+\(0b([01]+)\)\s*$", line)
        if m:
            out[m.group(1)] = int(m.group(3), 2)
    return out


def _user_data_from_summary(text: str) -> str:
    """For the record only: the user-data block or custom MAC, if the summary shows one."""
    obj = _json_fields(text)
    if obj is not None:
        for name in ("BLOCK_USR_DATA", "CUSTOM_MAC"):
            f = obj.get(name)
            if isinstance(f, dict) and isinstance(f.get("raw_value"), str):
                return "%s=%s" % (name, f["raw_value"])
        return ""
    for line in _joined_text_lines(text):
        m = re.match(r"^\s*(BLOCK_USR_DATA|CUSTOM_MAC)\s+\(BLOCK\d+\).*?=\s*(\S.*?)\s+[R-][/-][W-](\s|$)", line)
        if m:
            return "%s=%s" % (m.group(1), m.group(2))
    return ""


def efuse_summary(runner) -> str:
    # read-only: the summary command prints fuse values and changes nothing
    return runner.run_module("espefuse", ["--chip", "esp32s3", "summary", "--format", "json"])


def run_preflight(runner, confirm_board: Optional[str] = None) -> PreflightReport:
    """Gather facts and apply every S3 refusal. Collects all failures it can; stops early when the
    chip identity is wrong (nothing else is meaningful then)."""
    r = PreflightReport()

    # --- identity: chip, flash size, PSRAM
    try:
        fid = runner.run_esptool(["flash-id"])
    except RunnerError as e:
        r.fail("cannot talk to the chip: %s" % e)
        return r
    m = re.search(r"Chip type:\s*(\S+)", fid)
    r.chip = m.group(1) if m else ""
    m = re.search(r"Detected flash size:\s*(\S+)", fid)
    r.flash = m.group(1) if m else ""
    m = re.search(r"Embedded PSRAM\s+(\d+MB)", fid)
    r.psram = m.group(1) if m else ""
    if not r.chip.startswith("ESP32-S3"):
        r.fail("chip is %s, expected ESP32-S3" % (r.chip or "unknown"))
    if r.flash != "16MB":
        r.fail("flash size is %s, expected 16MB" % (r.flash or "unknown"))
    if r.psram != "8MB":
        r.fail("embedded PSRAM is %s, expected 8MB" % (r.psram or "absent"))
    if r.failures:
        return r
    try:
        mac = re.search(r"MAC:\s*([0-9a-fA-F:]{17})", runner.run_esptool(["read-mac"]))
        r.mac = mac.group(1).lower() if mac else ""
    except RunnerError:
        r.mac = ""
    if not r.mac:
        r.fail("could not read the chip MAC address")
        return r

    # --- security: secure boot and flash encryption off
    try:
        sec = runner.run_esptool(["get-security-info"])
    except RunnerError as e:
        r.fail("get-security-info failed: %s" % e)
        return r
    sb = re.search(r"Secure Boot:\s*(\w+)", sec)
    fe = re.search(r"Flash Encryption:\s*(\w+)", sec)
    if not sb or sb.group(1).lower() != "disabled":
        r.fail("secure boot is %s, expected Disabled" % (sb.group(1) if sb else "unreadable"))
    if not fe or fe.group(1).lower() != "disabled":
        r.fail("flash encryption is %s, expected Disabled" % (fe.group(1) if fe else "unreadable"))

    # --- eFuse fields (summary only)
    try:
        etext = efuse_summary(runner)
    except RunnerError as e:
        r.fail("eFuse summary failed: %s" % e)
        return r
    r.efuses = parse_efuse_summary(etext)
    r.user_data = _user_data_from_summary(etext)
    for name in EFUSE_REQUIRED_ZERO:
        if name not in r.efuses:
            r.fail("eFuse field %s not found in the summary" % name)
        elif r.efuses[name] != 0:
            r.fail("eFuse %s is %d, expected 0" % (name, r.efuses[name]))
    if r.failures:
        return r

    # --- partition table and otadata, as read from the device now
    try:
        r.table = parse_table(read_flash(runner, TABLE_OFFSET, TABLE_SIZE))
    except (TableError, RunnerError) as e:
        r.fail("cannot read the partition table: %s" % e)
        return r
    problems = recognise_dual_ota(r.table)
    for p in problems:
        r.fail("partition layout not recognised: %s" % p)
    if problems:
        return r
    ota = r.table.otadata()
    r.ota_raw = read_flash(runner, ota.offset, ota.size)
    r.ota_entries = otadata.decode_sectors(r.ota_raw)
    r.live_bank = otadata.live_bank(r.ota_entries)

    # --- banks and board identity (the live bank carries the tag)
    for idx, part in sorted(r.table.banks().items()):
        r.banks[idx] = inspect_bank(runner, idx, part)
    live = r.banks[r.live_bank]
    tags = [t for t in (live.info.tags if live.info else [])]
    boards = {t.split(":", 1)[1] for t in tags}
    others = sorted(b for b in boards if b != BOARD)
    if others:
        r.board_tag = "other:" + ",".join(others)
        r.fail("live bank carries a tag for another board (%s); refusing" % ", ".join(others))
    elif BOARD in boards:
        r.board_tag = "confirmed"
    else:
        r.board_tag = "none"
        if confirm_board != BOARD:
            r.fail("live bank has no board tag; pass --i-confirm-board x4c if you are sure this is an Xteink X4 Classic")
        else:
            r.notes.append("no board tag; proceeding on --i-confirm-board x4c")
    return r
