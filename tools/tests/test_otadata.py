import json
import os

import pytest

import otadata as o
from fakes import FakeFlash

HERE = os.path.dirname(os.path.abspath(__file__))
VECTORS = json.load(open(os.path.join(HERE, "..", "..", "docs", "protocol", "otadata-vectors.json")))


def test_real_device_crc_bytes():
    # seq 1, 4, 5 from the real device (plan 2.8)
    assert o.crc_for_seq(1).to_bytes(4, "little").hex() == "9a984347"
    assert o.crc_for_seq(4).to_bytes(4, "little").hex() == "a8689d70"
    assert o.crc_for_seq(5).to_bytes(4, "little").hex() == "cd0f21c8"


def test_entry_layout():
    e = o.encode_entry(5, o.STATE_VALID)
    assert len(e) == 32 and e[:4] == bytes([5, 0, 0, 0]) and e[4:24] == b"\xff" * 20
    assert e[24:28] == bytes([2, 0, 0, 0]) and e[28:].hex() == "cd0f21c8"
    assert len(o.encode_sector(5, 2)) == 0x1000


@pytest.mark.parametrize("v", VECTORS["crc"], ids=lambda v: "seq%d" % v["seq"])
def test_vector_crc(v):
    assert o.crc_for_seq(v["seq"]).to_bytes(4, "little").hex() == v["crc_le_hex"]


@pytest.mark.parametrize("v", VECTORS["entries"], ids=lambda v: v["name"])
def test_vector_entries(v):
    e = o.decode_entry(bytes.fromhex(v["hex"]))
    assert (e.seq, e.state, e.crc_ok, e.live) == (v["seq"], v["state"], v["crc_ok"], v["live"])
    if v["bank"] is not None:
        assert e.bank == v["bank"]


def _entries(v):
    return [o.decode_entry(bytes.fromhex(v["sector0"])), o.decode_entry(bytes.fromhex(v["sector1"]))]


@pytest.mark.parametrize("v", VECTORS["choose"], ids=lambda v: v["name"])
def test_vector_choose(v):
    ents = _entries(v)
    assert o.live_sector(ents) == v["live_sector"]
    assert o.live_bank(ents) == v["bank"]
    if v["live_seq"] is not None:
        assert ents[v["live_sector"]].seq == v["live_seq"]


@pytest.mark.parametrize("v", VECTORS["next"], ids=lambda v: v["name"])
def test_vector_next(v):
    assert o.plan_write(_entries(v), v["target_bank"]) == (v["expect_seq"], v["expect_sector"])


def test_next_seq_and_sector_from_the_real_device_state():
    fake = FakeFlash()  # seq 5 VALID in sector 0, seq 4 (state undefined) in sector 1
    ents = o.decode_sectors(fake.get(0xE000, 0x2000))
    assert o.live_bank(ents) == 0 and ents[0].seq == 5
    assert o.plan_write(ents, 1) == (6, 1)  # select app1: seq 6 in sector 1


def test_state_names():
    assert o.STATE_NAMES[o.STATE_NEW] == "NEW" and o.STATE_NAMES[o.STATE_UNDEFINED] == "UNDEFINED"
