import pytest

import otadata as o
import ptable
from conftest import run
from fakes import APP0, APP1, CP_MARKER, OTADATA, SW_MARKER, FakeFlash, build_image
from ptable import CHUNK, check_image, image_extent

WRITE = lambda f: [w for w in f.writes]


def install(fake, image_path, backups, *extra):
    return run(fake, "install", str(image_path), *extra, backups=backups)


@pytest.fixture
def img_path(tmp_path, sw_image):
    p = tmp_path / "sw.bin"
    p.write_bytes(sw_image)
    return p


def bank_image(fake, base):
    raw = fake.get(base, 0x640000)
    return raw[:image_extent(raw)]


def live_bank_state(fake):
    ents, bank = fake.live()
    i = o.live_sector(ents)
    return bank, ents[i]


def test_fresh_install_writes_only_app1_then_otadata(img_path, backups, sw_image):
    f = FakeFlash()
    before0 = f.get(APP0, 0x640000)
    code, text = install(f, img_path, backups)
    assert code == 0, text
    assert bank_image(f, APP1) == sw_image
    assert f.get(APP0, 0x640000) == before0  # CrossPoint untouched
    bank, ent = live_bank_state(f)
    assert bank == 1 and ent.seq == 6 and ent.state == o.STATE_NEW  # seq 6 in sector 1, state NEW
    assert o.decode_sectors(f.get(OTADATA, 0x2000))[1].seq == 6
    # three-step order for a fresh install: image pieces, then otadata; nothing else
    offs = [w[0] for w in f.writes]
    assert offs[:-1] == [APP1 + i * CHUNK for i in range(3)]  # 3 MB image: three 1 MB pieces
    assert offs[-1] == OTADATA + 0x1000
    assert f.resets == ["read-mac"]  # hard reset at the end
    # nothing outside app1 and otadata, nothing below 0x9000
    assert all(APP1 <= o_ < APP1 + 0x640000 or o_ >= OTADATA and o_ < OTADATA + 0x2000 for o_ in offs)


def test_reinstall_over_live_shipwright_switches_first(img_path, backups, sw_image):
    old = build_image(9, 500_000, (SW_MARKER,), "old", seed=31)
    f = FakeFlash(app1=old, ota=((5, o.STATE_VALID), (6, o.STATE_VALID)))
    assert live_bank_state(f)[0] == 1
    code, text = install(f, img_path, backups)
    assert code == 0, text
    offs = [w[0] for w in f.writes]
    assert offs[0] == OTADATA + 0x0 and offs[-1] == OTADATA + 0x1000  # step 1 then step 3
    assert o.decode_sectors(f.get(OTADATA, 0x2000))[0].seq == 7  # step 1: select app0 -> seq 7 sector 0
    assert bank_image(f, APP1) == sw_image
    bank, ent = live_bank_state(f)
    assert bank == 1 and ent.seq == 8 and ent.state == o.STATE_NEW


def test_reinstall_refused_when_no_bootable_fallback(img_path, backups):
    old = build_image(9, 500_000, (SW_MARKER,), "old", seed=31)
    f = FakeFlash(app0=build_image(5, 100_000, (), seed=7), app1=old, ota=((None, 0), (6, o.STATE_VALID)))
    # live bank is app1 (seq 6); app0 holds a C3 image. Tag is Shipwright, so preflight passes.
    code, text = install(f, img_path, backups)
    assert code == 1 and f.writes == []


# ---- target bank rule
def test_target_rule_prefers_bank_with_shipwright(img_path, backups):
    sw = build_image(9, 400_000, (SW_MARKER,), seed=8)
    f = FakeFlash(app1=sw)  # CrossPoint live in app0; Shipwright already in app1
    code, text = install(f, img_path, backups)
    assert code == 0 and "target bank: app1" in text


def test_target_rule_unbootable_bank(img_path, backups):
    f = FakeFlash()  # app1 = C3 image
    code, text = install(f, img_path, backups)
    assert code == 0 and "target bank: app1" in text


