#!/usr/bin/env python3
"""Shipwright OS installer for the Xteink X4 Classic (plan 2.8, safety rules S2, S3, S5, S7).

Subcommands: check backup install revert select status.
Every flash write goes through tools/safe_write.py. There is no flag that skips the backup or the
preflight. esptool is driven as `python -m esptool`; the eFuse reader only prints a summary.
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
import shutil
import subprocess
import sys
from typing import List, Optional

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import otadata  # noqa: E402
import ptable  # noqa: E402
from preflight import EFUSE_REQUIRED_ZERO, PreflightRefused, PreflightReport, run_preflight  # noqa: E402
from ptable import (CHIP_ID_ESP32S3, CHUNK, FLASH_SIZE, SECTOR, ImageError, RunnerError, check_image,  # noqa: E402
                    image_extent, read_flash)
from safe_write import SafeWriteRefused, SafeWriteVerifyError, safe_write  # noqa: E402

DEFAULT_BACKUPS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "backups")


class InstallerError(Exception):
    """A refusal or failure with a message for the user. Exit status 1."""


# --------------------------------------------------------------------- runner
class EsptoolRunner:
    """Real runner: subprocess calls to `python -m esptool` and to the eFuse reader module (read-only summary)."""

    def __init__(self, port: str, baud: int = 460800):
        self.port = port
        self.baud = baud

    def _run(self, cmd: List[str]) -> str:
        try:
            p = subprocess.run(cmd, capture_output=True, text=True, timeout=900)
        except (OSError, subprocess.TimeoutExpired) as e:
            raise RunnerError(str(e))
        if p.returncode != 0:
            tail = (p.stdout + p.stderr).strip().splitlines()[-5:]
            raise RunnerError("exit %d: %s" % (p.returncode, " | ".join(tail)))
        return p.stdout

    def run_esptool(self, args: List[str], after: str = "no-reset") -> str:
        return self._run([sys.executable, "-m", "esptool", "--port", self.port, "--baud", str(self.baud),
                          "--after", after] + list(args))

    def run_module(self, module: str, args: List[str]) -> str:
        return self._run([sys.executable, "-m", module, "--port", self.port] + list(args))


# -------------------------------------------------------------------- helpers
def sha256_hex(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def padded(data: bytes) -> bytes:
    n = (len(data) + SECTOR - 1) // SECTOR * SECTOR
    return data.ljust(n, b"\xff")


def backup_dir(root: str, mac: str) -> str:
    return os.path.join(root, mac.replace(":", "-"))


def regions(table: ptable.PartitionTable):
    """[(start, end, name)] covering the whole flash: bootloader, table, every partition, gaps."""
    spans = [(0, 0x8000, "bootloader"), (0x8000, 0x9000, "partition-table")]
    spans += [(p.offset, p.end, p.name) for p in sorted(table.entries, key=lambda p: p.offset)]
    out = []
    cur = 0
    for a, b, n in sorted(spans):
        if a > cur:
            out.append((cur, a, "gap@%s" % hex(cur)))
        out.append((a, b, n))
        cur = max(cur, b)
    if cur < FLASH_SIZE:
        out.append((cur, FLASH_SIZE, "gap@%s" % hex(cur)))
    return out


def read_all(runner, label: str, out, start: int = 0, sink=None) -> List[str]:
    """Read the whole flash in 1 MB chunks. Calls sink(offset, data) per chunk; returns chunk hashes."""
    hashes = []
    off = start
    while off < FLASH_SIZE:
        data = read_flash(runner, off, CHUNK)
        if sink:
            sink(off, data)
        hashes.append(sha256_hex(data))
        off += CHUNK
    return hashes


# --------------------------------------------------------------------- output
def describe(r: PreflightReport, out) -> None:
    p = lambda *a: print(*a, file=out)
    p("chip:           %s" % (r.chip or "unknown"))
    p("flash:          %s" % (r.flash or "unknown"))
    p("PSRAM:          %s" % (r.psram or "unknown"))
    if r.mac:
        p("MAC:            %s" % r.mac)
    if r.efuses:
        p("eFuse fields:   " + ", ".join("%s=%d" % (k, r.efuses[k]) for k in sorted(r.efuses)
                                          if k in EFUSE_REQUIRED_ZERO))
    if r.user_data:
        p("eFuse user data (for the record only): %s" % r.user_data)
    if r.table:
        p("partition table (MD5 %s):" % ("valid" if r.table.md5_ok else "INVALID"))
        for e in r.table.entries:
            p("  %-9s type %02x/%02x  %s + %s" % (e.name, e.type, e.subtype, hex(e.offset), hex(e.size)))
    if r.ota_entries:
        for i, e in enumerate(r.ota_entries):
            tail = "live" if e.live else "not live"
            p("otadata sector %d: seq %s state %s crc %s (%s)" % (
                i, e.seq if e.seq != 0xFFFFFFFF else "-", e.state_name, "ok" if e.crc_ok else "bad", tail))
        p("live bank:      app%d" % r.live_bank)
    for idx in sorted(r.banks):
        b = r.banks[idx]
        p("app%d @ %s: %s%s" % (idx, hex(b.part.offset), b.describe(), "  <- live" if idx == r.live_bank else ""))
    if r.board_tag:
        p("board tag:      %s" % r.board_tag)
    for n in r.notes:
        p("note: " + n)
    if r.failures:
        for f in r.failures:
            p("REFUSED: " + f)
    else:
        p("preflight:      ok")


# --------------------------------------------------------------------- backup
def find_backup(root: str, r: PreflightReport) -> dict:
    """Validate the stored backup for this device; return its record. Refuses when it is missing,
    inconsistent, from another chip, or does not hold the bytes we are about to rely on."""
    d = backup_dir(root, r.mac)
    binp = os.path.join(d, "flash-16mb.bin")
    rec_path = os.path.join(d, "backup.json")
    if not (os.path.isfile(binp) and os.path.isfile(rec_path) and os.path.isfile(binp + ".sha256")):
        raise InstallerError("no verified backup for this device in %s; run `backup` first" % d)
    with open(rec_path) as f:
        rec = json.load(f)
    with open(binp, "rb") as f:
        blob = f.read()
    if len(blob) != FLASH_SIZE:
        raise InstallerError("backup file is %d bytes, expected 16 MB; run `backup` again" % len(blob))
    h = sha256_hex(blob)
    with open(binp + ".sha256") as f:
        recorded = f.read().split()[0]
    if h != recorded or h != rec.get("sha256") or rec.get("mac") != r.mac:
        raise InstallerError("backup record does not match its file or this chip; run `backup` again")
    if rec.get("method") not in ("double-read", "verify-existing"):
        raise InstallerError("backup was not verified; run `backup` again")
    if blob[ptable.TABLE_OFFSET:ptable.TABLE_OFFSET + ptable.TABLE_SIZE] != r.table.raw:
        raise InstallerError("backup partition table differs from the device's; run `backup` again")
    rec["_blob"] = blob
    return rec


def backup_bank_image(rec: dict, part: ptable.Partition) -> Optional[bytes]:
    blob = rec["_blob"]
    try:
        ext = image_extent(blob[part.offset:part.end])
        if ext is None:
            return None
        return bytes(blob[part.offset:part.offset + ext])
    except ImageError:
        return None


def require_backup_covers_banks(rec: dict, r: PreflightReport) -> None:
    """Every non-Shipwright image that is in a bank (the fallback we keep, or the one we replace) must
    be byte-identical to the backup's, so that `revert` can always get it back."""
    for idx in sorted(r.banks):
        b = r.banks[idx]
        if b.state != "image" or b.shipwright:
            continue
        saved = backup_bank_image(rec, b.part)
        if saved is None or saved != b.data:
            raise InstallerError("app%d holds an image that differs from the backup; run `backup` again first" % idx)


