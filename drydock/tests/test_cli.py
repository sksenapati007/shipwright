"""drydock CLI tests (Phase 4, task 4C). Uses the sim binary (rebuilt when stale; DRYDOCK_SIM / PLATFORMIO_BUILD_DIR
select it). Frames are decoded with Pillow."""
import hashlib
import os
import struct
import subprocess
import sys

import pytest
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
DRYDOCK = os.path.join(os.path.dirname(HERE), "bin", "drydock")

SHIP = """-- @ship Demo
-- @api 1
local n = 0
function ship.launch() n = 0 end
function ship.press(k) if k == "down" then n = n + 1 end end
function ship.render(ui)
  ui.heading("Demo")
  ui.item("count " .. n)
  ui.item("rnd " .. math.random(1, 1000000))
  ui.item("t " .. ship.date().min)
end
"""

BAD_SHIP = """-- @ship Bad
-- @api 1
function ship.render(ui)
  ui.heading("x")
  error("boom")
end
"""


def drydock(*args, **kw):
    return subprocess.run([sys.executable, DRYDOCK] + [str(a) for a in args], capture_output=True, text=True, **kw)


@pytest.fixture(scope="module", autouse=True)
def built():
    r = drydock("shot", "--help")  # forces the build check; usage error is fine
    assert r.returncode in (1, 2), r.stderr


@pytest.fixture
def ship(tmp_path):
    p = tmp_path / "demo.lua"
    p.write_text(SHIP)
    return p


