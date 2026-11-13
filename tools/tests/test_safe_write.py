import pytest

from fakes import APP0, APP1, BANK_SIZE, NVS, OTADATA, REAL_ENTRIES, FakeFlash
from ptable import Partition, encode_table, parse_table
from safe_write import SafeWriteRefused, SafeWriteVerifyError, safe_write


@pytest.fixture
def fake():
    return FakeFlash()


@pytest.fixture
def table(fake):
    return parse_table(fake.get(0x8000, 0x1000))


@pytest.mark.parametrize("offset", [0x0, 0x1000, 0x7000, 0x8000, 0x8000 + 0x800, 0x8F000 // 16])
def test_refuses_below_9000(fake, table, offset):
    with pytest.raises(SafeWriteRefused, match="0x9000"):
        safe_write(fake, offset, b"\x00" * 0x1000, table)
    assert fake.writes == []


@pytest.mark.parametrize("offset,length,why", [
    (NVS, 0x1000, "nvs"),
    (0xC90000, 0x1000, "spiffs"),
    (0xFF0000, 0x1000, "coredump"),
    (OTADATA - 0x1000, 0x1000, "before otadata"),
    (OTADATA + 0x1000, 0x2000, "crosses otadata end"),
    (APP0 + BANK_SIZE - 0x1000, 0x2000, "crosses app0 end into app1"),
    (APP1 + BANK_SIZE - 0x1000, 0x2000, "crosses app1 end into spiffs"),
    (0x100000 * 20, 0x1000, "beyond flash"),
])
def test_refuses_outside_otadata_and_banks(fake, table, offset, length, why):
    with pytest.raises(SafeWriteRefused):
        safe_write(fake, offset, b"\x00" * length, table)
    assert fake.writes == [], why


def test_refuses_unaligned_and_empty(fake, table):
    with pytest.raises(SafeWriteRefused, match="aligned"):
        safe_write(fake, APP1 + 1, b"\x00" * 0x1000, table)
    with pytest.raises(SafeWriteRefused, match="aligned"):
        safe_write(fake, APP1, b"\x00" * 100, table)
    with pytest.raises(SafeWriteRefused, match="empty"):
        safe_write(fake, APP1, b"", table)
    assert fake.writes == []


def test_refuses_unrecognised_table(fake):
    ents = [p for p in REAL_ENTRIES if p.name != "app1"]
    with pytest.raises(SafeWriteRefused, match="not a recognised"):
        safe_write(fake, OTADATA, b"\x00" * 0x1000, parse_table(encode_table(ents)))
    assert fake.writes == []


def test_writes_inside_otadata_and_banks_and_reads_back(fake, table):
    assert safe_write(fake, OTADATA + 0x1000, b"\x5a" * 0x1000, table) == "otadata"
    assert safe_write(fake, APP1, b"\xa5" * 0x2000, table) == "app1"
    assert safe_write(fake, APP1 + BANK_SIZE - 0x1000, b"\x11" * 0x1000, table) == "app1"  # last sector of the bank
    assert fake.get(APP1, 0x2000) == b"\xa5" * 0x2000
    assert len(fake.writes) == 3


def test_readback_mismatch_is_reported(fake, table):
    fake.corrupt_write_at = APP1 + 0x10
    with pytest.raises(SafeWriteVerifyError, match="mismatch"):
        safe_write(fake, APP1, b"\x00" * 0x1000, table)