def cmd_backup(runner, args, out) -> int:
    r = run_preflight(runner, args.i_confirm_board)
    try:
        return _backup(runner, args, out, r)
    finally:
        reset_if_answered(runner, r, out)


def _original_is_valid(d: str, mac: str) -> bool:
    """True when `d` holds a complete, self-consistent first backup (bin, sha256, record, all agreeing)."""
    binp = os.path.join(d, "flash-16mb.bin")
    rec_path = os.path.join(d, "backup.json")
    try:
        if not (os.path.isfile(binp) and os.path.isfile(rec_path) and os.path.isfile(binp + ".sha256")):
            return False
        with open(rec_path) as f:
            rec = json.load(f)
        with open(binp, "rb") as f:
            blob = f.read()
        with open(binp + ".sha256") as f:
            recorded = f.read().split()[0]
    except (OSError, ValueError, IndexError):
        return False
    return (len(blob) == FLASH_SIZE and sha256_hex(blob) == recorded == rec.get("sha256")
            and rec.get("mac") == mac and rec.get("method") in ("double-read", "verify-existing"))


def _set_aside(d: str, stamp: str) -> None:
    """Move an unusable first-backup set out of the way (never deleted: it may hold the only good copy)."""
    for name in ("flash-16mb.bin", "flash-16mb.bin.sha256", "backup.json", "otadata-original.bin"):
        src = os.path.join(d, name)
        if os.path.exists(src):
            os.replace(src, os.path.join(d, "unverified-%s-%s" % (stamp, name)))