def digest(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


def test_shot_writes_480x800_one_bit_png(ship, tmp_path):
    out = tmp_path / "o.png"
    r = drydock("shot", ship, "-o", out)
    assert r.returncode == 0, r.stderr
    im = Image.open(out)
    assert im.size == (480, 800)
    assert im.mode == "1"
    assert im.getcolors() is not None and len(im.getcolors()) == 2  # black and white both present: something drawn


def test_shot_keys_change_the_frame(ship, tmp_path):
    a, b = tmp_path / "a.png", tmp_path / "b.png"
    assert drydock("shot", ship, "-o", a, "--seed", 5).returncode == 0
    assert drydock("shot", ship, "--keys", "down,down", "-o", b, "--seed", 5).returncode == 0
    assert digest(a) != digest(b)


def test_run_writes_one_frame_per_key_plus_initial(ship, tmp_path):
    out = tmp_path / "frames"
    r = drydock("run", ship, "--keys", "down,up,wait:500,ok", "--out", out)
    assert r.returncode == 0, r.stderr
    names = sorted(os.listdir(out))
    assert names == ["frame_%04d.png" % i for i in range(5)]
    for n in names:
        assert Image.open(out / n).size == (480, 800)


def test_seed_and_time_make_output_byte_identical(ship, tmp_path):
    def go(tag, seed, t):
        out = tmp_path / tag
        r = drydock("run", ship, "--keys", "down,down", "--out", out, "--seed", seed, "--time", t)
        assert r.returncode == 0, r.stderr
        return [digest(out / n) for n in sorted(os.listdir(out))]

    assert go("a", 7, 1700000000) == go("b", 7, 1700000000)
    assert go("a", 7, 1700000000) != go("c", 8, 1700000000)  # the seed reaches math.random
    assert go("a", 7, 1700000000) != go("d", 7, 1700000000 + 600)  # the clock reaches ship.date


LAUNCH_RANDOM_SHIP = """-- @ship Dealer
-- @api 1
local deck = {}
function ship.launch()
  for i = 1, 12 do deck[i] = i end
  for i = #deck, 2, -1 do local j = math.random(1, i); deck[i], deck[j] = deck[j], deck[i] end
end
function ship.render(ui)
  ui.heading("Dealer")
  ui.item(table.concat(deck, " "))
  local keys = {}
  for k in pairs({alpha = 1, beta = 2, gamma = 3, delta = 4, eps = 5}) do keys[#keys + 1] = k end
  ui.item(table.concat(keys, ","))
end
"""


def test_launch_time_randomness_is_deterministic_with_seed(tmp_path):
    p = tmp_path / "dealer.lua"
    p.write_text(LAUNCH_RANDOM_SHIP)
    digests = []
    for i in range(2):
        out = tmp_path / ("o%d.png" % i)
        assert drydock("shot", p, "-o", out, "--seed", 1).returncode == 0
        digests.append(digest(out))
    assert digests[0] == digests[1]
    other = tmp_path / "other.png"
    assert drydock("shot", p, "-o", other, "--seed", 2).returncode == 0
    assert digest(other) != digests[0]


def test_bad_ship_exits_1_with_file_and_line(tmp_path):
    p = tmp_path / "bad.lua"
    p.write_text(BAD_SHIP)
    r = drydock("shot", p, "-o", tmp_path / "e.png")
    assert r.returncode == 1
    assert "bad.lua:5:" in r.stderr and "boom" in r.stderr


def test_syntax_error_exits_1_with_line(tmp_path):
    p = tmp_path / "syn.lua"
    p.write_text("-- @ship S\n-- @api 1\nfunction ship.render(ui\nend\n")
    r = drydock("shot", p, "-o", tmp_path / "e.png")
    assert r.returncode == 1
    assert "syn.lua:" in r.stderr


def test_missing_ship_and_bad_keys_are_usage_errors(ship, tmp_path):
    assert drydock("shot", tmp_path / "none.lua").returncode == 2
    assert drydock("shot", ship, "--keys", "sideways").returncode == 2


def test_os_writes_frames(tmp_path):
    out = tmp_path / "os"
    (tmp_path / "sd").mkdir()
    r = drydock("os", "--sd", tmp_path / "sd", "--keys", "down,down", "--out", out)
    assert r.returncode == 0, r.stderr
    assert len(os.listdir(out)) == 3


def make_jpeg(path, w=640, h=320):
    im = Image.new("RGB", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            px[x, y] = ((x * 255) // w, (y * 255) // h, 128)
    im.save(path, "JPEG")


def sim_sbm(path):
    sim = subprocess.run([sys.executable, "-c",
                          "import os,sys;sys.path.insert(0,%r);import runpy;m=runpy.run_path(%r);print(m['ensure_sim']())"
                          % (os.path.dirname(DRYDOCK), DRYDOCK)], capture_output=True, text=True).stdout.strip().splitlines()[-1]
    return subprocess.run([sim, "sbm", str(path)], capture_output=True, text=True)


def test_art_converts_jpeg_to_valid_sbm_roundtrip(tmp_path):
    src, out = tmp_path / "a.jpg", tmp_path / "a.sbm"
    make_jpeg(src)
    r = drydock("art", src, out)
    assert r.returncode == 0, r.stderr
    d = out.read_bytes()
    assert d[:4] == b"SBM1"
    w, h = struct.unpack("<HH", d[4:8])
    assert (w, h) == (480, 240)
    assert len(d) == 8 + ((w + 7) // 8) * h
    # parses through gfx::sbm in the simulator
    r = sim_sbm(out)
    assert r.returncode == 0 and r.stdout.split() == ["480", "240"], r.stderr
    # bit set = white: the bright right edge of the gradient is mostly white, the left edge mostly black
    bits = d[8:]
    stride = (w + 7) // 8
    left = sum(bin(bits[y * stride] ^ 0xFF).count("1") for y in range(h))  # black bits in first byte
    right = sum(bin(bits[y * stride + stride - 1]).count("1") for y in range(h))  # white bits in last byte
    assert left > h * 5 and right > h * 5


def test_art_width_and_height_limits(tmp_path):
    src = tmp_path / "t.png"
    Image.new("RGB", (100, 400), (0, 0, 0)).save(src)
    out = tmp_path / "t.sbm"
    assert drydock("art", src, out, "--width", 200).returncode == 0
    w, h = struct.unpack("<HH", out.read_bytes()[4:8])
    assert (w, h) == (200, 800)  # width 200 would need 800 rows: exactly the cap
    assert drydock("art", src, out, "--width", 480).returncode == 0
    w, h = struct.unpack("<HH", out.read_bytes()[4:8])
    assert h <= 800 and w <= 480
    assert drydock("art", src, out, "--width", 481).returncode == 2
    assert drydock("art", tmp_path / "nope.png", out).returncode == 1


def test_sbm_rejects_garbage(tmp_path):
    p = tmp_path / "x.sbm"
    p.write_bytes(b"nope")
    assert sim_sbm(p).returncode == 1
