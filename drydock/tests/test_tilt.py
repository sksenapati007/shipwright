"""Tilt API (Phase 9.3, task T3): the simulator returns scripted tilt, and Blockfall follows it.

`tilt:ROLL[/PITCH]` in --keys sets the scripted device pose in degrees (positive roll = right). A ship only sees it
after ship.tilt_enable(true); otherwise ship.tilt() returns nil, nil.
"""
import hashlib
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DRYDOCK = os.path.join(ROOT, "drydock", "bin", "drydock")
BF = os.path.join(ROOT, "dock", "ships", "blockfall.lua")

PROBE = """-- @ship   Probe
-- @icon   game
-- @api    1
-- @version 1.0.0
local n = 0
function ship.press(k)
  if k == "up" then ship.tilt_enable(true); ship.every(250) end
  if k == "down" then ship.tilt_enable(false); ship.every(0) end
end
function ship.pulse() n = n + 1 end
function ship.render(ui)
  local x, y = ship.tilt()
  ui.heading("TILT")
  ui.note(x and string.format("x=%.1f y=%.1f n=%d", x, y, n) or "none")
end
"""


def run(args, tmp_path, name="o"):
    out = str(tmp_path / (name + ".png"))
    r = subprocess.run([sys.executable, DRYDOCK, "shot"] + [str(a) for a in args] + ["--seed", "1", "-o", out],
                       capture_output=True, text=True, timeout=300)
    assert r.returncode == 0, r.stderr
    return open(out, "rb").read()


def dig(b):
    return hashlib.sha256(b).hexdigest()


def probe(tmp_path, keys, name):
    p = tmp_path / "probe.lua"
    p.write_text(PROBE)
    return dig(run([p, "--keys", keys], tmp_path, name))


def test_tilt_is_nil_until_enabled(tmp_path):
    off = probe(tmp_path, "tilt:30", "a")
    base = probe(tmp_path, "", "b")
    assert off == base, "a ship that did not ask for tilt sees none, whatever the device does"


def test_simulator_returns_scripted_tilt(tmp_path):
    flat = probe(tmp_path, "up,tilt:0", "a")
    right = probe(tmp_path, "up,tilt:30", "b")
    left = probe(tmp_path, "up,tilt:-30", "c")
    fwd = probe(tmp_path, "up,tilt:0/30", "d")
    assert len({flat, right, left, fwd}) == 4
    # the same pose gives the same frame; disabling goes back to nil
    assert probe(tmp_path, "up,tilt:30", "e") == right
    assert probe(tmp_path, "up,tilt:30,down", "f") == probe(tmp_path, "", "g")


def test_bad_tilt_token_is_a_usage_error(tmp_path):
    p = tmp_path / "probe.lua"
    p.write_text(PROBE)
    r = subprocess.run([sys.executable, DRYDOCK, "shot", str(p), "--keys", "tilt:abc", "-o", str(tmp_path / "x.png")],
                       capture_output=True, text=True, timeout=300)
    assert r.returncode == 2


def test_probe_lints_clean(tmp_path):
    p = tmp_path / "probe.lua"
    p.write_text(PROBE)
    r = subprocess.run([sys.executable, DRYDOCK, "lint", str(p)], capture_output=True, text=True, timeout=300)
    assert r.returncode == 0, r.stdout + r.stderr


def test_blockfall_tilt_off_ignores_the_device(tmp_path):
    a = dig(run([BF, "--keys", "ok,tilt:30,wait:600"], tmp_path, "a"))
    b = dig(run([BF, "--keys", "ok,tilt:0,wait:600"], tmp_path, "b"))
    assert a == b


def test_blockfall_tilt_moves_the_piece_both_ways(tmp_path):
    # Up turns tilt on at the start screen, OK starts, then the device rolls
    flat = dig(run([BF, "--keys", "up,ok,tilt:0,wait:300"], tmp_path, "a"))
    right = dig(run([BF, "--keys", "up,ok,tilt:30,wait:300"], tmp_path, "b"))
    left = dig(run([BF, "--keys", "up,ok,tilt:-30,wait:300"], tmp_path, "c"))
    assert len({flat, right, left}) == 3


def test_blockfall_tilt_setting_is_saved(tmp_path):
    sd = tmp_path / "sd"
    sd.mkdir()
    off = dig(run([BF, "--sd", sd], tmp_path, "a"))
    run([BF, "--keys", "up,ok,hold:ok", "--sd", sd], tmp_path, "b")
    again = dig(run([BF, "--sd", sd], tmp_path, "c"))
    assert again != off


def test_blockfall_tilt_golden(tmp_path):
    sys.path.insert(0, HERE)
    from test_games import check_golden
    check_golden("blockfall_tilt", run([BF, "--keys", "up,ok,tilt:30,wait:1500"], tmp_path, "g"))
