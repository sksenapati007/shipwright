"""install/revert/select must leave the chip running the firmware (hard reset) on every refusal or failure
once the chip answered, never parked in the ROM download stub."""
import pytest

from conftest import run
from fakes import APP0, CP_MARKER, SW_MARKER, FakeFlash, build_image

RESET = ["read-mac"]


def _img(tmp_path, data):
    p = tmp_path / "x.bin"
    p.write_bytes(data)
    return str(p)


def test_install_preflight_refusal_resets(tmp_path, sw_image, backups):
    f = FakeFlash(psram=None)
    code, text = run(f, "install", _img(tmp_path, sw_image), backups=backups)
    assert code == 1 and "REFUSED" in text and f.writes == []
    assert f.resets == RESET


def test_install_image_refusal_resets(tmp_path, backups):
    f = FakeFlash()
    code, text = run(f, "install", _img(tmp_path, build_image(9, 300_000, ())), backups=backups)
    assert code == 1 and f.writes == []
    assert f.resets == RESET


def test_install_missing_backup_resets(tmp_path, sw_image):
    f = FakeFlash()
    code, text = run(f, "install", _img(tmp_path, sw_image), backups=tmp_path / "none")
    assert code == 1 and f.writes == []
    assert f.resets == RESET


def test_install_write_failure_resets(tmp_path, sw_image, backups):
    f = FakeFlash()
    f.fail_at_write_call = 1
    code, text = run(f, "install", _img(tmp_path, sw_image), backups=backups)
    assert code != 0
    assert f.resets == RESET


def test_install_success_resets_exactly_once(tmp_path, sw_image, backups):
    f = FakeFlash()
    assert run(f, "install", _img(tmp_path, sw_image), backups=backups)[0] == 0
    assert f.resets == RESET


def test_revert_without_backup_resets(tmp_path):
    f = FakeFlash()
    code, text = run(f, "revert", backups=tmp_path / "none")
    assert code == 1 and f.writes == []
    assert f.resets == RESET


def test_revert_preflight_refusal_resets(backups):
    f = FakeFlash(psram=None)
    code, text = run(f, "revert", backups=backups)
    assert code == 1 and f.writes == []
    assert f.resets == RESET


def test_revert_write_failure_resets(tmp_path, sw_image, backups):
    f = FakeFlash()
    assert run(f, "install", _img(tmp_path, sw_image), backups=backups)[0] == 0
    f.flash[APP0 + 3000] ^= 0xFF
    f.resets.clear()
    f.writes.clear()
    f.fail_at_write_call = 1
    code, text = run(f, "revert", backups=backups)
    assert code != 0
    assert f.resets == RESET


def test_select_unbootable_refusal_resets(backups):
    f = FakeFlash()  # app1 holds a non-S3 image
    code, text = run(f, "select", "app1", backups=backups)
    assert code == 1 and "bootable" in text and f.writes == []
    assert f.resets == RESET


def test_select_preflight_refusal_resets(backups):
    f = FakeFlash(psram=None)
    code, text = run(f, "select", "app0", backups=backups)
    assert code == 1 and f.writes == []
    assert f.resets == RESET


def test_select_noop_resets(backups):
    f = FakeFlash()
    code, text = run(f, "select", "app0", backups=backups)
    assert code == 0 and "already live" in text
    assert f.resets == RESET
