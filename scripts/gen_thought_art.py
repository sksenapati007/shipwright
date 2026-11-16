#!/usr/bin/env python3
"""Generates the pixel-art scenes of the Thought of the day lock page: eight ORIGINAL 1-bit pictures, 440x240, drawn procedurally
(shapes, ordered dither and seeded random strokes; no source image, nothing traced or copied).

Scenes (index = the order the firmware cycles through, by day of year): lighthouse, mountains, sailing boat, moon over water,
pine forest, city skyline, windmill, snowy cabin.

Outputs (deterministic):
  firmware/assets/art/thought_<name>.sbm   "SBM1", u16le w, u16le h, packed rows MSB first, bit set = white
  firmware/assets/art/thought_<name>.png   previews, plus thought_sheet.png (all eight)
  firmware/src/gfx/thought_art.cpp         committed byte arrays (the firmware build needs no Python)
Run: source .venv/bin/activate && python scripts/gen_thought_art.py   (--check verifies the committed files are current)
"""
import math
import random
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
ART = ROOT / "firmware/assets/art"
CPP = ROOT / "firmware/src/gfx/thought_art.cpp"
W, H = 440, 240
K, WH = 0, 255
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def dith(g, box, density, poly=None):
    """Ordered-dither black over box (x0, y0, x1, y1) with `density` 0..1 (a callable of y gives a gradient); optional polygon mask."""
    x0, y0, x1, y1 = [int(v) for v in box]
    if poly is not None:
        m = Image.new("L", (W, H), 0)
        ImageDraw.Draw(m).polygon(poly, fill=255)
    for y in range(max(0, y0), min(H, y1)):
        dd = density(y) if callable(density) else density
        for x in range(max(0, x0), min(W, x1)):
            if poly is not None and m.getpixel((x, y)) == 0:
                continue
            if BAYER[y % 4][x % 4] < dd * 16:
                g.putpixel((x, y), K)


def circle(d, c, r, fill=None, outline=None, width=1):
    d.ellipse([c[0] - r, c[1] - r, c[0] + r, c[1] + r], fill=fill, outline=outline, width=width)


def stars(g, d, rng, n, box, avoid=None, ink=WH):
    x0, y0, x1, y1 = box
    for _ in range(n):
        x, y = rng.randint(x0, x1), rng.randint(y0, y1)
        if avoid and avoid(x, y):
            continue
        d.point((x, y), fill=ink)
        if rng.random() < 0.2:  # a few small crosses
            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                d.point((x + dx, y + dy), fill=ink)


def wave_rows(d, rng, y0, y1, x0=0, x1=W, ink=K, density=1.0, avoid=None):
    """Short curved strokes, longer and thicker toward the bottom."""
    y = y0
    while y < y1:
        t = (y - y0) / max(1, y1 - y0)
        x = x0 + rng.randint(0, 20)
        while x < x1:
            ln = 8 + 26 * t * (0.6 + 0.8 * rng.random())
            if rng.random() < density and not (avoid and avoid(x, y)):
                amp = 1 + 2.5 * t
                d.line([(x + i * ln / 10, y - amp * math.sin(math.pi * i / 10)) for i in range(11)], fill=ink, width=1 if t < 0.5 else 2)
            x += ln + 10 + 34 * (1 - t) * rng.random() + 8
        y += 5 + 6 * t


def frame(g, d):
    d.rectangle([0, 0, W - 1, H - 1], outline=K, width=3)
    d.rectangle([6, 6, W - 7, H - 7], outline=K, width=1)


def cloud(d, cx, cy, s=1.0, ink=K):
    for dx, dy, r in ((-22, 4, 10), (-8, -4, 14), (10, -2, 12), (24, 5, 9)):
        d.arc([cx + (dx - r) * s, cy + (dy - r) * s, cx + (dx + r) * s, cy + (dy + r) * s], 180, 360, fill=ink)
    d.line([cx - 34 * s, cy + 12 * s, cx + 34 * s, cy + 12 * s], fill=ink)


