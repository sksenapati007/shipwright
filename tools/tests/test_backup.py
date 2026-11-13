import hashlib
import json
import os

from conftest import run
from fakes import APP0, APP1, NVS, FakeFlash
from ptable import CHUNK


def files(d):
    d = d / "aa-bb-cc-dd-ee-01"
    return d, d / "flash-16mb.bin"


def test_double_read_backup_writes_all_artifacts(tmp_path):
    f = FakeFlash()
    code, text = run(f, "backup", backups=tmp_path)
    assert code == 0, text
    d, binp = files(tmp_path)
    blob = binp.read_bytes()
    assert blob == bytes(f.flash)
    assert (d / "flash-16mb.bin.sha256").read_text().split()[0] == hashlib.sha256(blob).hexdigest()
    assert (d / "otadata-original.bin").read_bytes() == f.get(0xE000, 0x2000)
    rec = json.loads((d / "backup.json").read_text())
    assert rec["method"] == "double-read" and rec["mac"] == "aa:bb:cc:dd:ee:01"
    assert f.writes == []  # backup is read-only
    assert not (d / "flash-16mb.bin.partial").exists()
    # the NVS contents are never printed
    assert "spiffs-data" not in text


def test_double_read_mismatch_is_detected(tmp_path):
    f = FakeFlash()
    seen = {}

    def flip(off, size, data):
        if off == 5 * CHUNK:
            seen[off] = seen.get(off, 0) + 1
            if seen[off] == 2:  # the second full read disagrees
                b = bytearray(data)
                b[100] ^= 1
                return bytes(b)
        return data

    f.read_hook = flip
    code, text = run(f, "backup", backups=tmp_path)
    assert code == 1 and "second read differs" in text and hex(5 * CHUNK) in text
    d, binp = files(tmp_path)
    assert not binp.exists() and not (d / "backup.json").exists()  # nothing trusted is left behind


def test_transient_read_errors_are_retried(tmp_path):
    f = FakeFlash()
    f.read_failures[3 * CHUNK] = 2  # fails twice, third try succeeds
    code, text = run(f, "backup", backups=tmp_path)
    assert code == 0, text


def test_persistent_read_error_then_resume(tmp_path):
    f = FakeFlash()
    f.read_failures[7 * CHUNK] = 99
    code, text = run(f, "backup", backups=tmp_path)
    assert code == 1
    d, binp = files(tmp_path)
    part = d / "flash-16mb.bin.partial"
    assert part.exists() and part.stat().st_size == 7 * CHUNK
    f.read_failures.clear()
    f.cmds.clear()
    code, text = run(f, "backup", backups=tmp_path)
    assert code == 0 and "resuming first read at %s" % hex(7 * CHUNK) in text
    assert binp.read_bytes() == bytes(f.flash)


def test_verify_existing_passes_with_changed_nvs(tmp_path):
    f = FakeFlash()
    existing = bytearray(f.flash)
    existing[NVS + 10] ^= 0xFF  # nvs differs: allowed
    ex = tmp_path / "existing.bin"
    ex.write_bytes(bytes(existing))
    code, text = run(f, "backup", "--verify-existing", str(ex), backups=tmp_path / "b")
    assert code == 0, text
    rec = json.loads((tmp_path / "b" / "aa-bb-cc-dd-ee-01" / "backup.json").read_text())
    assert rec["method"] == "verify-existing"
    assert f.writes == []


def test_verify_existing_fails_with_changed_bank(tmp_path):
    f = FakeFlash()
    for region, off in (("app0", APP0 + 5000), ("app1", APP1 + 100), ("otadata", 0xE000 + 40), ("bootloader", 0x100)):
        existing = bytearray(f.flash)
        existing[off] ^= 0x01
        ex = tmp_path / ("existing-%s.bin" % region)
        ex.write_bytes(bytes(existing))
        code, text = run(f, "backup", "--verify-existing", str(ex), backups=tmp_path / "b")
        assert code == 1 and region in text and "make a new backup" in text, (region, text)
    assert not (tmp_path / "b" / "aa-bb-cc-dd-ee-01" / "backup.json").exists()


def test_verify_existing_wrong_size(tmp_path):
    ex = tmp_path / "short.bin"
    ex.write_bytes(b"\x00" * 1000)
    code, text = run(FakeFlash(), "backup", "--verify-existing", str(ex), backups=tmp_path / "b")
    assert code == 1 and "16 MB" in text


def test_backup_refused_when_preflight_refuses(tmp_path):
    code, text = run(FakeFlash(flash="8MB"), "backup", backups=tmp_path)
    assert code == 1 and not any(tmp_path.iterdir())


def test_backup_resets_the_chip_at_the_end(tmp_path):
    f = FakeFlash()
    code, text = run(f, "backup", backups=tmp_path)
    assert code == 0, text
    assert f.resets == ["read-mac"]
