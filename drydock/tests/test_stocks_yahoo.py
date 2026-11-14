"""Stocks with Yahoo's chart shape: group list, chart, error answer, group paging, polite one-group fetching.

Fixtures in dock/tests/fixtures/stocks_yahoo are served under the exact default Yahoo URLs (^ encoded as %5E).
Goldens live in drydock/tests/golden (UPDATE_GOLDEN=1 creates them; open each new PNG and check it by eye).
"""
import json
import os
import subprocess
import sys

from PIL import Image

import test_games as tg

HERE = os.path.dirname(os.path.abspath(__file__))
FIX = os.path.join(tg.ROOT, "dock", "tests", "fixtures", "stocks_yahoo")
ST = tg.ST


def run(tmp_path, keys, *extra):
    return tg.shot(ST, str(tmp_path / "o.png"), keys, "--fixtures", FIX, *extra)


def test_group_list_golden(tmp_path):
    tg.golden("stocks_yahoo_list", ST, "ok,wait:500", tmp_path, "--fixtures", FIX)


def test_chart_uses_meta_name_golden(tmp_path):
    tg.golden("stocks_yahoo_chart", ST, "ok,wait:500,ok", tmp_path, "--fixtures", FIX)


def test_group_paging_golden(tmp_path):
    tg.golden("stocks_yahoo_nse", ST, "ok,wait:300,right,wait:3000", tmp_path, "--fixtures", FIX)


def test_error_answer_golden(tmp_path):
    # NSE sectors, row 9 is ^CNXMEDIA: the fixture answers Yahoo's Not Found error
    keys = "ok,wait:300,right,wait:3000," + ",".join(["down"] * 8) + ",ok"
    tg.golden("stocks_yahoo_error", ST, keys, tmp_path, "--fixtures", FIX)


def test_paging_differs_between_groups(tmp_path):
    a = run(tmp_path, "ok,wait:500")
    b = run(tmp_path, "ok,wait:500,right,wait:3000")
    assert tg.digest(a) != tg.digest(b)


def test_only_visible_group_is_fetched_one_at_a_time(tmp_path):
    ship = tmp_path / "s.lua"
    ship.write_text(open(ST).read().replace("local status, body, err = ship.fetch(url)",
                                            'ship.log("FETCH " .. url)\n  local status, body, err = ship.fetch(url)', 1))
    r = tg.drydock("shot", ship, "--keys", "ok,wait:500", "-o", tmp_path / "o.png", "--fixtures", FIX, "--seed", "1")
    assert r.returncode == 0, r.stderr
    urls = [l for l in r.stderr.splitlines() if "FETCH " in l]
    assert len(urls) == 2 and "%5ENSEI" in urls[0] and "%5EBSESN" in urls[1], urls
    r = tg.drydock("shot", ship, "--keys", "ok,wait:300,right,wait:3000", "-o", tmp_path / "o.png", "--fixtures", FIX, "--seed", "1")
    urls = [l for l in r.stderr.splitlines() if "FETCH " in l]
    assert len(urls) == 2 + 11 and not any("BSE-" in u or "RELIANCE" in u for u in urls)


def test_legacy_shape_still_works(tmp_path):
    ship = tmp_path / "s.lua"
    ship.write_text(open(ST).read().replace('local SOURCE = ""', 'local SOURCE = "https://data.test/q/{symbol}.json"', 1)
                    .replace('local SYMBOLS = ""', 'local SYMBOLS = "ACME"', 1))
    a = tg.shot(str(ship), str(tmp_path / "a.png"), "ok,wait:300,ok", "--fixtures", tg.FIXTURES)
    b = tg.shot(str(ship), str(tmp_path / "b.png"), "ok,wait:300,ok")
    assert tg.digest(a) != tg.digest(b)


def test_yahoo_fixture_has_nulls_and_error_shape():
    j = json.load(open(os.path.join(FIX, "_nsei.json")))
    closes = j["chart"]["result"][0]["indicators"]["quote"][0]["close"]
    assert None in closes
    e = json.load(open(os.path.join(FIX, "_cnxmedia.json")))
    assert e["chart"]["result"] is None and e["chart"]["error"]["code"] == "Not Found"