def test_target_rule_refuses_when_both_bootable_unless_typed(img_path, backups):
    other = build_image(9, 400_000, (CP_MARKER,), "cp-b", seed=9)
    f = FakeFlash(app1=other)
    code, text = install(f, img_path, backups)
    assert code == 1 and "--replace-fallback" in text and f.writes == []
    code, text = install(f, img_path, backups, "--replace-fallback")
    # the fallback bank differs from nothing in the backup (backup app1 was C3), so the stale-backup rule applies
    assert code == 1 and "differs from the backup" in text and f.writes == []


def test_replace_fallback_with_matching_backup(tmp_path, img_path):
    other = build_image(9, 400_000, (CP_MARKER,), "cp-b", seed=9)
    f = FakeFlash(app1=other)
    b = tmp_path / "b"
    assert run(f, "backup", backups=b)[0] == 0
    code, text = install(f, img_path, b)
    assert code == 1 and "--replace-fallback" in text
    code, text = install(f, img_path, b, "--replace-fallback")
    assert code == 0 and "target bank: app1" in text
    # the backup holds both originals, so the replaced bank is recoverable from it


# ---- image acceptance and refusals: zero writes
@pytest.mark.parametrize("name,image,msg", [
    ("no marker", build_image(9, 300_000, ()), "exactly one"),
    ("two markers", build_image(9, 300_000, (SW_MARKER, SW_MARKER)), "exactly one"),
    ("crosspoint marker only", build_image(9, 300_000, (CP_MARKER,)), "exactly one"),
    ("wrong chip id", build_image(5, 300_000, (SW_MARKER,)), "chip id"),
    ("bad checksum", build_image(9, 300_000, (SW_MARKER,), bad_checksum=True), "checksum"),
    ("bad sha", build_image(9, 300_000, (SW_MARKER,), bad_sha=True), "sha256"),
    ("bad magic", build_image(9, 300_000, (SW_MARKER,), magic=0x00), "magic"),
    ("oversized", build_image(9, 0x640000 + 1000, (SW_MARKER,)), "larger than the bank"),
])
def test_image_refusals(tmp_path, backups, name, image, msg):
    p = tmp_path / "x.bin"
    p.write_bytes(image)
    f = FakeFlash()
    code, text = install(f, p, backups)
    assert code == 1 and msg in text, text
    assert f.writes == []


def test_install_requires_a_backup(tmp_path, img_path):
    f = FakeFlash()
    code, text = install(f, img_path, tmp_path / "none")
    assert code == 1 and "no verified backup" in text and f.writes == []


def test_install_rejects_tampered_or_foreign_backup(tmp_path, img_path, backups):
    d = backups / "aa-bb-cc-dd-ee-01"
    f = FakeFlash()
    blob = bytearray((d / "flash-16mb.bin").read_bytes())
    blob[APP0 + 1000] ^= 1
    (d / "flash-16mb.bin").write_bytes(bytes(blob))
    code, text = install(f, img_path, backups)
    assert code == 1 and "does not match" in text and f.writes == []
    # a backup recorded for another chip
    f2 = FakeFlash(mac="aa:bb:cc:dd:ee:02")
    code, text = install(f2, img_path, backups)
    assert code == 1 and "no verified backup" in text and f2.writes == []


def test_install_refuses_stale_backup_of_fallback(img_path, backups):
    f = FakeFlash()
    f.flash[APP0 + 5000] ^= 0xFF  # CrossPoint changed after the backup: image checksum now fails too
    f.put(APP0, build_image(9, 210_000, (CP_MARKER,), "cp-newer", seed=77))
    code, text = install(f, img_path, backups)
    assert code == 1 and "differs from the backup" in text and f.writes == []


def test_install_refused_by_preflight(img_path, backups):
    f = FakeFlash(psram=None)
    code, text = install(f, img_path, backups)
    assert code == 1 and "REFUSED" in text and f.writes == []


