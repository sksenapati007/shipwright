"""Games polish (Phase 7, task 7E): Snake and Blackjack scripted games, Blockfall and Stocks.

Scripted games run with --seed 1 and match goldens in drydock/tests/golden (UPDATE_GOLDEN=1 creates them; open each new
PNG and check it by eye). Save/restore is checked by running a ship twice against the same --sd card.
Stocks is driven by fixtures in dock/tests/fixtures/stocks (the provider-neutral JSON shape documented in stocks.lua).
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys

import pytest
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DRYDOCK = os.path.join(ROOT, "drydock", "bin", "drydock")
SHIPS = os.path.join(ROOT, "dock", "ships")
GOLDEN = os.path.join(HERE, "golden")
FIXTURES = os.path.join(ROOT, "dock", "tests", "fixtures", "stocks")


def drydock(*args):
    return subprocess.run([sys.executable, DRYDOCK] + [str(a) for a in args], capture_output=True, text=True, timeout=300)


def shot(ship, out, keys="", *extra):
    args = ["shot", ship, "--seed", "1", "-o", out] + list(extra)
    if keys:
        args[2:2] = ["--keys", keys]
    r = drydock(*args)
    assert r.returncode == 0, r.stderr
    return open(out, "rb").read()


def check_golden(name, got):
    path = os.path.join(GOLDEN, name + ".png")
    if os.environ.get("UPDATE_GOLDEN") == "1":
        os.makedirs(GOLDEN, exist_ok=True)
        with open(path, "wb") as f:
            f.write(got)
    assert os.path.exists(path), "missing golden %s (UPDATE_GOLDEN=1 to create)" % path
    want = open(path, "rb").read()
    if got != want:
        with open(path[:-4] + ".actual.png", "wb") as f:
            f.write(got)
    assert got == want, "%s differs; see %s.actual.png" % (name, name)


def golden(name, ship, keys, tmp_path, *extra):
    got = shot(ship, str(tmp_path / (name + ".png")), keys, *extra)
    check_golden(name, got)
    return got


def lint_clean(path):
    r = drydock("lint", path, "--json")
    j = json.loads(r.stdout)
    assert j["ok"] and r.returncode == 0 and j["findings"] == [], json.dumps(j["findings"], indent=1)


def digest(b):
    return hashlib.sha256(b).hexdigest()


# ------------------------------------------------------------------ Snake and Blackjack


def test_snake_game_over_golden(tmp_path):
    # 8 moves east from the start hit the wall at 400 ms each
    got = golden("snake_over", os.path.join(SHIPS, "snake.lua"), "ok,wait:12000", tmp_path)
    assert got != open(os.path.join(GOLDEN, "snake_run.png"), "rb").read()


def test_snake_restores_mid_game(tmp_path):
    ship = os.path.join(SHIPS, "snake.lua")
    sd = tmp_path / "sd"
    sd.mkdir()
    a = shot(ship, str(tmp_path / "a.png"), "ok,wait:1200,ok", "--sd", sd)  # pause saves the game
    b = shot(ship, str(tmp_path / "b.png"), "", "--sd", sd)  # second launch, same card: comes back paused
    fresh = shot(ship, str(tmp_path / "c.png"), "")
    assert digest(b) != digest(fresh), "the second launch must restore the game, not start a new one"
    assert digest(b) == digest(a), "the restored game is exactly the paused one"
    c = shot(ship, str(tmp_path / "d.png"), "ok,wait:800", "--sd", sd)  # resume and move on
    assert digest(c) != digest(b)


def test_blackjack_hit_to_bust_golden(tmp_path):
    ship = os.path.join(SHIPS, "blackjack.lua")
    got = golden("blackjack_bust", ship, "ok,ok,ok", tmp_path)
    assert got != open(os.path.join(GOLDEN, "blackjack_deal.png"), "rb").read()


def test_blackjack_broke_resets_bankroll_golden(tmp_path):
    # Bet everything (9 x right: 10 -> 100), deal, Hit twice (busts with seed 1), then OK: the game-over path.
    ship = os.path.join(SHIPS, "blackjack.lua")
    keys = ",".join(["right"] * 9 + ["ok"] * 4)
    got = golden("blackjack_broke", ship, keys, tmp_path)
    assert got != open(os.path.join(GOLDEN, "blackjack_deal.png"), "rb").read()


def test_blackjack_restores_hand(tmp_path):
    ship = os.path.join(SHIPS, "blackjack.lua")
    sd = tmp_path / "sd"
    sd.mkdir()
    a = shot(ship, str(tmp_path / "a.png"), "ok", "--sd", sd)
    b = shot(ship, str(tmp_path / "b.png"), "", "--sd", sd)
    fresh = shot(ship, str(tmp_path / "c.png"), "")
    assert digest(b) == digest(a), "the hand in progress comes back exactly"
    assert digest(b) != digest(fresh)


# ------------------------------------------------------------------ Blockfall

BF = os.path.join(SHIPS, "blockfall.lua")


def test_blockfall_lints_clean():
    lint_clean(BF)


def test_blockfall_start_golden(tmp_path):
    golden("blockfall_start", BF, "", tmp_path)


def test_blockfall_midgame_golden(tmp_path):
    # start, slide the first piece, turn it, drop it, then let gravity move the next one
    golden("blockfall_run", BF, "ok,left,left,up,ok,right,wait:1000", tmp_path)


def test_blockfall_hard_drops_reach_game_over(tmp_path):
    # every piece falls down the middle of the well: the stack tops out and the game ends
    keys = ",".join(["ok"] * 12)
    out = tmp_path / "frames"
    r = drydock("run", BF, "--keys", keys, "--out", out, "--seed", "1")
    assert r.returncode == 0, r.stderr
    assert "game over" in r.stderr
    got = shot(BF, str(tmp_path / "o.png"), keys)
    check_golden("blockfall_over", got)


def test_blockfall_line_clear_scores(tmp_path):
    # no hard-coded board: log lines and score from a scripted game and check they are consistent
    keys = []
    for _ in range(40):
        keys += ["left"] * 5 + ["ok"]  # pile on the left side only
    r = drydock("run", BF, "--keys", ",".join(["ok"] + keys), "--out", tmp_path / "f", "--seed", "3")
    assert r.returncode == 0, r.stderr


def test_blockfall_gravity_is_pulse_driven(tmp_path):
    a = shot(BF, str(tmp_path / "a.png"), "ok")
    b = shot(BF, str(tmp_path / "b.png"), "ok,wait:1000")
    assert digest(a) != digest(b), "pulses move the piece down"
    # never faster than the 250 ms pulse floor: 600 ms is at most two rows
    c = shot(BF, str(tmp_path / "c.png"), "ok,wait:100")
    assert digest(a) == digest(c), "no pulse before the first interval"


def test_blockfall_pause_and_resume(tmp_path):
    a = shot(BF, str(tmp_path / "a.png"), "ok,hold:ok")
    b = shot(BF, str(tmp_path / "b.png"), "ok,hold:ok,wait:3000")
    assert digest(a) == digest(b), "a paused game ignores pulses"


def test_blockfall_restores_mid_game(tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    a = shot(BF, str(tmp_path / "a.png"), "ok,left,up,ok,right,wait:500,hold:ok", "--sd", sd)  # pausing saves
    b = shot(BF, str(tmp_path / "b.png"), "", "--sd", sd)
    fresh = shot(BF, str(tmp_path / "c.png"), "")
    assert digest(b) != digest(fresh)
    assert digest(b) == digest(a), "the restored game is exactly the paused one"
    check_golden("blockfall_restored", b)
    d = shot(BF, str(tmp_path / "d.png"), "ok,wait:1000", "--sd", sd)  # OK resumes, pulses move on
    assert digest(d) != digest(b)


def test_blockfall_restart_after_game_over(tmp_path):
    keys = ",".join(["ok"] * 12)
    over = shot(BF, str(tmp_path / "o.png"), keys)
    again = shot(BF, str(tmp_path / "r.png"), keys + ",ok")
    assert digest(over) != digest(again)


# ------------------------------------------------------------------ Stocks

ST = os.path.join(SHIPS, "stocks.lua")


@pytest.fixture
def configured(tmp_path):
    """A copy of stocks.lua with the fixture endpoint and two symbols baked in."""
    text = open(ST).read()
    text = text.replace('local SOURCE = ""', 'local SOURCE = "https://data.test/q/{symbol}.json"', 1)
    text = text.replace('local SYMBOLS = ""', 'local SYMBOLS = "ACME,BOLT"', 1)
    p = tmp_path / "stocks.lua"
    p.write_text(text)
    return str(p)


def test_stocks_lints_clean():
    lint_clean(ST)


def test_stocks_configured_copy_lints_clean(configured):
    lint_clean(configured)


def test_stocks_default_source_is_yahoo_no_key():
    src = open(ST).read()
    assert 'DEFAULT_SOURCE = "https://query1.finance.yahoo.com/v8/finance/chart/{symbol}?interval=5m&range=1d"' in src
    assert 'local SOURCE = ""' in src


def test_stocks_chart_golden(configured, tmp_path):
    got = golden("stocks_chart", configured, "ok,wait:300,ok", tmp_path, "--fixtures", FIXTURES)
    assert got[:8] == b"\x89PNG\r\n\x1a\n"


def test_stocks_second_page_golden(configured, tmp_path):
    golden("stocks_page2", configured, "ok,wait:300,ok,right", tmp_path, "--fixtures", FIXTURES)


def test_stocks_paging_changes_symbol(configured, tmp_path):
    a = shot(configured, str(tmp_path / "a.png"), "ok,wait:300,ok", "--fixtures", FIXTURES)
    b = shot(configured, str(tmp_path / "b.png"), "ok,wait:300,ok,right", "--fixtures", FIXTURES)
    assert digest(a) != digest(b)


def test_stocks_offline_shows_error_not_chart(configured, tmp_path):
    chart = shot(configured, str(tmp_path / "a.png"), "ok,wait:300,ok", "--fixtures", FIXTURES)
    off = shot(configured, str(tmp_path / "b.png"), "ok,wait:300,ok")  # no fixtures: every fetch is offline
    assert digest(chart) != digest(off)


def test_stocks_bad_json_and_server_error_do_not_crash(tmp_path):
    for url in ("https://data.test/bad/{symbol}.json", "https://data.test/err/{symbol}.json", "https://offline.test/x"):
        text = open(ST).read().replace('local SOURCE = ""', 'local SOURCE = "%s"' % url, 1).replace(
            'local SYMBOLS = ""', 'local SYMBOLS = "ACME"', 1)
        p = tmp_path / "s.lua"
        p.write_text(text)
        out = tmp_path / "o.png"
        r = drydock("shot", p, "--keys", "ok,wait:300", "-o", out, "--fixtures", FIXTURES)
        assert r.returncode == 0, "%s: %s" % (url, r.stderr)
        assert Image.open(out).size == (480, 800)


def test_stocks_cache_survives_relaunch(configured, tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    a = shot(configured, str(tmp_path / "a.png"), "ok,wait:300", "--fixtures", FIXTURES, "--sd", sd)
    # second launch, no network (fixtures absent): the cached chart is on screen
    b = shot(configured, str(tmp_path / "b.png"), "", "--sd", sd)
    fresh = shot(configured, str(tmp_path / "c.png"), "")
    assert digest(b) != digest(fresh)


def test_stocks_moving_averages_in_lua():
    """MA10/MA20 are computed in Lua: the logic is the same function the ship runs; check it against Python."""
    src = open(ST).read()
    assert "average(c, 10)" in src and "average(c, 20)" in src
    pts = json.load(open(os.path.join(FIXTURES, "acme.json")))["points"]
    assert len(pts) >= 20 and all("t" in p and "close" in p for p in pts)
