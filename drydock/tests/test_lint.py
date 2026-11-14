"""Drydock linter (plan 3.4, task 4D): one failing fixture ship per rule, a clean ship, the --json shape, and
that the printed seed + key trail reproduce the failure with `drydock run`.

Runs the real CLI (`drydock/bin/drydock lint`), which runs the firmware `sim` binary. Set DRYDOCK_SIM to use a
prebuilt binary instead of the rebuild-when-stale check.
"""
import json
import os
import subprocess
import sys
import time

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DRYDOCK = os.path.join(ROOT, "drydock", "bin", "drydock")
CASES = os.path.join(HERE, "lint_cases")


def drydock(*args, cwd=None):
    r = subprocess.run([sys.executable, DRYDOCK, *args], capture_output=True, text=True, cwd=cwd, timeout=300)
    return r


def lint_json(path, *extra):
    r = drydock("lint", path, "--json", *extra)
    assert r.stdout.strip(), "no output (rc=%d): %s" % (r.returncode, r.stderr)
    return r.returncode, json.loads(r.stdout), r


def case(name):
    return os.path.join(CASES, name)


# (fixture, rule, level)
RULE_CASES = [
    ("D001_no_header.lua", "D001", "error"),
    ("D002_syntax.lua", "D002", "error"),
    ("D002_no_render.lua", "D002", "error"),
    ("D003_removed_global.lua", "D003", "error"),
    ("D010_error.lua", "D010", "error"),
    ("D011_fetch_status.lua", "D011", "error"),
    ("D020_heap_peak.lua", "D020", "error"),
    ("D021_heap_warn.lua", "D021", "warn"),
    ("D022_instructions.lua", "D022", "warn"),
    ("D030_restore.lua", "D030", "error"),
    ("D031_save_big.lua", "D031", "error"),
    ("D040_render_changes.lua", "D040", "error"),
    ("D040_render_every.lua", "D040", "error"),
    ("D040_render_random.lua", "D040", "error"),
    ("D041_launch_fetch.lua", "D041", "error"),
    ("D050_pulse_on.lua", "D050", "warn"),
    ("D051_wide_label.lua", "D051", "warn"),
    ("D052_missing_art.lua", "D052", "warn"),
]


def test_every_rule_has_a_fixture():
    rules = {r for _f, r, _l in RULE_CASES}
    expected = {"D001", "D002", "D003", "D010", "D011", "D020", "D021", "D022", "D030", "D031", "D040", "D041",
                "D050", "D051", "D052"}
    assert rules == expected


@pytest.mark.parametrize("fixture,rule,level", RULE_CASES)
def test_rule_fixture(fixture, rule, level):
    rc, doc, _ = lint_json(case(fixture))
    rules = {f["rule"]: f for f in doc["findings"]}
    assert rule in rules, "expected %s in %s" % (rule, [f["rule"] for f in doc["findings"]])
    assert rules[rule]["level"] == level
    errors = [f for f in doc["findings"] if f["level"] == "error"]
    # The fixture fails its own rule and nothing else at error level.
    assert all(f["rule"] == rule for f in errors), doc["findings"]
    assert rc == (1 if level == "error" else 0)
    assert doc["ok"] == (level != "error")
    assert doc["errors"] == len(errors)


@pytest.mark.parametrize("name", ["clean.lua", "clean_fetch.lua"])
def test_clean_ship_is_clean_and_fast(name):
    t0 = time.time()
    rc, doc, r = lint_json(case(name))
    elapsed = time.time() - t0
    assert rc == 0, r.stdout
    assert doc["findings"] == []
    assert doc["ok"] is True and doc["errors"] == 0 and doc["warnings"] == 0
    assert elapsed < 30, "clean ship took %.1f s" % elapsed


def test_clean_human_output():
    r = drydock("lint", case("clean.lua"))
    assert r.returncode == 0
    assert "clean" in r.stdout


def test_json_shape():
    rc, doc, _ = lint_json(case("D010_error.lua"), "--seed", "5", "--frames", "300")
    assert set(doc) == {"file", "seed", "frames", "ok", "errors", "warnings", "findings"}
    assert doc["seed"] == 5 and doc["frames"] == 300
    assert doc["file"].endswith("D010_error.lua")
    assert isinstance(doc["ok"], bool) and isinstance(doc["errors"], int) and isinstance(doc["warnings"], int)
    f = doc["findings"][0]
    assert {"rule", "level", "message"} <= set(f)
    assert f["rule"] == "D010" and f["level"] == "error"
    assert isinstance(f["seed"], int) and isinstance(f["keys"], str) and f["keys"]
    # static findings carry a line, not a trail
    _, doc, _ = lint_json(case("D003_removed_global.lua"))
    f = doc["findings"][0]
    assert f["rule"] == "D003" and f["line"] == 4 and "keys" not in f


