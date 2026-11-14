"""Audit F2 (original backup is never overwritten), F8 (stale .partial), F9 (manual path on refusal)."""
import hashlib

import otadata as o
from conftest import run
from fakes import APP0, APP1, SW_MARKER, FakeFlash, build_image
from ptable import CHUNK, image_extent

D = "aa-bb-cc-dd-ee-01"


def install(f, tmp_path, name, image, backups):
    p = tmp_path / name
    p.write_bytes(image)
    code, text = run(f, "install", str(p), backups=backups)
    assert code == 0, text


def test_audit_scenario_backup_bringup_backup_full_revert_gets_crosspoint(tmp_path):
    b = tmp_path / "b"
    f = FakeFlash()
    original_app0 = f.get(APP0, 0x640000)
    assert run(f, "backup", backups=b)[0] == 0
    orig_bin = (b / D / "flash-16mb.bin").read_bytes()
    orig_rec = (b / D / "backup.json").read_text()
    orig_ota = (b / D / "otadata-original.bin").read_bytes()

    bringup = build_image(9, 400_000, (SW_MARKER,), "bringup", seed=31)
    install(f, tmp_path, "bringup.bin", bringup, b)
    assert f.live()[1] == 1

    code, text = run(f, "backup", backups=b)  # second backup, taken while Shipwright is live
    assert code == 0, text
    assert "original backup is kept" in text
    assert (b / D / "flash-16mb.bin").read_bytes() == orig_bin
    assert (b / D / "backup.json").read_text() == orig_rec
    assert (b / D / "otadata-original.bin").read_bytes() == orig_ota
    later = [p for p in (b / D).glob("flash-16mb-*.bin")]
    assert len(later) == 1 and later[0].read_bytes() == bytes(f.flash)
    assert (b / D / (later[0].name + ".sha256")).read_text().split()[0] == hashlib.sha256(bytes(f.flash)).hexdigest()

    full = build_image(9, 3_000_000, (SW_MARKER,), "full", seed=32)
    install(f, tmp_path, "full.bin", full, b)

    code, text = run(f, "revert", backups=b)
    assert code == 0, text
    ents, bank = f.live()
    assert bank == 0  # CrossPoint's bank
    n = image_extent(original_app0)
    assert f.get(APP0, n) == original_app0[:n]


def test_revert_picks_the_non_shipwright_bank_even_if_original_was_taken_with_shipwright_live(tmp_path):
    # first backup taken while a Shipwright image is live in app1 and CrossPoint sits in app0
    sw = build_image(9, 300_000, (SW_MARKER,), "sw", seed=41)
    f = FakeFlash(app1=sw, ota=((5, o.STATE_VALID), (6, o.STATE_NEW)))
    assert f.live()[1] == 1
    b = tmp_path / "b"
    assert run(f, "backup", backups=b)[0] == 0
    assert run(f, "revert", backups=b)[0] == 0
    assert f.live()[1] == 0


def test_stale_partial_with_wrong_bytes_is_discarded_not_blocking(tmp_path):
    b = tmp_path / "b"
    d = b / D
    d.mkdir(parents=True)
    (d / "flash-16mb.bin.partial").write_bytes(b"\x5a" * (4 * CHUNK))  # from a device that no longer exists
    f = FakeFlash()
    code, text = run(f, "backup", backups=b)
    assert code == 0, text
    assert "discarded flash-16mb.bin.partial" in text
    assert (d / "flash-16mb.bin").read_bytes() == bytes(f.flash)
    assert not (d / "flash-16mb.bin.partial").exists()


def test_stale_partial_corrupt_in_the_middle_is_removed_on_mismatch_then_next_run_succeeds(tmp_path):
    b = tmp_path / "b"
    f = FakeFlash()
    d = b / D
    d.mkdir(parents=True)
    good = bytes(f.flash[:6 * CHUNK])
    bad = bytearray(good)
    bad[3 * CHUNK + 5] ^= 0xFF  # first and last chunk match; the middle does not
    (d / "flash-16mb.bin.partial").write_bytes(bytes(bad))
    code, text = run(f, "backup", backups=b)
    assert code == 1 and "second read differs" in text
    assert not (d / "flash-16mb.bin.partial").exists()
    code, text = run(f, "backup", backups=b)
    assert code == 0, text


def test_oversized_partial_is_discarded(tmp_path):
    b = tmp_path / "b"
    d = b / D
    d.mkdir(parents=True)
    (d / "flash-16mb.bin.partial").write_bytes(b"\x00" * (17 * CHUNK))
    code, text = run(FakeFlash(), "backup", backups=b)
    assert code == 0, text


def test_revert_refusal_prints_the_manual_path(tmp_path, backups):
    sw = build_image(9, 300_000, (SW_MARKER,), "sw", seed=51)
    f = FakeFlash()
    install(f, tmp_path, "sw.bin", sw, backups)
    # CrossPoint's bank (app0) is damaged and made live; the other bank cannot boot
    f.flash[APP0 + 3000] ^= 0xFF
    f.flash[APP1:APP1 + 0x640000] = b"\xff" * 0x640000
    ents, bank = f.live()
    seq, sector = o.plan_write(ents, 0)
    f.put(0xE000 + sector * 0x1000, o.encode_sector(seq, o.STATE_VALID))
    f.writes.clear()
    code, text = run(f, "revert", "--i-confirm-board", "x4c", backups=backups)
    assert code == 1 and "Manual path" in text and "GPIO0" in text and "select" in text
    assert f.writes == []
