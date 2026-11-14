"""Coin ship (Phase 8.5, task N2): goldens, toss/decide/history behaviour, ship.random determinism, art files.

Seed 1 gives the toss sequence T T H T T H (ship.random(2): 1 = heads), so one toss shows tails, three show heads.
UPDATE_GOLDEN=1 creates goldens; open each new PNG and check it by eye.
"""
import json
import os
import re
import struct
import subprocess
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_games import check_golden, digest, drydock, golden, lint_clean, shot  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
COIN = os.path.join(ROOT, "dock", "ships", "coin.lua")
ART = os.path.join(ROOT, "dock", "art")
TOSS = "ok,wait:3000"  # one toss and the whole spin
FRAMES = ["coin_heads", "coin_tails", "coin_spin1", "coin_spin2", "coin_spin3"]


def state(sd):
    with open(os.path.join(sd, "data", "ships", "coin", "state.json")) as f:
        return json.load(f)


def test_coin_lints_clean():
    lint_clean(COIN)


def test_heads_golden(tmp_path):
    got = golden("coin_heads", COIN, ",".join([TOSS] * 3), tmp_path)
    assert got != open(os.path.join(HERE, "golden", "coin_tails.png"), "rb").read()


def test_tails_golden(tmp_path):
    golden("coin_tails", COIN, TOSS, tmp_path)


def test_spin_golden_and_frames_differ(tmp_path):
    got = golden("coin_spin", COIN, "ok,wait:510", tmp_path)  # a squashed tails face in the air
    edge = shot(COIN, str(tmp_path / "edge.png"), "ok,wait:260")
    assert digest(edge) != digest(got), "the spin frames change on every pulse"