def test_human_output_names_rule_line_and_trail():
    r = drydock("lint", case("D003_removed_global.lua"))
    assert r.returncode == 1
    assert "D003_removed_global.lua:4: D003 error:" in r.stdout
    r = drydock("lint", case("D010_error.lua"), "--seed", "3")
    assert r.returncode == 1
    assert "D010 error:" in r.stdout and "seed: 3" in r.stdout and "keys: " in r.stdout
    assert "D010_error.lua:6:" in r.stdout  # file:line of the Lua error


def test_deterministic_for_a_seed():
    a = lint_json(case("D010_error.lua"), "--seed", "9")[1]
    b = lint_json(case("D010_error.lua"), "--seed", "9")[1]
    assert a == b
    c = lint_json(case("D010_error.lua"), "--seed", "10")[1]
    assert c["findings"][0]["keys"] != a["findings"][0]["keys"]


def test_frames_option_limits_the_run():
    rc, doc, _ = lint_json(case("clean.lua"), "--frames", "20")
    assert rc == 0 and doc["frames"] == 20


def test_usage_and_io_errors_exit_2():
    assert drydock("lint").returncode == 2
    assert drydock("lint", os.path.join(CASES, "nope.lua")).returncode == 2
    assert drydock("lint", case("clean.lua"), "--frames", "0").returncode == 2
    assert drydock("lint", case("clean.lua"), "--bogus").returncode == 2


def test_error_messages_use_the_users_path():
    rc, doc, _ = lint_json(case("D002_syntax.lua"))
    msg = doc["findings"][0]["message"]
    assert "D002_syntax.lua:5:" in msg
    assert "/ships/" not in msg  # not the temp card path


# ---- the printed seed and trail reproduce the failure with `drydock run` ----

def test_trail_reproduces_a_runtime_failure(tmp_path):
    rc, doc, _ = lint_json(case("D010_error.lua"), "--seed", "7")
    f = doc["findings"][0]
    assert f["seed"] == 7
    r = drydock("run", case("D010_error.lua"), "--seed", str(f["seed"]), "--keys", f["keys"], "--out", str(tmp_path / "frames"))
    assert r.returncode == 1, r.stderr
    assert "D010_error.lua:6:" in r.stderr and "boom after two ok presses" in r.stderr


def test_trail_of_a_launch_failure_reproduces(tmp_path):
    rc, doc, _ = lint_json(case("D041_launch_fetch.lua"))
    f = doc["findings"][0]
    assert f["rule"] == "D041"
    args = ["run", case("D041_launch_fetch.lua"), "--seed", str(f["seed"]), "--out", str(tmp_path / "frames")]
    args += ["--keys", f["keys"] or "wait:100"]
    r = drydock(*args)
    assert r.returncode == 1, r.stderr
    assert "ship.fetch cannot run" in r.stderr


def test_trail_reproduces_a_fixture_failure(tmp_path):
    rc, doc, _ = lint_json(case("D011_fetch_status.lua"), "--seed", "2")
    f = doc["findings"][0]
    assert f["rule"] == "D011" and "HTTP 500" in f["note"]
    fx = tmp_path / "fx"
    fx.mkdir()
    (fx / "err.json").write_text('{"error":"server error"}')
    (fx / "fixtures.json").write_text(json.dumps({"https://example.com/data.json": {"status": 500, "file": "err.json"}}))
    r = drydock("run", case("D011_fetch_status.lua"), "--seed", str(f["seed"]), "--keys", f["keys"] + ",wait:500",
                "--fixtures", str(fx), "--out", str(tmp_path / "frames"))
    assert r.returncode == 1, r.stderr
    assert "server answered 500" in r.stderr


# ---- header and removed-global checks on small generated ships ----

SHIP = """{header}
function ship.render(ui)
  ui.heading("T")
end
"""


def write_ship(tmp_path, header, body=None, name="t.lua"):
    p = tmp_path / name
    p.write_text(body if body is not None else SHIP.format(header=header), encoding="utf-8")
    return str(p)


def rules_of(path):
    rc, doc, _ = lint_json(path, "--frames", "50")
    return rc, [f["rule"] for f in doc["findings"]], doc


GOOD_HEADER = "-- @ship   T\n-- @api    1"


def test_header_accepts_crlf(tmp_path):
    p = tmp_path / "t.lua"
    p.write_bytes(b"-- @ship   T\r\n-- @api    1\r\nfunction ship.render(ui) ui.heading('T') end\r\n")
    rc, rules, _ = rules_of(str(p))
    assert rc == 0 and rules == []


