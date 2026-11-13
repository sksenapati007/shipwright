import struct

import pytest

from fakes import REAL_ENTRIES, build_image
from ptable import (CHIP_ID_ESP32S3, ImageError, Partition, TableError, check_image, encode_table,
                    image_extent, parse_table, recognise_dual_ota)

REAL_MD5 = "b32dcdb83b1674af27768c92b1f88a62"


def table(entries):
    return parse_table(encode_table(entries))


def test_real_table_parses_and_md5_matches_the_device():
    t = parse_table(encode_table(REAL_ENTRIES))
    assert t.md5_present and t.md5_ok
    assert t.raw[0x20 * 6 + 16:0x20 * 6 + 32].hex() == REAL_MD5  # the real device's MD5 line
    assert [(p.name, p.offset, p.size) for p in t.entries][2:4] == [("app0", 0x10000, 0x640000), ("app1", 0x650000, 0x640000)]
    assert recognise_dual_ota(t) == []
    assert t.banks()[1].offset == 0x650000 and t.otadata().offset == 0xE000


def test_bad_md5_not_recognised():
    raw = bytearray(encode_table(REAL_ENTRIES))
    raw[0x20 * 6 + 20] ^= 0xFF
    t = parse_table(bytes(raw))
    assert not t.md5_ok
    assert any("MD5" in p for p in recognise_dual_ota(t))


def test_missing_md5_line_not_recognised():
    raw = encode_table(REAL_ENTRIES)
    raw = raw[:0x20 * 6] + b"\xff" * (0x1000 - 0x20 * 6)
    assert any("MD5" in p for p in recognise_dual_ota(parse_table(raw)))


def test_factory_app_present():
    ents = REAL_ENTRIES + [Partition("factory", 0, 0x00, 0x1000000 - 0x20000, 0x10000)]
    probs = recognise_dual_ota(table(ents))
    assert any("factory" in p for p in probs)


def test_one_bank_only():
    ents = [p for p in REAL_ENTRIES if p.name != "app1"]
    assert any("two app partitions" in p for p in recognise_dual_ota(table(ents)))


def test_overlap():
    ents = list(REAL_ENTRIES)
    ents[3] = Partition("app1", 0, 0x11, 0x600000, 0x640000)
    assert any("overlap" in p for p in recognise_dual_ota(table(ents)))


def test_outside_flash():
    ents = list(REAL_ENTRIES)
    ents[5] = Partition("coredump", 1, 0x03, 0xFF8000, 0x10000)
    assert any("outside" in p for p in recognise_dual_ota(table(ents)))


def test_otadata_wrong_size_or_duplicated():
    ents = list(REAL_ENTRIES)
    ents[1] = Partition("otadata", 1, 0x00, 0xE000, 0x1000)
    assert any("0x2000" in p for p in recognise_dual_ota(table(ents)))
    ents = REAL_ENTRIES + [Partition("otadata2", 1, 0x00, 0xFE0000, 0x2000)]
    assert any("exactly one otadata" in p for p in recognise_dual_ota(table(ents)))


def test_freeink_doc_layout_is_recognised():
    ents = [
        Partition("nvs", 1, 0x02, 0x9000, 0x5000),
        Partition("otadata", 1, 0x00, 0xE000, 0x2000),
        Partition("app0", 0, 0x10, 0x10000, 0x7E0000),
        Partition("app1", 0, 0x11, 0x7F0000, 0x7E0000),
        Partition("spiffs", 1, 0x82, 0xFD0000, 0x14000),
        Partition("coredump", 1, 0x03, 0xFE4000, 0x1C000),
    ]
    t = table(ents)
    assert recognise_dual_ota(t) == []
    assert t.banks()[1].offset == 0x7F0000


def test_banks_must_fit_image():
    t = table(REAL_ENTRIES)
    assert recognise_dual_ota(t, image_size=0x640000) == []
    assert any("smaller than the image" in p for p in recognise_dual_ota(t, image_size=0x640001))


def test_garbage_entry_magic_raises():
    with pytest.raises(TableError):
        parse_table(b"\x00" * 64)


# ----- images
def test_good_image_accepted():
    img = build_image(9, 100_000, (b"SHIPWRIGHT-BOARD-V1:x4c;",), "v9")
    info = check_image(img, max_size=0x640000, expect_chip=CHIP_ID_ESP32S3, require_one_marker=True)
    assert info.length == len(img) and info.chip_id == 9 and info.is_shipwright and info.version == "v9"


def test_bad_magic_wrong_chip_checksum_sha_marker():
    with pytest.raises(ImageError, match="magic"):
        check_image(build_image(magic=0x00))
    with pytest.raises(ImageError, match="chip id"):
        check_image(build_image(5), expect_chip=9)
    with pytest.raises(ImageError, match="checksum"):
        check_image(build_image(bad_checksum=True))
    with pytest.raises(ImageError, match="sha256"):
        check_image(build_image(bad_sha=True))
    with pytest.raises(ImageError, match="appended sha256"):
        check_image(build_image(hash_appended=False))
    with pytest.raises(ImageError, match="exactly one"):
        check_image(build_image(markers=()), require_one_marker=True)
    m = b"SHIPWRIGHT-BOARD-V1:x4c;"
    with pytest.raises(ImageError, match="exactly one"):
        check_image(build_image(markers=(m, m)), require_one_marker=True)
    with pytest.raises(ImageError, match="larger than the bank"):
        check_image(build_image(size=5000), max_size=1000)
    with pytest.raises(ImageError, match="truncated"):
        check_image(build_image()[:-40])


def test_extent_needs_more_data_then_resolves():
    img = build_image(9, 50_000)
    assert image_extent(img[:20]) is None
    assert image_extent(img[:5000]) is None
    assert image_extent(img + b"\xff" * 100) == len(img)