def _discard_partial(part: str, out, why: str) -> None:
    try:
        os.remove(part)
    except OSError:
        pass
    print("discarded %s (%s)" % (os.path.basename(part), why), file=out)


def _backup(runner, args, out, r) -> int:
    describe(r, out)
    r.require_ok()
    d = backup_dir(args.backups_dir, r.mac)
    os.makedirs(d, exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%dT%H%M%S")
    # The FIRST verified backup is the original: install and revert rely on it and it is never overwritten.
    # Later backups get timestamped names and do not change what "original" means.
    original = _original_is_valid(d, r.mac)
    if not original:
        _set_aside(d, stamp)
        tag = ""
    else:
        tag = "-" + stamp
        n = 1
        while os.path.exists(os.path.join(d, "flash-16mb%s.bin" % tag)):
            n += 1
            tag = "-%s-%d" % (stamp, n)
        print("the original backup is kept; this backup is saved as flash-16mb%s.bin" % tag, file=out)
    final = os.path.join(d, "flash-16mb%s.bin" % tag)
    ota = r.table.otadata()
    if args.verify_existing:
        with open(args.verify_existing, "rb") as f:
            existing = f.read()
        if len(existing) != FLASH_SIZE:
            raise InstallerError("%s is %d bytes, expected 16 MB" % (args.verify_existing, len(existing)))
        fresh = bytearray()
        read_all(runner, "verify", out, sink=lambda off, data: fresh.extend(data))
        bad = [n for (a, b, n) in regions(r.table) if n != "nvs" and bytes(fresh[a:b]) != existing[a:b]]
        if bad:
            raise InstallerError("existing backup differs from the device in: %s; make a new backup "
                                 "(run `backup` without --verify-existing)" % ", ".join(bad))
        print("existing backup matches the device in every region except nvs", file=out)
        if os.path.abspath(args.verify_existing) != os.path.abspath(final):
            shutil.copyfile(args.verify_existing, final)
        blob = existing
        method = "verify-existing"
    else:
        part = final + ".partial"
        have = os.path.getsize(part) // CHUNK * CHUNK if os.path.exists(part) else 0
        if have > FLASH_SIZE:
            _discard_partial(part, out, "larger than the flash")
            have = 0
        if have:
            # a .partial from an earlier session is only trusted if its first and last chunk still match the device
            with open(part, "rb") as f:
                head = f.read(CHUNK)
                f.seek(have - CHUNK)
                tail = f.read(CHUNK)
            if read_flash(runner, 0, CHUNK) != head or read_flash(runner, have - CHUNK, CHUNK) != tail:
                _discard_partial(part, out, "does not match the device")
                have = 0
        if have:
            print("resuming first read at %s" % hex(have), file=out)
        with open(part, "ab") as f:
            f.truncate(have)
            f.seek(have)
            read_all(runner, "read 1", out, start=have, sink=lambda off, data: f.write(data))
        with open(part, "rb") as f:
            first = f.read()

        def second(off, data):
            if data != first[off:off + CHUNK]:
                # a bad .partial must not block every later backup
                _discard_partial(part, out, "second read differs")
                raise InstallerError("second read differs from the first at %s; not trusting this backup" % hex(off))
        read_all(runner, "read 2", out, sink=second)
        os.replace(part, final)
        blob = first
        method = "double-read"
    h = sha256_hex(blob)
    with open(final + ".sha256", "w") as f:
        f.write("%s  %s\n" % (h, os.path.basename(final)))
    if not original:
        with open(os.path.join(d, "otadata-original.bin"), "wb") as f:
            f.write(blob[ota.offset:ota.end])
    rec_name = "backup.json" if not original else "backup%s.json" % tag
    with open(os.path.join(d, rec_name), "w") as f:
        json.dump({"mac": r.mac, "method": method, "sha256": h, "created": datetime.datetime.now().isoformat(),
                   "role": "later" if original else "original",
                   "note": "contains NVS (Wi-Fi credentials): never commit or share"}, f, indent=1)
    print("backup ok (%s): %s sha256 %s" % (method, final, h), file=out)
    return 0


# ------------------------------------------------------------ write sequences
def write_selection(runner, r: PreflightReport, bank: int, state: int, out) -> None:
    """Write otadata selecting `bank` (erase+write+read-back inside safe_write), then re-read and
    confirm the live selection is the new entry (S7)."""
    ota = r.table.otadata()
    seq, sector = otadata.plan_write(r.ota_entries, bank)
    safe_write(runner, ota.offset + sector * otadata.SECTOR_SIZE, otadata.encode_sector(seq, state), r.table)
    entries = otadata.decode_sectors(read_flash(runner, ota.offset, ota.size))
    i = otadata.live_sector(entries)
    if i is None or entries[i].seq != seq or entries[i].bank != bank:
        raise InstallerError("otadata read-back does not show the new selection; previous entry is still in the other sector")
    r.ota_entries = entries
    r.live_bank = bank
    print("otadata: selected app%d (seq %d, state %s, sector %d)" % (bank, seq, otadata.STATE_NAMES[state], sector), file=out)


def write_bank(runner, r: PreflightReport, bank: int, image: bytes, out) -> None:
    """Write `image` to a bank in 1 MB pieces, skipping pieces already correct (this is what makes a
    failed install resumable); safe_write verifies each piece by read-back."""
    part = r.table.banks()[bank]
    data = padded(image)
    for off in range(0, len(data), CHUNK):
        piece = data[off:off + CHUNK]
        at = part.offset + off
        if read_flash(runner, at, len(piece)) == piece:
            print("app%d %s: already correct, skipped" % (bank, hex(at)), file=out)
            continue
        safe_write(runner, at, piece, r.table)
        print("app%d %s: written and verified (%d bytes)" % (bank, hex(at), len(piece)), file=out)


def choose_target(r: PreflightReport, replace_fallback: bool) -> int:
    """Target bank rule (plan 2.8)."""
    live = r.live_bank
    # 1. a bank that already holds Shipwright (prefer the one that is not live)
    sw = [i for i in sorted(r.banks) if r.banks[i].shipwright]
    if sw:
        return next((i for i in sw if i != live), sw[0])
    # 2. a bank whose image cannot boot on this chip
    dead = [i for i in sorted(r.banks) if not r.banks[i].bootable]
    if dead:
        return next((i for i in dead if i != live), dead[0])
    # 3. otherwise refuse unless typed out
    if replace_fallback:
        return 1 - live
    raise InstallerError("both banks hold bootable images; refusing to overwrite the fallback "
                         "(type --replace-fallback to replace app%d)" % (1 - live))


def reset_chip(runner, out) -> None:
    runner.run_esptool(["read-mac"], after="hard-reset")
    print("chip reset (hard-reset)", file=out)


def reset_if_answered(runner, r, out) -> None:
    """Every esptool call uses --after no-reset, which leaves the chip in the ROM download stub; leave it
    running the firmware again (also on refusal paths) as long as it answered."""
    if not r.chip:
        return
    try:
        reset_chip(runner, out)
    except RunnerError as e:
        print("could not reset the chip: %s (press the reset button or replug USB)" % e, file=out)


def cmd_check(runner, args, out) -> int:
    r = run_preflight(runner, args.i_confirm_board)
    try:
        describe(r, out)
        if args.cmd == "status":
            return 0 if r.chip else 1
        return 0 if r.ok else 1
    finally:
        reset_if_answered(runner, r, out)


def cmd_install(runner, args, out) -> int:
    r = run_preflight(runner, args.i_confirm_board)
    try:
        return _install(runner, args, out, r)
    finally:
        reset_if_answered(runner, r, out)


def _install(runner, args, out, r) -> int:
    with open(args.image, "rb") as f:
        image = f.read()
    describe(r, out)
    r.require_ok()
    biggest = min(p.size for p in r.table.banks().values())
    try:
        info = check_image(image, max_size=biggest, expect_chip=CHIP_ID_ESP32S3, require_one_marker=True)
    except ImageError as e:
        raise InstallerError("image refused: %s" % e)
    if recog := ptable.recognise_dual_ota(r.table, info.length):
        raise InstallerError("layout refused: " + "; ".join(recog))
    rec = find_backup(args.backups_dir, r)
    target = choose_target(r, args.replace_fallback)
    require_backup_covers_banks(rec, r)
    other = 1 - target
    print("target bank: app%d (live is app%d)" % (target, r.live_bank), file=out)
    # step 1: never write the live bank; select the other bank first (must be able to boot)
    if target == r.live_bank:
        if not r.banks[other].bootable:
            raise InstallerError("app%d is live and app%d holds no bootable image; nothing safe to switch to" % (target, other))
        write_selection(runner, r, other, otadata.STATE_VALID, out)
    # step 2
    write_bank(runner, r, target, image, out)
    # step 3
    write_selection(runner, r, target, otadata.STATE_NEW, out)
    print("install ok: Shipwright is in app%d, CrossPoint stays in app%d" % (target, other), file=out)
    return 0


def cmd_revert(runner, args, out) -> int:
    r = run_preflight(runner, args.i_confirm_board)
    try:
        return _revert(runner, args, out, r)
    finally:
        reset_if_answered(runner, r, out)


def original_firmware(rec: dict, r: PreflightReport):
    """(bank, image) of the NON-Shipwright firmware in the original backup. Prefers the bank that was live
    then; skips banks that hold no acceptable ESP32-S3 image or that carry the Shipwright marker."""
    blob = rec["_blob"]
    ota = r.table.otadata()
    first = otadata.live_bank(otadata.decode_sectors(blob[ota.offset:ota.end]))
    for idx in (first, 1 - first):
        saved = backup_bank_image(rec, r.table.banks()[idx])
        if saved is None:
            continue
        try:
            info = check_image(saved, expect_chip=CHIP_ID_ESP32S3)
        except ImageError:
            continue
        if not info.is_shipwright:
            return idx, saved
    raise InstallerError("the original backup holds no non-Shipwright firmware to revert to")


MANUAL_PATH = ("neither bank can be started from here. Manual path: hold the upper side key (GPIO0) while the chip "
               "resets to enter download mode, then run `select app0` or `select app1` for a bank that holds a "
               "good image, or run a fresh `install` of a Shipwright image (see docs/RECOVERY.md)")


def _revert(runner, args, out, r) -> int:
    describe(r, out)
    r.require_ok()
    rec = find_backup(args.backups_dir, r)
    orig, saved = original_firmware(rec, r)
    dev = r.banks[orig]
    if dev.state == "image" and dev.data == saved:
        print("app%d still holds the backed-up image" % orig, file=out)
    else:
        print("app%d differs from the backup; restoring it from the backup" % orig, file=out)
        if orig == r.live_bank:
            if not r.banks[1 - orig].bootable:
                raise InstallerError("app%d is live and damaged, and app%d cannot boot: %s" % (orig, 1 - orig, MANUAL_PATH))
            write_selection(runner, r, 1 - orig, otadata.STATE_VALID, out)
        write_bank(runner, r, orig, saved, out)
    if r.live_bank == orig:
        print("app%d is already the live bank" % orig, file=out)
    else:
        write_selection(runner, r, orig, otadata.STATE_VALID, out)
    print("revert ok: app%d (backed-up firmware) selected" % orig, file=out)
    return 0


def cmd_select(runner, args, out) -> int:
    r = run_preflight(runner, args.i_confirm_board)
    try:
        return _select(runner, args, out, r)
    finally:
        reset_if_answered(runner, r, out)


def _select(runner, args, out, r) -> int:
    bank = 0 if args.bank == "app0" else 1
    describe(r, out)
    r.require_ok()
    b = r.banks[bank]
    if not b.bootable:
        raise InstallerError("app%d does not hold a bootable ESP32-S3 image (%s); not selecting it" % (bank, b.describe()))
    if r.live_bank == bank:
        print("app%d is already live; nothing written" % bank, file=out)
        return 0
    write_selection(runner, r, bank, otadata.STATE_NEW if b.shipwright else otadata.STATE_VALID, out)
    return 0


# ------------------------------------------------------------------------ cli
def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(prog="shipwright_flash.py", description="Shipwright OS installer (Xteink X4 Classic)")
    ap.add_argument("--port", required=True, help="serial port, e.g. /dev/cu.usbmodem1101")
    ap.add_argument("--baud", type=int, default=460800)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--i-confirm-board", metavar="BOARD", default=None,
                        help="type x4c to proceed when the live firmware carries no board tag")
    common.add_argument("--backups-dir", default=DEFAULT_BACKUPS, help=argparse.SUPPRESS)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check", parents=[common], help="read-only preflight; exit 1 on any mismatch")
    b = sub.add_parser("backup", parents=[common], help="verified full-flash backup")
    b.add_argument("--verify-existing", metavar="FILE", default=None,
                   help="verify FILE against one fresh read (every region except nvs) instead of reading twice")
    i = sub.add_parser("install", parents=[common], help="install a Shipwright image into the spare bank")
    i.add_argument("image")
    i.add_argument("--replace-fallback", action="store_true",
                   help="allow replacing a bootable fallback image when no spare bank exists")
    sub.add_parser("revert", parents=[common], help="select the backed-up firmware again")
    s = sub.add_parser("select", parents=[common], help="write otadata only, after validating that bank")
    s.add_argument("bank", choices=["app0", "app1"])
    sub.add_parser("status", parents=[common], help="like check, without the refusal exit")
    return ap


COMMANDS = {"check": cmd_check, "status": cmd_check, "backup": cmd_backup, "install": cmd_install,
            "revert": cmd_revert, "select": cmd_select}


def main(argv: Optional[List[str]] = None, runner=None, out=None) -> int:
    out = out or sys.stdout
    args = build_parser().parse_args(argv)
    if runner is None:
        runner = EsptoolRunner(args.port, args.baud)
    try:
        return COMMANDS[args.cmd](runner, args, out)
    except (InstallerError, PreflightRefused, SafeWriteRefused, SafeWriteVerifyError, RunnerError, OSError) as e:
        print("error: %s" % e, file=out)
        return 1


if __name__ == "__main__":
    sys.exit(main())
