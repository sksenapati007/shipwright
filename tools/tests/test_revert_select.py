import otadata as o
from conftest import run
from fakes import APP0, APP1, CP_MARKER, OTADATA, SW_MARKER, FakeFlash, build_image
from ptable import image_extent


def installed(tmp_path, sw_image, backups):
    f = FakeFlash()
    p = tmp_path / "sw.bin"
    p.write_bytes(sw_image)
    assert run(f, "install", str(p), backups=backups)[0] == 0
    f.writes.clear()
    f.resets.clear()
    return f


def live(f):
    ents, bank = f.live()
    return bank, ents[o.live_sector(ents)]


def test_revert_when_fallback_still_holds_backed_up_image_writes_only_otadata(tmp_path, sw_image, backups):
    f = installed(tmp_path, sw_image, backups)
    assert live(f)[0] == 1
    code, text = run(f, "revert", backups=backups)
    assert code == 0, text
    assert "still holds the backed-up image" in text
    assert [w[0] for w in f.writes] == [OTADATA]  # seq 7 into sector 0, nothing else
    bank, ent = live(f)
    assert bank == 0 and ent.seq == 7 and ent.state == o.STATE_VALID
    assert f.resets == ["read-mac"]


def test_revert_rewrites_a_damaged_fallback_from_the_backup(tmp_path, sw_image, backups):
    f = installed(tmp_path, sw_image, backups)
    original = f.get(APP0, 0x640000)
    f.flash[APP0 + 3000] ^= 0xFF  # damage CrossPoint's bank
    code, text = run(f, "revert", backups=backups)
    assert code == 0, text
    assert "restoring it from the backup" in text
    assert f.get(APP0, 0x640000)[:image_extent(original)] == original[:image_extent(original)]
    offs = [w[0] for w in f.writes]
    assert any(APP0 <= x < APP0 + 0x640000 for x in offs)
    assert all(not (APP1 <= x < APP1 + 0x640000) for x in offs)  # Shipwright bank untouched
    bank, ent = live(f)
    assert bank == 0 and ent.state == o.STATE_VALID


def test_revert_with_wiped_fallback(tmp_path, sw_image, backups):
    f = installed(tmp_path, sw_image, backups)
    f.flash[APP0:APP0 + 0x640000] = b"\xff" * 0x640000
    code, text = run(f, "revert", backups=backups)
    assert code == 0 and live(f)[0] == 0


def test_revert_needs_a_backup(tmp_path):
    f = FakeFlash()
    code, text = run(f, "revert", backups=tmp_path / "nothing")
    assert code == 1 and f.writes == []


def test_revert_when_already_original_is_a_noop_selection(backups):
    f = FakeFlash()
    code, text = run(f, "revert", backups=backups)
    assert code == 0 and f.writes == [] and "already the live bank" in text


def test_revert_power_loss_keeps_a_live_selection(tmp_path, sw_image, backups):
    for k in (1, 2, 3):
        f = installed(tmp_path, sw_image, backups)
        f.flash[APP0 + 3000] ^= 0xFF
        f.fail_at_write_call = k
        f.tear = 50
        run(f, "revert", backups=backups)
        ents, bank = f.live()
        assert o.live_sector(ents) is not None
        base = (APP0, APP1)[bank]
        raw = f.get(base, 0x640000)
        assert image_extent(raw) is not None  # the selected bank still holds a structurally complete image
    # then a clean revert recovers
    f.fail_at_write_call = None
    assert run(f, "revert", backups=backups)[0] == 0


def test_select_validates_bank_and_writes_otadata_only(tmp_path, sw_image, backups):
    f = installed(tmp_path, sw_image, backups)
    code, text = run(f, "select", "app0", backups=backups)
    assert code == 0 and [w[0] for w in f.writes] == [OTADATA] and live(f)[0] == 0
    f.writes.clear()
    code, text = run(f, "select", "app1", backups=backups)
    assert code == 0 and live(f)[0] == 1 and live(f)[1].state == o.STATE_NEW  # Shipwright image: NEW
    assert [w[0] for w in f.writes] == [OTADATA + 0x0] or [w[0] for w in f.writes] == [OTADATA + 0x1000]


def test_select_refuses_unbootable_bank_and_noops_on_live(backups):
    f = FakeFlash()  # app1 holds the C3 image
    code, text = run(f, "select", "app1", backups=backups)
    assert code == 1 and "bootable" in text and f.writes == []
    code, text = run(f, "select", "app0", backups=backups)
    assert code == 0 and "already live" in text and f.writes == []


def test_select_empty_bank_refused(backups):
    f = FakeFlash(app1=b"")
    f.flash[APP1:APP1 + 0x640000] = b"\xff" * 0x640000
    code, text = run(f, "select", "app1", backups=backups)
    assert code == 1 and f.writes == []


def test_status_after_install_shows_new_state(tmp_path, sw_image, backups):
    f = installed(tmp_path, sw_image, backups)
    code, text = run(f, "status", backups=backups)
    assert code == 0 and "state NEW" in text and "live bank:      app1" in text and "tags SHIPWRIGHT:x4c" in text