def bird(d, x, y, s=1.0):
    d.arc([x - 6 * s, y - 3 * s, x, y + 3 * s], 200, 340, fill=K)
    d.arc([x, y - 3 * s, x + 6 * s, y + 3 * s], 200, 340, fill=K)


# ---------------------------------------------------------------- scenes
def lighthouse():
    g = Image.new("L", (W, H), WH)
    d = ImageDraw.Draw(g)
    rng = random.Random(1)
    hor = 176
    dith(g, (0, 0, W, hor), lambda y: 0.78 - 0.62 * y / hor)  # night sky, darker at the top
    stars(g, d, rng, 120, (8, 8, W - 9, 120), ink=WH)
    # the moon
    circle(d, (84, 98), 22, fill=WH)
    circle(d, (94, 94), 19, fill=K)
    # sea
    d.rectangle([0, hor, W, H], fill=WH)
    d.line([0, hor, W, hor], fill=K, width=2)
    # rock
    rock = [(262, hor + 4), (276, 154), (300, 138), (330, 136), (356, 150), (372, 170), (384, hor + 8), (360, 196), (300, 198), (270, 190)]
    d.polygon(rock, fill=K)
    for i in range(14):
        y = 150 + i * 3
        d.line([280 + (i * 7) % 30, y, 330 + (i * 11) % 40, y], fill=WH)
    # tower
    bx0, bx1, tx0, tx1, top, base = 304, 346, 316, 334, 52, 142
    tower = [(bx0, base), (tx0, top), (tx1, top), (bx1, base)]
    d.polygon(tower, fill=WH, outline=K)
    for k in range(3):  # black bands
        ya, yb = 62 + k * 32, 82 + k * 32
        def edge(y, a, b):
            t = (y - top) / (base - top)
            return a + (b - a) * t
        d.polygon([(edge(ya, tx0, bx0), ya), (edge(ya, tx1, bx1), ya), (edge(yb, tx1, bx1), yb), (edge(yb, tx0, bx0), yb)], fill=K)
    d.rectangle([tx0 - 6, top - 4, tx1 + 6, top], fill=K)  # gallery
    d.line([tx0 - 6, top - 12, tx1 + 6, top - 12], fill=K)
    for x in range(tx0 - 6, tx1 + 7, 5):
        d.line([x, top - 12, x, top - 4], fill=K)
    d.rectangle([tx0 + 2, top - 34, tx1 - 2, top - 12], fill=WH, outline=K, width=2)  # lantern room
    d.line([tx0 + 9, top - 34, tx0 + 9, top - 12], fill=K)
    d.line([tx1 - 9, top - 34, tx1 - 9, top - 12], fill=K)
    d.polygon([(tx0 - 2, top - 34), (325, top - 52), (tx1 + 2, top - 34)], fill=K)  # roof
    d.line([325, top - 52, 325, top - 60], fill=K, width=2)
    d.rectangle([321, 118, 329, 142], fill=K)  # door
    d.rectangle([321, 78, 329, 86], fill=K)
    # the beams, dithered, fanning to the left and right
    lamp = (325, top - 23)
    for sgn in (-1, 1):  # light cones: cleared sky with a few dark rays at the edges
        far = lamp[0] + sgn * 300
        cone = [lamp, (far, lamp[1] - 26), (far, lamp[1] + 8)]
        d.polygon(cone, fill=WH)
        d.line([lamp, cone[1]], fill=K)
        d.line([lamp, cone[2]], fill=K)
        for k in (0.3, 0.6):
            d.line([lamp, (far, lamp[1] - 26 + 34 * k)], fill=K)
    d.rectangle([tx0 + 2, top - 34, tx1 - 2, top - 12], fill=WH, outline=K, width=2)
    d.line([tx0 + 9, top - 34, tx0 + 9, top - 12], fill=K)
    d.line([tx1 - 9, top - 34, tx1 - 9, top - 12], fill=K)
    wave_rows(d, rng, hor + 10, H - 10, avoid=lambda x, y: 255 < x < 395 and y < 202)
    frame(g, d)
    return g