def test_d001_rejects_a_bom_the_device_loader_cannot_read(tmp_path):
    p = tmp_path / "t.lua"
    p.write_bytes(b"\xef\xbb\xbf-- @ship   T\n-- @api    1\nfunction ship.render(ui) ui.heading('T') end\n")
    rc, rules, doc = rules_of(str(p))
    assert rc == 1 and "D001" in rules
    assert "byte order mark" in doc["findings"][0]["message"]


@pytest.mark.parametrize("header", [
    "-- @api    1",  # no @ship
    "-- @ship   T",  # no @api
    "-- @ship   " + "N" * 21 + "\n-- @api    1",  # name too long
    "-- @ship   T\n-- @api    2",  # wrong api
    "-- @ship\n-- @api    1",  # empty name
])
def test_d001_header_variants(tmp_path, header):
    rc, rules, _ = rules_of(write_ship(tmp_path, header))
    assert rc == 1 and rules == ["D001"]


def test_d001_name_of_20_characters_is_fine(tmp_path):
    rc, rules, _ = rules_of(write_ship(tmp_path, "-- @ship   " + "N" * 20 + "\n-- @api    1"))
    assert rc == 0 and rules == []


def test_d001_header_must_be_in_first_10_lines(tmp_path):
    body = "\n" * 10 + SHIP.format(header=GOOD_HEADER)
    rc, rules, _ = rules_of(write_ship(tmp_path, None, body))
    assert "D001" in rules


def test_d001_oversize_file(tmp_path):
    body = SHIP.format(header=GOOD_HEADER) + "-- " + "x" * 131100 + "\n"
    rc, rules, doc = rules_of(write_ship(tmp_path, None, body))
    assert rc == 1 and "D001" in rules
    assert "131072" in doc["findings"][0]["message"]


def test_d001_invalid_utf8(tmp_path):
    p = tmp_path / "t.lua"
    p.write_bytes(SHIP.format(header=GOOD_HEADER).encode() + b"-- bad \xff\xfe byte\n")
    rc, rules, doc = rules_of(str(p))
    assert rc == 1 and "D001" in rules
    assert "UTF-8" in doc["findings"][0]["message"]


@pytest.mark.parametrize("code", [
    "local t = io.open('x')",
    "local t = os.time()",
    "local f = require('x')",
    "local f = load('return 1')",
    "dofile('x')",
    "collectgarbage()",
    "local d = debug.traceback()",
    "local c = coroutine.create(function() end)",
])
def test_d003_each_removed_global(tmp_path, code):
    body = SHIP.format(header=GOOD_HEADER) + code + "\n"
    rc, rules, _ = rules_of(write_ship(tmp_path, None, body))
    assert rc == 1 and rules == ["D003"]


def test_d003_ignores_comments_strings_fields_and_own_names(tmp_path):
    body = SHIP.format(header=GOOD_HEADER) + """
-- os.time() and io.open in a comment
--[[ require "x"
load() ]]
local s = "os.time() and load(x) in a string"
local long = [==[ dofile('y') ]==]
local t = { load = 1, require = 2 }
local v = t.load + t.require
function ship.load() end
local obj = { load = function() end, debug = 1 }
obj:load()
"""
    rc, rules, doc = rules_of(write_ship(tmp_path, None, body))
    assert rc == 0 and rules == [], doc["findings"]


def test_d002_reports_runtime_error_at_load(tmp_path):
    body = SHIP.format(header=GOOD_HEADER) + "local x = nil + 1\n"
    rc, rules, doc = rules_of(write_ship(tmp_path, None, body))
    assert rc == 1 and rules and rules[0] in ("D002", "D010")
    assert "t.lua" in doc["findings"][0]["message"]


def test_d052_art_next_to_the_ship_is_found(tmp_path):
    art = tmp_path / "art"
    art.mkdir()
    (art / "pic.sbm").write_bytes(b"SBM1" + (8).to_bytes(2, "little") + (8).to_bytes(2, "little") + b"\xff" * 8)
    body = SHIP.format(header="-- @ship   T\n-- @icon   pic\n-- @api    1").replace(
        'ui.heading("T")', 'ui.heading("T") ui.picture("pic")')
    rc, rules, doc = rules_of(write_ship(tmp_path, None, body))
    assert rc == 0 and rules == [], doc["findings"]


def test_d052_missing_icon_art(tmp_path):
    rc, rules, doc = rules_of(write_ship(tmp_path, "-- @ship   T\n-- @icon   mystery\n-- @api    1"))
    assert rc == 0 and rules == ["D052"]
