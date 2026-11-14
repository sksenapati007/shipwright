import pytest

from conftest import run
from fakes import APP0, CP_MARKER, SW_MARKER, FakeFlash, build_image, efuse_text
from preflight import EFUSE_REQUIRED_ZERO, parse_efuse_summary, run_preflight


def refused(fake, **kw):
    r = run_preflight(fake, **kw)
    assert not r.ok
    return " | ".join(r.failures)


def test_pristine_device_passes_and_reports_facts():
    r = run_preflight(FakeFlash())
    assert r.ok, r.failures
    assert r.chip.startswith("ESP32-S3") and r.flash == "16MB" and r.psram == "8MB"
    assert r.live_bank == 0 and r.board_tag == "confirmed"
    assert r.banks[0].describe().startswith("chip id 9") and r.banks[1].info.chip_id == 5
    assert r.efuses["DIS_DOWNLOAD_MODE"] == 0 and "BLOCK_USR_DATA" in r.user_data


def test_preflight_never_writes():
    f = FakeFlash()
    run_preflight(f)
    assert f.writes == []
    esptool_cmds = {c[0] for c in f.cmds if c[1] != "-"}  # module calls (the fuse reader) are logged with "-"
    assert esptool_cmds <= {"flash-id", "read-mac", "get-security-info", "read-flash"}


def test_wrong_chip():
    assert "expected ESP32-S3" in refused(FakeFlash(chip="ESP32-C3 (QFN32)"))


def test_flash_8mb():
    assert "expected 16MB" in refused(FakeFlash(flash="8MB"))


def test_no_psram():
    assert "PSRAM" in refused(FakeFlash(psram=None))


def test_cannot_talk():
    f = FakeFlash()
    f.talk_fail = True
    assert "cannot talk" in refused(f)


def test_secure_boot_and_flash_encryption():
    assert "secure boot" in refused(FakeFlash(secure_boot="Enabled"))
    assert "flash encryption" in refused(FakeFlash(flash_enc="Enabled"))


@pytest.mark.parametrize("field", EFUSE_REQUIRED_ZERO)
def test_each_efuse_field_nonzero_refuses(field):
    msg = refused(FakeFlash(efuses={field: 1}))
    assert field in msg


def test_efuse_field_missing_refuses():
    f = FakeFlash()
    f.run_module = lambda m, a: efuse_text().replace("USB_PHY_SEL", "OTHER")
    assert "USB_PHY_SEL not found" in refused(f)


def test_efuse_parse():
    d = parse_efuse_summary(efuse_text({"SPI_BOOT_CRYPT_CNT": 1}))
    assert d["SPI_BOOT_CRYPT_CNT"] == 1 and d["DIS_DOWNLOAD_MODE"] == 0


def test_foreign_board_tag():
    other = build_image(9, 100_000, (b"CROSSPOINT-BOARD-V1:x4s3;",), seed=3)
    assert "another board" in refused(FakeFlash(app0=other))
    # a foreign tag is not overridable by the confirm phrase
    assert "another board" in refused(FakeFlash(app0=other), confirm_board="x4c")


def test_no_tag_refused_without_confirm_phrase():
    untagged = build_image(9, 100_000, (), seed=4)
    assert "--i-confirm-board x4c" in refused(FakeFlash(app0=untagged))
    assert "--i-confirm-board x4c" in refused(FakeFlash(app0=untagged), confirm_board="x4s3")
    r = run_preflight(FakeFlash(app0=untagged), confirm_board="x4c")
    assert r.ok and r.board_tag == "none"


def test_shipwright_tag_accepted_in_live_bank():
    sw = build_image(9, 100_000, (SW_MARKER,), seed=5)
    f = FakeFlash(app0=sw)
    assert run_preflight(f).ok


def test_unrecognised_layout_refuses_with_zero_writes():
    from fakes import REAL_ENTRIES
    ents = [p for p in REAL_ENTRIES if p.name != "app1"]
    f = FakeFlash(table_entries=ents)
    assert "not recognised" in refused(f)
    assert f.writes == []


def test_check_cli_exit_codes_and_no_nvs_dump():
    f = FakeFlash()
    code, text = run(f, "check")
    assert code == 0 and "preflight:      ok" in text and "app1 @ 0x650000" in text
    assert "nvs" in text and "spiffs" in text  # table listing only
    code, text = run(FakeFlash(psram=None), "check")
    assert code == 1 and "REFUSED" in text
    code, text = run(FakeFlash(psram=None), "status")
    assert code == 0  # status prints, no refusal exit


def test_status_and_check_reset_the_chip_out_of_download_mode():
    for cmd in ("status", "check"):
        f = FakeFlash()
        code, _ = run(f, cmd)
        assert code == 0 and f.resets == ["read-mac"], cmd
    f = FakeFlash(psram=None)  # refusal path: the chip answered, so it is still reset
    code, _ = run(f, "check")
    assert code == 1 and f.resets == ["read-mac"]
    f = FakeFlash()
    f.talk_fail = True  # chip never answered: nothing to reset
    run(f, "status")
    assert f.resets == []


def _fixture(name):
    from fakes import _fixture as f
    return f(name)


def test_real_json_fixture_finds_every_required_field_including_usb_phy_sel():
    d = parse_efuse_summary(_fixture("efuse_summary.json"))
    assert all(d[k] == 0 for k in EFUSE_REQUIRED_ZERO)


def test_real_text_fixture_wrapped_lines_are_joined():
    # the fuse reader (5.6) wraps USB_PHY_SEL's long value onto a '   = ...' continuation line
    text = _fixture("efuse_summary.txt")
    assert "\n   = internal PHY" in text
    d = parse_efuse_summary(text)
    assert all(d[k] == 0 for k in EFUSE_REQUIRED_ZERO)
    flipped = text.replace("PHY is assigned to USB OTG R/W (0b0)", "PHY is assigned to USB OTG R/W (0b1)")
    assert parse_efuse_summary(flipped)["USB_PHY_SEL"] == 1


def test_json_nonzero_and_garbage_fail_closed():
    assert "USB_PHY_SEL is 1" in refused(FakeFlash(efuses={"USB_PHY_SEL": 1}))
    f = FakeFlash()
    f.run_module = lambda m, a: "banner\n{ not json"
    assert "not found" in refused(f)
    f.run_module = lambda m, a: efuse_text().replace('"raw_value": "0x0"', '"raw_value": "zero"')
    assert "not found" in refused(f)


def test_runner_asks_for_json():
    f = FakeFlash()
    seen = []
    orig = f.run_module
    f.run_module = lambda m, a: (seen.append(a), orig(m, a))[1]
    run_preflight(f)
    assert seen[0][-2:] == ["--format", "json"]
