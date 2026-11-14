"""Installer dry run against the REAL device backup (host only, FakeFlash; no serial port is ever opened).

Skipped unless SHIPWRIGHT_REAL_BACKUP points at the 16 MB backup file. The file is only read. Its contents
(NVS holds Wi-Fi credentials) are never printed: every comparison goes through hashes and booleans so that a
failing assert cannot dump bytes into the log. Nothing is copied outside a private temp dir that is removed.
"""
import hashlib
import os
import shutil
import tempfile

import pytest

import otadata as o
from conftest import run
from fakes import APP0, APP1, BANK_SIZE, NVS, OTADATA, FakeFlash
from ptable import FLASH_SIZE

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
BACKUP = os.environ.get("SHIPWRIGHT_REAL_BACKUP")

pytestmark = pytest.mark.skipif(not BACKUP, reason="set SHIPWRIGHT_REAL_BACKUP to the real backup file to run")

# Real chip facts (memory/BUILD-FACTS): ESP32-S3 rev v0.2, 16 MB flash, 8 MB embedded PSRAM (AP_3v3), security off.
REAL_CHIP = "ESP32-S3 (QFN56) (revision v0.2)"


class RealFacts(FakeFlash):
    def run_esptool(self, args, after="no-reset"):
        if args[0].replace("_", "-") == "flash-id":
            self.cmds.append((args[0], after))
            return ("Chip type:          %s\nFeatures: WiFi, BLE, Embedded PSRAM 8MB (AP_3v3)\n"
                    "Detected flash size: 16MB\n" % REAL_CHIP)
        return super().run_esptool(args, after)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def same(a, b):
    return sha(a) == sha(b)


def images():
    out = []
    for rel in ("dist/shipwright-x4c-bringup.bin", "firmware/.pio/build/x4c/firmware.bin"):
        p = os.path.join(REPO, rel)
        if not os.path.isfile(p):
            pytest.fail("missing image %s (build it first)" % rel)
        out.append((rel, p))
    return out


def test_real_backup_full_flow():
    with open(BACKUP, "rb") as fh:
        blob = fh.read()
    assert len(blob) == FLASH_SIZE
    f = RealFacts()
    f.flash = bytearray(blob)
    # snapshot hashes of the protected areas (hashes only)
    snap = {
        "bootloader+table": sha(blob[0:0x9000]),
        "nvs": sha(blob[NVS:NVS + 0x5000]),
        "app0": sha(blob[APP0:APP0 + BANK_SIZE]),
        "otadata_orig": sha(blob[OTADATA:OTADATA + 0x2000]),
    }
    tmp = tempfile.mkdtemp(prefix="sw-real-backup-")
    try:
        backups = os.path.join(tmp, "backups")

        def untouched_outside(allowed):
            """Everything except the allowed (start, end) spans is byte-identical to the backup."""
            cur = bytes(f.flash)
            spans = sorted(allowed)
            pos = 0
            for a, b in spans + [(FLASH_SIZE, FLASH_SIZE)]:
                if not same(cur[pos:a], blob[pos:a]):
                    return False
                pos = b
            return True

        def writes_ok(allowed_spans):
            return all(any(a <= off and off + n <= b for a, b in allowed_spans) for off, n in f.writes) \
                and all(off >= 0x9000 for off, _ in f.writes)

        # 1. check (preflight on canned output matching the real chip)
        code, text = run(f, "check", backups=backups)
        assert code == 0, text
        assert f.writes == []

        # 2. backup --verify-existing with the same file
        code, text = run(f, "backup", "--verify-existing", BACKUP, backups=backups)
        assert code == 0, text
        assert "matches the device in every region except nvs" in text
        assert f.writes == []

        bank_spans = [(APP1, APP1 + BANK_SIZE), (OTADATA, OTADATA + 0x2000)]
        for rel, path in images():
            f.writes.clear()
            code, text = run(f, "install", path, backups=backups)
            assert code == 0, "%s: %s" % (rel, text)
            # S2: zero writes below 0x9000, only app1 and otadata touched
            assert writes_ok(bank_spans), "%s wrote outside app1/otadata: %s" % (rel, f.writes)
            assert untouched_outside(bank_spans)
            assert sha(bytes(f.flash[0:0x9000])) == snap["bootloader+table"]
            assert sha(bytes(f.flash[NVS:NVS + 0x5000])) == snap["nvs"]
            assert sha(bytes(f.flash[APP0:APP0 + BANK_SIZE])) == snap["app0"]
            ents, bank = f.live()
            assert bank == 1
            ent = ents[o.live_sector(ents)]
            assert ent.state == o.STATE_NEW
            if rel.startswith("dist"):
                # first install into the real layout: seq 5 (sector 0) -> seq 6 in sector 1, state NEW
                assert ent.seq == 6 and o.live_sector(ents) == 1
                assert ents[0].seq == 5  # old CrossPoint entry intact in the other sector
            with open(path, "rb") as im:
                img = im.read()
            assert same(bytes(f.flash[APP1:APP1 + len(img)]), img)  # image landed byte-exact in app1

            # status after install
            code, text = run(f, "status", backups=backups)
            assert code == 0, text

        # revert: CrossPoint bank is still the backed-up image, so only otadata is written
        f.writes.clear()
        code, text = run(f, "revert", backups=backups)
        assert code == 0, text
        assert writes_ok([(OTADATA, OTADATA + 0x2000)])
        ents, bank = f.live()
        assert bank == 0
        assert ents[o.live_sector(ents)].state == o.STATE_VALID
        assert sha(bytes(f.flash[NVS:NVS + 0x5000])) == snap["nvs"]
        assert sha(bytes(f.flash[APP0:APP0 + BANK_SIZE])) == snap["app0"]

        # select app1 then app0 (both banks hold valid images by now)
        for name, want in (("app1", 1), ("app0", 0)):
            f.writes.clear()
            code, text = run(f, "select", name, backups=backups)
            assert code == 0, text
            assert writes_ok([(OTADATA, OTADATA + 0x2000)])
            assert f.live()[1] == want
        assert sha(bytes(f.flash[0:0x9000])) == snap["bootloader+table"]
        assert sha(bytes(f.flash[NVS:NVS + 0x5000])) == snap["nvs"]
        assert sha(bytes(f.flash[APP0:APP0 + BANK_SIZE])) == snap["app0"]
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