def test_toss_counts_and_history_persist(tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    shot(COIN, str(tmp_path / "a.png"), ",".join([TOSS] * 6), "--sd", sd)
    s = state(sd)
    assert s["hist"] == "TTHTTH" and s["heads"] == 2 and s["tails"] == 4 and s["last"] == "H"
    # A second launch on the same card restores the result face and counts.
    again = shot(COIN, str(tmp_path / "b.png"), "", "--sd", sd)
    assert again == open(str(tmp_path / "a.png"), "rb").read()


def test_history_keeps_only_the_last_ten(tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    shot(COIN, str(tmp_path / "a.png"), ",".join([TOSS] * 13), "--sd", sd)
    s = state(sd)
    assert len(s["hist"]) == 10 and s["heads"] + s["tails"] == 13
    assert set(s["hist"]) <= {"H", "T"}


def test_keys_during_the_spin_are_ignored(tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    shot(COIN, str(tmp_path / "a.png"), "ok,ok,ok,wait:3000", "--sd", sd)
    s = state(sd)
    assert s["heads"] + s["tails"] == 1


def test_history_screen_and_back_to_main(tmp_path):
    keys = ",".join([TOSS] * 3 + ["right"])
    hist = shot(COIN, str(tmp_path / "h.png"), keys)
    main = shot(COIN, str(tmp_path / "m.png"), ",".join([TOSS] * 3))
    assert hist != main
    back = shot(COIN, str(tmp_path / "b.png"), keys + ",ok")
    assert back == main


def test_decide_mode_label_shows_on_the_result(tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    # setup: left, row 1 = Decide mode (ok turns it on); down; row 2 = Heads is (ok), type "PIZZA":
    # characters run " A..Z"; the picker starts on A (index 2) so P is 15 steps right of A.
    keys = ["left", "ok", "down", "ok"]
    for ch in "PIZZA":
        keys += ["right"] * (ord(ch) - ord("A")) + ["ok"]
        keys += ["left"] * (ord(ch) - ord("A"))  # back to A for the next letter
    keys += ["down"]  # save the label
    keys += ["down", "ok"]  # row 3 = Tails is
    for ch in "CURRY":
        keys += ["right"] * (ord(ch) - ord("A")) + ["ok"] + ["left"] * (ord(ch) - ord("A"))
    keys += ["down", "left"]  # save, back to the toss screen
    keys += [TOSS]
    shot(COIN, str(tmp_path / "d.png"), ",".join(keys), "--sd", sd)
    s = state(sd)
    assert s["decide"] is True and s["lh"] == "PIZZA" and s["lt"] == "CURRY"
    assert s["last"] == "T" and s["tails"] == 1  # seed 1: first toss is tails -> the label is CURRY
    plain = shot(COIN, str(tmp_path / "p.png"), TOSS)
    assert open(str(tmp_path / "d.png"), "rb").read() != plain


def test_editing_supports_backspace_and_is_capped(tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    # 20 letters typed (the picker moves one letter on each time: B, C, D ...), capped at 14, then 2 backspaces, then save
    keys = ["left", "down", "ok"] + ["right", "ok"] * 20 + ["up", "up", "down"]
    shot(COIN, str(tmp_path / "e.png"), ",".join(keys), "--sd", sd)
    assert state(sd)["lh"] == "BCDEFGHIJKLM"


def test_reset_needs_a_second_ok(tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    shot(COIN, str(tmp_path / "a.png"), ",".join([TOSS] * 2), "--sd", sd)
    assert state(sd)["tails"] == 2
    shot(COIN, str(tmp_path / "b.png"), "left,down,down,down,ok", "--sd", sd)
    assert state(sd)["tails"] == 2, "one OK only asks"
    shot(COIN, str(tmp_path / "c.png"), "left,down,down,down,ok,ok", "--sd", sd)
    s = state(sd)
    assert s["heads"] == 0 and s["tails"] == 0 and s["hist"] == ""


def test_seeds_change_the_sequence_and_repeat(tmp_path):
    keys = ",".join([TOSS] * 6)
    outs = {}
    for seed in (1, 2, 3, 4):
        sd = tmp_path / ("sd%d" % seed)
        sd.mkdir()
        shot(COIN, str(tmp_path / ("s%d.png" % seed)), keys, "--sd", sd, "--seed", seed)
        outs[seed] = state(sd)["hist"]
    assert outs[1] == "TTHTTH"
    assert len(set(outs.values())) > 1, "different seeds must give different tosses"
    sd = tmp_path / "again"
    sd.mkdir()
    shot(COIN, str(tmp_path / "again.png"), keys, "--sd", sd, "--seed", 2)
    assert state(sd)["hist"] == outs[2]


# ------------------------------------------------------------------ art and generator


def sbm_size(path):
    b = open(path, "rb").read()
    assert b[:4] == b"SBM1"
    w, h = struct.unpack("<HH", b[4:8])
    assert len(b) == 8 + ((w + 7) // 8) * h
    return w, h


def test_art_files_exist_with_the_right_size():
    for n in FRAMES:
        w, h = sbm_size(os.path.join(ART, n + ".sbm"))
        assert h == 300
        if n in ("coin_heads", "coin_tails"):
            assert w == 300
        else:
            assert w < 300
    assert sbm_size(os.path.join(ART, "coin_spin2.sbm"))[0] <= 40  # edge-on


def test_art_is_current():
    r = subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "gen_coin_art.py"), "--check"],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + "\nrun: python scripts/gen_coin_art.py"


def test_ship_header_lists_all_art():
    src = open(COIN, encoding="utf-8").read()
    listed = re.search(r"^-- @art\s+(.*)$", src, re.M).group(1).split()
    assert sorted(listed) == sorted(n + ".sbm" for n in FRAMES)
    for n in re.findall(r'"(coin_[a-z0-9]+)"', src):
        assert n + ".sbm" in listed


def test_coin_is_in_the_catalogue():
    cat = json.load(open(os.path.join(ROOT, "dock", "catalog.json")))
    item = [i for i in cat["items"] if i["id"] == "coin"]
    assert len(item) == 1
    assert sorted(a["path"] for a in item[0]["assets"]) == sorted("art/%s.sbm" % n for n in FRAMES)