def test_no_flag_skips_backup_or_preflight():
    import shipwright_flash as sf
    for flag in ("--skip-backup", "--no-backup", "--skip-preflight", "--force"):
        with pytest.raises(SystemExit):
            sf.build_parser().parse_args(["--port", "x", "install", "img.bin", flag])


# ---- resume
def test_resume_after_failure_at_0x818000(img_path, backups, sw_image):
    f = FakeFlash()
    f.fail_at_offset = 0x818000
    code, text = install(f, img_path, backups)
    assert code == 1 and "power lost" in text
    bank, _ = live_bank_state(f)
    assert bank == 0  # still CrossPoint
    f.fail_at_offset = None
    f.writes.clear()
    code, text = install(f, img_path, backups)
    assert code == 0, text
    assert bank_image(f, APP1) == sw_image
    piece_writes = [w[0] for w in f.writes if APP1 <= w[0] < APP1 + 0x640000]
    assert piece_writes[0] == 0x750000  # resumed in the piece containing 0x818000
    assert 0x650000 not in piece_writes  # the already verified first piece was not rewritten
    assert "already correct, skipped" in text


# ---- power loss after every step
def _writes_needed(make, img_path, backups):
    f = make()
    assert install(f, img_path, backups)[0] == 0
    return len(f.writes)


SCENARIOS = {
    "fresh": lambda: FakeFlash(),
    "reinstall": lambda: FakeFlash(app1=build_image(9, 500_000, (SW_MARKER,), "old", seed=31),
                                   ota=((5, o.STATE_VALID), (6, o.STATE_VALID))),
}


@pytest.mark.parametrize("scenario", sorted(SCENARIOS))
@pytest.mark.parametrize("tear", [0, 100, 0x800])
def test_power_loss_after_every_write_leaves_a_live_selection(scenario, tear, img_path, backups):
    make = SCENARIOS[scenario]
    n = _writes_needed(make, img_path, backups)
    assert n >= 3
    for k in range(1, n + 1):
        f = make()
        f.fail_at_write_call = k
        f.tear = tear
        code, _ = install(f, img_path, backups)
        assert code == 1, (scenario, k)
        ents, bank = f.live()
        i = o.live_sector(ents)
        assert i is not None, "no live otadata entry after loss at write %d" % k
        base = (APP0, APP1)[bank]
        raw = f.get(base, 0x640000)
        info = check_image(raw[:image_extent(raw)], expect_chip=9)  # the selected bank holds a bootable image
        if ents[i].state == o.STATE_NEW:  # only a complete step 3 entry can leave NEW selected
            assert info.is_shipwright and k == n
        # a rerun finishes the job
        f.fail_at_write_call = None
        code, text = install(f, img_path, backups)
        assert code == 0, (scenario, k, text)
        assert live_bank_state(f)[0] == 1


def test_torn_step3_sector_leaves_previous_entry(img_path, backups):
    f = FakeFlash()
    n = _writes_needed(lambda: FakeFlash(), img_path, backups)
    f.fail_at_write_call = n  # the final otadata write
    f.tear = 20  # half an entry programmed: crc fails
    install(f, img_path, backups)
    ents = o.decode_sectors(f.get(OTADATA, 0x2000))
    assert not ents[1].crc_ok and ents[0].live and o.live_bank(ents) == 0


def test_otadata_write_failure_reported_when_readback_differs(img_path, backups):
    f = FakeFlash()
    f.corrupt_write_at = OTADATA + 0x1000 + 24  # corrupt the state byte of the new entry
    code, text = install(f, img_path, backups)
    assert code == 1 and "mismatch" in text
    ents = o.decode_sectors(f.get(OTADATA, 0x2000))
    # the previous live entry is still intact in the other sector (S7); the failure was reported
    assert ents[0].seq == 5 and ents[0].crc_ok and ents[0].state == o.STATE_VALID