def mountains():
    g = Image.new("L", (W, H), WH)
    d = ImageDraw.Draw(g)
    rng = random.Random(2)
    circle(d, (330, 58), 26, outline=K, width=2)
    circle(d, (330, 58), 19, outline=K)
    for a in range(0, 360, 20):  # sun rays
        ca, sa = math.cos(math.radians(a)), math.sin(math.radians(a))
        d.line([330 + ca * 34, 58 + sa * 34, 330 + ca * 42, 58 + sa * 42], fill=K)
    cloud(d, 90, 50, 1.1)
    cloud(d, 170, 84, 0.8)
    bird(d, 220, 40)
    bird(d, 236, 50, 0.8)
    bird(d, 205, 56, 0.7)

    def ridge(base, amp, seed, rough):
        r = random.Random(seed)
        pts, y, x = [], base, 0
        while x <= W + 20:
            pts.append((x, y))
            x += r.randint(18, 40)
            y = base - r.randint(0, amp) if r.random() < 0.6 else base - r.randint(0, amp // 3)
        return pts

    def fill_ridge(pts, density, outline=True, snow=False):
        poly = pts + [(W, H), (0, H)]
        dith(g, (0, 0, W, H), density, poly=poly) if density < 1 else d.polygon(poly, fill=K)
        if outline:
            d.line(pts, fill=K, width=2)
        if snow:
            for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
                if y0 < 120 and y1 < 130:
                    pk = (x0, y0) if y0 < y1 else (x1, y1)
                    d.polygon([(pk[0] - 14, pk[1] + 12), (pk[0] - 5, pk[1] + 7), (pk[0], pk[1] + 13), (pk[0] + 6, pk[1] + 6), (pk[0] + 14, pk[1] + 12), pk], fill=WH)
    far = [(0, 150), (40, 118), (82, 140), (130, 96), (178, 134), (220, 110), (262, 142), (318, 100), (370, 138), (410, 120), (460, 150)]
    mid = [(0, 178), (50, 150), (96, 172), (150, 128), (206, 170), (260, 146), (312, 174), (366, 134), (420, 166), (470, 150)]
    near = [(0, 214), (60, 190), (120, 206), (190, 176), (250, 208), (320, 190), (380, 210), (440, 184), (470, 200)]
    fill_ridge(far, 0.22)
    # snow caps on far peaks
    for pk in ((130, 96), (318, 100)):
        d.polygon([(pk[0] - 14, pk[1] + 14), (pk[0] - 6, pk[1] + 9), (pk[0], pk[1] + 16), (pk[0] + 7, pk[1] + 8), (pk[0] + 14, pk[1] + 14), pk], fill=WH, outline=K)
    fill_ridge(mid, 0.55)
    fill_ridge(near, 1.0, outline=False)
    # pines on the near ridge
    for x in range(14, W, 22):
        y = 214 - int(24 * (0.5 + 0.5 * math.sin(x / 47.0 + 1)))
        y = min(y, 226)
        h = rng.randint(14, 22)
        d.polygon([(x, y - h), (x - 6, y), (x + 6, y)], fill=WH)
        d.line([x, y, x, y + 4], fill=WH)
    frame(g, d)
    return g


def sailing_boat():
    g = Image.new("L", (W, H), WH)
    d = ImageDraw.Draw(g)
    rng = random.Random(3)
    hor = 134
    circle(d, (74, 86), 20, outline=K, width=2)
    circle(d, (74, 86), 13, fill=K)
    cloud(d, 300, 48, 1.2)
    cloud(d, 372, 80, 0.8)
    cloud(d, 190, 30, 0.7)
    bird(d, 150, 62)
    bird(d, 166, 72, 0.8)
    d.line([0, hor, W, hor], fill=K, width=2)
    wave_rows(d, rng, hor + 8, H - 10, avoid=lambda x, y: 150 < x < 300 and 120 < y < 196)
    # reflection of the sun
    for i in range(7):
        y = hor + 8 + i * 8
        wdt = 22 - i * 2
        d.line([74 - wdt, y, 74 + wdt, y], fill=K)
    # boat
    d.polygon([(158, 176), (290, 176), (270, 198), (178, 198)], fill=K)
    d.line([160, 172, 288, 172], fill=K, width=2)
    d.rectangle([180, 180, 190, 184], fill=WH)
    d.rectangle([200, 180, 210, 184], fill=WH)
    d.line([220, 172, 220, 56], fill=K, width=3)  # mast
    d.polygon([(224, 62), (224, 168), (268, 168)], fill=WH, outline=K, width=2)  # mainsail
    d.polygon([(216, 76), (216, 168), (176, 168)], fill=WH, outline=K, width=2)  # jib
    for k in range(3):
        d.line([224, 100 + k * 22, 224 + 16 + k * 10, 100 + k * 22], fill=K)
    for k in range(3):
        d.line([216, 108 + k * 20, 216 - 12 - k * 8, 108 + k * 20], fill=K)
    d.polygon([(220, 56), (238, 61), (220, 66)], fill=K)  # pennant
    d.line([178, 198, 270, 198], fill=K, width=2)
    for i in range(4):  # wake and reflection
        d.line([172 + i * 6, 204 + i * 6, 276 - i * 6, 204 + i * 6], fill=K)
    frame(g, d)
    return g


def moon_water():
    g = Image.new("L", (W, H), WH)
    d = ImageDraw.Draw(g)
    rng = random.Random(4)
    hor = 150
    dith(g, (0, 0, W, hor), lambda y: 0.7 - 0.45 * y / hor)
    mc = (220, 74)
    stars(g, d, rng, 130, (8, 8, W - 9, hor - 6), avoid=lambda x, y: math.hypot(x - mc[0], y - mc[1]) < 74)
    circle(d, mc, 56, fill=K)
    circle(d, mc, 52, fill=WH)
    for cx, cy, r in ((200, 56, 10), (238, 84, 13), (214, 96, 6), (248, 50, 6), (190, 86, 5)):
        circle(d, (cx, cy), r, outline=K)
        d.arc([cx - r + 2, cy - r + 2, cx + r - 2, cy + r - 2], 200, 300, fill=K)
    # water
    d.rectangle([0, hor, W, H], fill=WH)
    d.line([0, hor, W, hor], fill=K, width=2)
    dith(g, (0, hor + 1, W, H), lambda y: 0.30 - 0.20 * (y - hor) / (H - hor))
    for i in range(10):  # moon path: bars that widen toward the viewer
        y = hor + 8 + i * 8
        wdt = 30 + i * 6
        rr = random.Random(100 + i)
        x = mc[0] - wdt
        while x < mc[0] + wdt:
            ln = rr.randint(6, 18)
            d.line([x, y, min(x + ln, mc[0] + wdt), y], fill=WH, width=2)
            x += ln + rr.randint(4, 12)
    wave_rows(d, rng, hor + 6, H - 10, density=0.55, ink=K, avoid=lambda x, y: abs(x - mc[0]) < 80 and y < 232)
    # a little boat and the far shore
    d.polygon([(70, hor - 8), (110, hor - 8), (102, hor - 1), (78, hor - 1)], fill=K)
    d.line([90, hor - 8, 90, hor - 34], fill=K, width=2)
    d.polygon([(92, hor - 32), (92, hor - 10), (108, hor - 10)], fill=WH, outline=K)
    d.polygon([(330, hor), (352, hor - 14), (376, hor - 6), (404, hor - 20), (440, hor - 4), (440, hor)], fill=K)
    frame(g, d)
    return g


def pine_forest():
    g = Image.new("L", (W, H), WH)
    d = ImageDraw.Draw(g)
    rng = random.Random(5)
    dith(g, (0, 0, W, 150), lambda y: 0.6 - 0.5 * y / 150)
    stars(g, d, rng, 100, (8, 8, W - 9, 110))
    circle(d, (340, 52), 25, fill=WH)  # the moon: a white disc in a black ring
    circle(d, (340, 52), 25, outline=K, width=2)
    circle(d, (332, 46), 5, outline=K)
    circle(d, (348, 60), 3, outline=K)

    def pine(x, base, h, ink, trim=None):
        w = h * 0.32
        tiers = 4
        for t in range(tiers):
            y1 = base - h * (t / tiers) * 0.8
            y0 = base - h * ((t + 1.3) / tiers) * 0.9 - (h * 0.05 if t == tiers - 1 else 0)
            ww = w * (1 - t * 0.2)
            d.polygon([(x, y0 - (6 if t == tiers - 1 else 0)), (x - ww, y1), (x + ww, y1)], fill=ink)
        d.rectangle([x - 2, base - h * 0.1, x + 2, base + 4], fill=ink)

    # far rows: white trees with black outline on the dark sky; near rows: solid black on white snow
    d.polygon([(0, 150), (60, 138), (130, 148), (210, 134), (300, 150), (380, 136), (440, 146), (440, 170), (0, 170)], fill=K)
    for x in range(8, W, 26):
        pine(x + rng.randint(-4, 4), 158, rng.randint(34, 46), K)
    d.rectangle([0, 160, W, H], fill=WH)
    d.polygon([(0, 168), (90, 160), (180, 170), (270, 160), (360, 168), (440, 160), (440, H), (0, H)], fill=WH, outline=K)
    for y in range(172, H - 8, 7):  # snow drift strokes
        x = rng.randint(0, 40)
        while x < W:
            ln = rng.randint(10, 30)
            d.line([x, y, x + ln, y], fill=K)
            x += ln + rng.randint(24, 60)
    for x, b, h in ((30, 214, 80), (96, 220, 96), (170, 216, 70), (250, 222, 100), (330, 214, 84), (402, 220, 92)):
        pine(x, b, h, K)
    # snow on near pines (white dashes)
    frame(g, d)
    return g


def city():
    g = Image.new("L", (W, H), WH)
    d = ImageDraw.Draw(g)
    rng = random.Random(6)
    hor = 176
    dith(g, (0, 0, W, hor), lambda y: 0.62 - 0.42 * y / hor)
    stars(g, d, rng, 90, (8, 8, W - 9, 90))
    circle(d, (360, 48), 19, fill=WH)
    circle(d, (360, 48), 19, outline=K, width=2)
    circle(d, (354, 44), 4, outline=K)
    x = 8
    blds = []
    while x < W - 10:
        w = rng.randint(24, 46)
        h = rng.randint(50, 138)
        blds.append((x, w, h))
        x += w + rng.randint(0, 3)
    for i, (x, w, h) in enumerate(blds):
        top = hor - h
        d.rectangle([x, top, x + w, hor], fill=K)
        if i % 4 == 1:  # stepped roof
            d.rectangle([x + 6, top - 8, x + w - 6, top], fill=K)
        if i % 5 == 2:  # antenna
            d.line([x + w // 2, top, x + w // 2, top - 26], fill=K, width=2)
            d.point((x + w // 2, top - 28), fill=K)
        if i % 6 == 4:  # pointed roof
            d.polygon([(x, top), (x + w // 2, top - 16), (x + w, top)], fill=K)
        for wy in range(top + 6, hor - 8, 9):
            for wx in range(x + 5, x + w - 4, 8):
                if rng.random() < 0.55:
                    d.rectangle([wx, wy, wx + 3, wy + 4], fill=WH)
    d.rectangle([0, hor, W, hor + 4], fill=K)
    # river with reflections
    for i in range(10):
        y = hor + 10 + i * 6
        xx = rng.randint(0, 30)
        while xx < W:
            ln = rng.randint(8, 26)
            d.line([xx, y, xx + ln, y], fill=K)
            xx += ln + rng.randint(10, 40)
    # a bridge
    d.line([0, 206, W, 206], fill=K, width=3)
    for xx in range(0, W, 22):
        d.line([xx, 206, xx + 11, 218], fill=K)
        d.line([xx + 11, 218, xx + 22, 206], fill=K)
    frame(g, d)
    return g


def windmill():
    g = Image.new("L", (W, H), WH)
    d = ImageDraw.Draw(g)
    rng = random.Random(7)
    cloud(d, 90, 48, 1.2)
    cloud(d, 360, 40, 1.0)
    cloud(d, 270, 74, 0.7)
    circle(d, (60, 120), 0, fill=K)
    for k in range(4):
        bird(d, 340 + k * 14, 96 + (k % 2) * 8, 0.8)
    # hills with furrow lines
    h1 = [(0, 168), (80, 150), (170, 160), (260, 146), (350, 158), (440, 148), (440, H), (0, H)]
    d.polygon(h1, fill=WH, outline=K)
    d.line(h1[:7], fill=K, width=2)
    for i in range(7):
        y = 176 + i * 9
        pts = [(x, y + 5 * math.sin((x + i * 30) / 38.0)) for x in range(0, W + 1, 8)]
        d.line(pts, fill=K)
    # the windmill on the left hill
    cx, base, top = 300, 156, 74
    body = [(cx - 24, base), (cx - 13, top), (cx + 13, top), (cx + 24, base)]
    d.polygon(body, fill=WH, outline=K, width=2)
    for y in range(top + 12, base, 12):  # brick courses
        t = (y - top) / (base - top)
        d.line([cx - 13 - 11 * t, y, cx + 13 + 11 * t, y], fill=K)
    d.polygon([(cx - 17, top), (cx, top - 22), (cx + 17, top)], fill=K)  # cap
    d.rectangle([cx - 5, base - 22, cx + 5, base], fill=K)  # door
    d.rectangle([cx - 4, top + 22, cx + 4, top + 34], fill=K)  # window
    hub = (cx, top - 6)
    circle(d, hub, 4, fill=K)
    for k in range(4):
        a = math.radians(22 + 90 * k)
        ca, sa = math.cos(a), math.sin(a)
        ex, ey = hub[0] + ca * 74, hub[1] + sa * 74
        d.line([hub[0], hub[1], ex, ey], fill=K, width=3)
        # lattice sail on one side of the arm
        nx, ny = -sa, ca
        p0 = (hub[0] + ca * 16 + nx * 2, hub[1] + sa * 16 + ny * 2)
        p1 = (hub[0] + ca * 72 + nx * 2, hub[1] + sa * 72 + ny * 2)
        p2 = (p1[0] + nx * 17, p1[1] + ny * 17)
        p3 = (p0[0] + nx * 17, p0[1] + ny * 17)
        d.polygon([p0, p1, p2, p3], fill=WH, outline=K)
        for j in range(1, 6):
            t = j / 6
            a0 = (p0[0] + (p1[0] - p0[0]) * t, p0[1] + (p1[1] - p0[1]) * t)
            a1 = (p3[0] + (p2[0] - p3[0]) * t, p3[1] + (p2[1] - p3[1]) * t)
            d.line([a0, a1], fill=K)
        d.line([((p0[0] + p3[0]) / 2, (p0[1] + p3[1]) / 2), ((p1[0] + p2[0]) / 2, (p1[1] + p2[1]) / 2)], fill=K)
    # small farm house and fence
    d.rectangle([80, 150, 116, 172], fill=WH, outline=K, width=2)
    d.polygon([(74, 152), (98, 132), (122, 152)], fill=K)
    d.rectangle([94, 160, 102, 172], fill=K)
    for x in range(130, 200, 8):
        d.line([x, 168, x, 178], fill=K)
    d.line([130, 171, 196, 171], fill=K)
    d.line([130, 176, 196, 176], fill=K)
    frame(g, d)
    return g


def cabin():
    g = Image.new("L", (W, H), WH)
    d = ImageDraw.Draw(g)
    rng = random.Random(8)
    dith(g, (0, 0, W, 150), lambda y: 0.5 - 0.4 * y / 150)
    stars(g, d, rng, 70, (8, 8, W - 9, 100))
    circle(d, (92, 52), 18, fill=WH)
    # hills
    d.polygon([(0, 150), (80, 130), (170, 146), (260, 124), (350, 142), (440, 128), (440, H), (0, H)], fill=WH, outline=K, width=2)
    # distant pines
    for x in range(20, 440, 38):
        y = 142 - int(14 * (0.5 + 0.5 * math.sin(x / 61.0)))
        h = rng.randint(18, 26)
        d.polygon([(x, y - h), (x - 7, y), (x + 7, y)], fill=K)
    # cabin
    cx0, cx1, cy0, cy1 = 180, 292, 160, 212
    d.rectangle([cx0, cy0, cx1, cy1], fill=WH, outline=K, width=3)
    for y in range(cy0 + 8, cy1, 8):  # logs
        d.line([cx0, y, cx1, y], fill=K)
    d.polygon([(cx0 - 14, cy0 + 2), ((cx0 + cx1) // 2, cy0 - 40), (cx1 + 14, cy0 + 2)], fill=K)
    d.polygon([(cx0 - 6, cy0 - 3), ((cx0 + cx1) // 2, cy0 - 36), (cx1 + 6, cy0 - 3)], fill=WH)  # snow on the roof
    d.polygon([(cx0 - 14, cy0 + 2), ((cx0 + cx1) // 2, cy0 - 40), (cx1 + 14, cy0 + 2), (cx1 + 8, cy0 + 2), ((cx0 + cx1) // 2, cy0 - 31), (cx0 - 8, cy0 + 2)], fill=K)
    d.rectangle([cx1 - 30, cy0 - 40, cx1 - 16, cy0 - 14], fill=K)  # chimney
    d.rectangle([cx1 - 32, cy0 - 44, cx1 - 14, cy0 - 38], fill=WH, outline=K)
    for i in range(5):  # smoke
        sx = cx1 - 23 + 7 * math.sin(i * 1.3) + i * 3
        circle(d, (sx, cy0 - 54 - i * 12), 5 + i * 2, outline=K)
    d.rectangle([cx0 + 14, cy0 + 16, cx0 + 44, cy0 + 40], fill=WH, outline=K, width=3)  # lit window
    d.line([cx0 + 29, cy0 + 16, cx0 + 29, cy0 + 40], fill=K, width=2)
    d.line([cx0 + 14, cy0 + 28, cx0 + 44, cy0 + 28], fill=K, width=2)
    d.rectangle([cx1 - 46, cy0 + 14, cx1 - 18, cy1], fill=K)  # door
    d.point((cx1 - 24, cy0 + 34), fill=WH)
    d.arc([cx0 - 4, cy1 - 4, cx1 + 4, cy1 + 10], 0, 180, fill=K)
    # light from the window onto the snow
    dith(g, (0, 0, W, H), 0.0)
    # foreground pines
    def pine(x, base, h):
        for t in range(4):
            y1 = base - h * t / 4 * 0.8
            y0 = base - h * (t + 1.3) / 4 * 0.9
            ww = h * 0.3 * (1 - t * 0.2)
            d.polygon([(x, y0), (x - ww, y1), (x + ww, y1)], fill=K)
        d.rectangle([x - 2, base - 6, x + 2, base + 4], fill=K)
    pine(70, 224, 90)
    pine(112, 228, 66)
    pine(388, 226, 96)
    pine(346, 230, 62)
    # snow drift strokes and falling snow
    for y in range(218, H - 8, 6):
        x = rng.randint(0, 50)
        while x < W:
            ln = rng.randint(8, 24)
            if not (60 < x < 130 or 330 < x < 410):
                d.line([x, y, x + ln, y], fill=K)
            x += ln + rng.randint(30, 70)
    for _ in range(70):
        x, y = rng.randint(10, W - 10), rng.randint(10, 190)
        d.point((x, y), fill=K if y > 100 else WH)
        if rng.random() < 0.3:
            d.point((x + 1, y), fill=K if y > 100 else WH)
    frame(g, d)
    return g


SCENES = [("lighthouse", lighthouse), ("mountains", mountains), ("boat", sailing_boat), ("moon", moon_water),
          ("pines", pine_forest), ("city", city), ("windmill", windmill), ("cabin", cabin)]


def to_bits(g):
    return g.point(lambda v: 255 if v >= 128 else 0).convert("1")


def sbm(bits):
    stride = (W + 7) // 8
    out = bytearray(b"SBM1" + struct.pack("<HH", W, H))
    px = bits.load()
    for y in range(H):
        for bx in range(stride):
            b = 0
            for k in range(8):
                x = bx * 8 + k
                b = (b << 1) | (1 if x < W and px[x, y] else 0)
            out.append(b)
    return bytes(out)


def build():
    files, blobs, sheet = {}, [], Image.new("1", (W * 2 + 12, (H + 4) * 4), 1)
    for i, (name, fn) in enumerate(SCENES):
        bits = to_bits(fn())
        blobs.append((name, sbm(bits)))
        files[ART / f"thought_{name}.png"] = bits
        sheet.paste(bits, ((i % 2) * (W + 12), (i // 2) * (H + 4)))
    files[ART / "thought_sheet.png"] = sheet
    lines = [
        "// GENERATED by scripts/gen_thought_art.py. Do not edit. Original 1-bit scenes for the Thought of the day lock page,",
        f"// {W}x{H}, .sbm bytes (parse with gfx::sbm_parse). Const data: flash, not DRAM.",
        '#include "gfx/thought_art.h"',
        "",
        "namespace gfx {",
        "namespace {",
    ]
    for name, blob in blobs:
        lines.append(f"const uint8_t kScene_{name}[] = {{")
        for i in range(0, len(blob), 16):
            lines.append("    " + ", ".join(f"0x{b:02X}" for b in blob[i:i + 16]) + ",")
        lines.append("};")
    lines += ["}  // namespace", "", f"const int THOUGHT_SCENES = {len(blobs)};", "const ThoughtScene THOUGHT_ART[] = {"]
    lines += [f'    {{"{n}", kScene_{n}, sizeof kScene_{n}}},' for n, _ in blobs]
    lines += ["};", "", "}  // namespace gfx", ""]
    return "\n".join(lines), [(ART / f"thought_{n}.sbm", b) for n, b in blobs], files


if __name__ == "__main__":
    cpp, sbms, pngs = build()
    if "--check" in sys.argv:
        ok = CPP.exists() and CPP.read_text() == cpp and all(p.exists() and p.read_bytes() == b for p, b in sbms)
        sys.exit(0 if ok else "thought art is not current")
    ART.mkdir(parents=True, exist_ok=True)
    CPP.write_text(cpp)
    for p, b in sbms:
        p.write_bytes(b)
    for p, im in pngs.items():
        im.save(p)
    print(f"wrote {CPP} ({len(sbms)} scenes, {sum(len(b) for _, b in sbms)} bytes)")
