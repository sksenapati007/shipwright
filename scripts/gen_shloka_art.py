#!/usr/bin/env python3
"""Generates the pixel-art scenes of the Shloka of the day lock page: eight ORIGINAL 1-bit pictures of sacred SYMBOLS, 440x200, drawn
procedurally (shapes, ordered dither and seeded strokes; no source image, nothing traced or copied). Only symbols and objects: no human
or divine figures.

Scenes (the firmware picks one by the day number, see sys/shloka.h scene_for): om, lotus, diya (oil lamp), kalash (water pot with mango
leaves and coconut), shankha (conch), trishul (trident with damru drum), feather (peacock feather with bansuri flute), veena.
The Om is the Devanagari letter U+0950 set in Noto Serif Devanagari Bold (SIL OFL, already in the firmware assets).

Outputs (deterministic):
  firmware/assets/art/shloka_<name>.sbm   "SBM1", u16le w, u16le h, packed rows MSB first, bit set = white
  firmware/assets/art/shloka_<name>.png   previews, plus shloka_sheet.png (all eight)
  firmware/src/gfx/shloka_art.cpp         committed byte arrays (the firmware build needs no Python)
Run: source .venv/bin/activate && python scripts/gen_shloka_art.py   (--check verifies the committed files are current)
"""
import math
import random
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
ART = ROOT / "firmware/assets/art"
CPP = ROOT / "firmware/src/gfx/shloka_art.cpp"
FONT = ROOT / "firmware/assets/fonts/subset/NotoSerifDevanagari-Bold.ttf"
W, H = 440, 200
CX = W // 2
K, WH = 0, 255
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def dith(g, box, density, mask=None):
    """Ordered-dither black over box (x0, y0, x1, y1); density 0..1 or a callable of (x, y); optional L-mode mask (non-zero = paint)."""
    x0, y0, x1, y1 = [int(v) for v in box]
    px = g.load()
    mpx = mask.load() if mask is not None else None
    for y in range(max(0, y0), min(H, y1)):
        for x in range(max(0, x0), min(W, x1)):
            if mpx is not None and mpx[x, y] == 0:
                continue
            dd = density(x, y) if callable(density) else density
            if BAYER[y % 4][x % 4] < dd * 16:
                px[x, y] = K


def circle(d, c, r, fill=None, outline=None, width=1):
    d.ellipse([c[0] - r, c[1] - r, c[0] + r, c[1] + r], fill=fill, outline=outline, width=width)


def ellipse(d, c, rx, ry, fill=None, outline=None, width=1):
    d.ellipse([c[0] - rx, c[1] - ry, c[0] + rx, c[1] + ry], fill=fill, outline=outline, width=width)


def rot(p, a, o=(0, 0)):
    c, s = math.cos(a), math.sin(a)
    x, y = p[0] - o[0], p[1] - o[1]
    return (o[0] + x * c - y * s, o[1] + x * s + y * c)


def lens(a, b, bulge, n=24, side=1):
    """Points of a pointed leaf from a to b (bulge = half width at the middle, side +1 / -1 / 0 for both)."""
    ax, ay = a
    bx, by = b
    dx, dy = bx - ax, by - ay
    ln = math.hypot(dx, dy) or 1
    nx, ny = -dy / ln, dx / ln
    up, dn = [], []
    for i in range(n + 1):
        t = i / n
        w = bulge * math.sin(math.pi * t) ** 0.8
        up.append((ax + dx * t + nx * w, ay + dy * t + ny * w))
        dn.append((ax + dx * t - nx * w, ay + dy * t - ny * w))
    if side > 0:
        return up + [b, a]
    if side < 0:
        return dn + [b, a]
    return up + dn[::-1]


def stars(g, d, rng, n, box, avoid=None, ink=WH):
    x0, y0, x1, y1 = box
    for _ in range(n):
        x, y = rng.randint(x0, x1), rng.randint(y0, y1)
        if avoid and avoid(x, y):
            continue
        d.point((x, y), fill=ink)
        if rng.random() < 0.18:
            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                d.point((x + dx, y + dy), fill=ink)


def sparkle(d, x, y, r, ink=K):
    d.line([x - r, y, x + r, y], fill=ink)
    d.line([x, y - r, x, y + r], fill=ink)
    d.line([x - r // 2, y - r // 2, x + r // 2, y + r // 2], fill=ink)
    d.line([x - r // 2, y + r // 2, x + r // 2, y - r // 2], fill=ink)


def frame(g, d):
    d.rectangle([0, 0, W - 1, H - 1], outline=K, width=3)
    d.rectangle([6, 6, W - 7, H - 7], outline=K, width=1)
    for x, y in ((11, 11), (W - 12, 11), (11, H - 12), (W - 12, H - 12)):  # small diamonds in the corners
        d.polygon([(x, y - 4), (x + 4, y), (x, y + 4), (x - 4, y)], fill=K)


def border_dots(d, y, x0=18, x1=W - 18, step=10, r=1):
    x = x0
    while x <= x1:
        d.ellipse([x - r, y - r, x + r, y + r], fill=K)
        x += step


def new():
    g = Image.new("L", (W, H), WH)
    return g, ImageDraw.Draw(g)


def sky(g, top=0.55, bottom=0.05, y1=H):
    dith(g, (0, 0, W, y1), lambda x, y: top + (bottom - top) * min(1.0, y / max(1, y1)))


def clear_disc(g, c, r, margin=0):
    """Paint a white disc (used to keep a halo clean of dither)."""
    ImageDraw.Draw(g).ellipse([c[0] - r - margin, c[1] - r - margin, c[0] + r + margin, c[1] + r + margin], fill=WH)


# ---------------------------------------------------------------- scenes
def om():
    g, d = new()
    rng = random.Random(11)
    sky(g, 0.62, 0.12)
    stars(g, d, rng, 90, (10, 10, W - 11, H - 11))
    c = (CX, H // 2)  # the sun disc sits on the frame centre (owner: it was 2 px high)
    R = 66
    # sun-burst: rays, then clean rings
    for i in range(48):
        a = i * math.pi * 2 / 48
        r0, r1 = R, R + (14 if i % 2 else 26)
        d.line([c[0] + r0 * math.cos(a), c[1] + r0 * math.sin(a), c[0] + r1 * math.cos(a), c[1] + r1 * math.sin(a)], fill=WH, width=3)
    clear_disc(g, c, R)
    circle(d, c, R, outline=K, width=3)
    circle(d, c, R - 6, outline=K, width=1)
    for i in range(32):  # bead ring
        a = i * math.pi * 2 / 32
        circle(d, (c[0] + (R - 13) * math.cos(a), c[1] + (R - 13) * math.sin(a)), 2, fill=K)
    circle(d, c, R - 20, outline=K, width=1)
    # lotus petals around the lower half of the ring
    for i in range(-3, 4):
        a = math.pi / 2 + i * 0.32
        p0 = (c[0] + R * math.cos(a), c[1] + R * math.sin(a))
        p1 = (c[0] + (R + 20) * math.cos(a), c[1] + (R + 20) * math.sin(a))
        d.polygon(lens(p0, p1, 6, side=0), fill=WH, outline=K)
    f = ImageFont.truetype(str(FONT), 80)
    # Centre the glyph by its INK box, not its text box: the anchor 'mm' left the Om 14 px above the disc centre.
    x0, y0, x1, y1 = d.textbbox((0, 0), "\u0950", font=f, anchor="lt")
    d.text((c[0] - (x0 + x1) / 2, c[1] - (y0 + y1) / 2), "\u0950", font=f, fill=K, anchor="lt")
    for sx in (64, W - 64):
        sparkle(d, sx, c[1], 9)
        circle(d, (sx, c[1]), 3, fill=K)
    for sx, sy in ((34, 40), (W - 34, 40), (34, 160), (W - 34, 160)):
        sparkle(d, sx, sy, 6)
    frame(g, d)
    return g


def lotus():
    g, d = new()
    rng = random.Random(21)
    hor = 140
    sky(g, 0.42, 0.04, hor)
    # sun disc low behind the flower
    clear_disc(g, (CX, 92), 80)
    for i in range(32):
        a = math.pi + i * math.pi / 31
        d.line([CX + 66 * math.cos(a), 112 + 66 * math.sin(a), CX + 78 * math.cos(a), 112 + 78 * math.sin(a)], fill=K)
    # water
    d.rectangle([0, hor, W, H], fill=WH)
    d.line([0, hor, W, hor], fill=K, width=2)
    y = hor + 6
    while y < H - 8:
        t = (y - hor) / (H - hor)
        x = rng.randint(0, 20)
        while x < W:
            ln = 10 + 24 * t * (0.6 + rng.random())
            if not (CX - 70 < x < CX + 70 and y < hor + 14):
                d.arc([x, y - 2, x + ln, y + 2 + 3 * t], 0, 180, fill=K)
            x += ln + 14 + 30 * rng.random()
        y += 7 + 3 * t
    # lily pads
    for px, py, rx in ((70, 168, 38), (W - 76, 172, 34), (130, 184, 24), (W - 140, 186, 22)):
        ellipse(d, (px, py), rx, rx // 4, fill=WH, outline=K, width=2)
        d.polygon([(px, py), (px + rx, py - 2), (px + rx, py + 3)], fill=WH)
        d.line([px, py, px - rx // 2, py - rx // 6], fill=K)
        d.line([px, py, px + rx // 3, py + rx // 5], fill=K)
    # the flower: three rows of petals fanning from the base point
    base = (CX, 150)
    rows = [(8, 108, 22, 0.20, 0.5), (7, 92, 22, 0.20, 0.3), (5, 74, 19, 0.20, 0.1)]
    for n, ln, wd, step, off in rows:
        for i in range(n):
            ang = (i - (n - 1) / 2) * (step + 0.06 * (ln > 100) + 0.02)
            tip = (base[0] + ln * math.sin(ang), base[1] - ln * math.cos(ang))
            pts = lens(base, tip, wd, side=0)
            d.polygon(pts, fill=WH, outline=K)
            d.line([base, (base[0] + (tip[0] - base[0]) * 0.8, base[1] + (tip[1] - base[1]) * 0.8)], fill=K)
            for k in (0.35, 0.55):  # veins
                mid = (base[0] + (tip[0] - base[0]) * k, base[1] + (tip[1] - base[1]) * k)
                d.line([mid, (mid[0] + (tip[0] - base[0]) * 0.18 + wd * 0.5, mid[1] + (tip[1] - base[1]) * 0.18)], fill=K)
                d.line([mid, (mid[0] + (tip[0] - base[0]) * 0.18 - wd * 0.5, mid[1] + (tip[1] - base[1]) * 0.18)], fill=K)
    ellipse(d, (CX, 146), 22, 8, fill=K)
    for i in range(-3, 4):
        d.line([CX + i * 6, 146, CX + i * 8, 130], fill=K)
        circle(d, (CX + i * 8, 129), 2, fill=K)
    # a bud and two leaves on the sides
    for sx, sg in ((92, -1), (W - 92, 1)):
        d.line([sx, 168, sx, 124], fill=K, width=2)
        d.polygon(lens((sx, 124), (sx + sg * 6, 92), 9, side=0), fill=K)
        d.polygon(lens((sx, 124), (sx - sg * 4, 100), 5, side=1), fill=WH, outline=K)
    frame(g, d)
    return g


def diya():
    g, d = new()
    rng = random.Random(31)
    sky(g, 0.82, 0.55)
    stars(g, d, rng, 110, (10, 10, W - 11, 130), ink=WH)
    fc = (CX, 74)
    # glow: clear disc with a ring of rays
    clear_disc(g, fc, 62)
    for i in range(40):
        a = i * math.pi * 2 / 40
        r1 = 78 if i % 2 else 90
        d.line([fc[0] + 64 * math.cos(a), fc[1] + 64 * math.sin(a), fc[0] + r1 * math.cos(a), fc[1] + r1 * math.sin(a)], fill=WH, width=2)
    circle(d, fc, 62, outline=K, width=1)
    circle(d, fc, 56, outline=K, width=1)
    # flame
    flame = [(CX, 24), (CX + 6, 38), (CX + 17, 56), (CX + 20, 74), (CX + 14, 90), (CX, 98), (CX - 14, 90), (CX - 20, 74), (CX - 17, 56), (CX - 6, 38)]
    d.polygon(flame, fill=WH, outline=K)
    d.line(flame + [flame[0]], fill=K, width=3)
    inner = [(CX, 52), (CX + 8, 68), (CX + 9, 80), (CX, 90), (CX - 9, 80), (CX - 8, 68)]
    d.polygon(inner, fill=K)
    d.polygon([(CX, 60), (CX + 3, 72), (CX, 82), (CX - 3, 72)], fill=WH)
    d.line([CX, 96, CX, 104], fill=K, width=3)  # wick
    # the lamp: a shallow bowl with a spout to the left
    bowl = [(CX - 92, 106), (CX - 70, 112), (CX - 60, 112)]
    pts = []
    for i in range(0, 21):
        a = math.pi * i / 20
        pts.append((CX + 62 * math.cos(a), 108 + 38 * math.sin(a)))
    body = [(CX + 62, 108)] + pts[::-1][1:-1] + [(CX - 62, 108)]
    d.polygon([(CX - 62, 108), (CX - 100, 100), (CX - 86, 112), (CX - 56, 126)] + [(CX + 62 * math.cos(math.pi * i / 20), 108 + 38 * math.sin(math.pi * i / 20)) for i in range(0, 21)][::-1], fill=K)
    d.polygon([(CX - 62, 108), (CX + 62, 108), (CX + 56, 112), (CX - 56, 112)], fill=WH)
    d.line([CX - 62, 108, CX + 62, 108], fill=K, width=3)
    d.line([CX - 100, 100, CX - 62, 108], fill=K, width=3)
    ellipse(d, (CX, 108), 56, 6, fill=WH, outline=K)  # oil
    for i, x in enumerate(range(CX - 36, CX + 50, 24)):  # a band of dots on the belly
        circle(d, (x, 126), 3, fill=WH)
    d.arc([CX - 44, 116, CX + 44, 140], 10, 170, fill=WH, width=2)
    # foot and tray
    d.polygon([(CX - 20, 144), (CX + 20, 144), (CX + 28, 156), (CX - 28, 156)], fill=K)
    ellipse(d, (CX, 160), 96, 12, fill=WH, outline=K, width=3)
    ellipse(d, (CX, 160), 80, 8, outline=K)
    for i in range(-5, 6):  # petals on the tray rim
        x = CX + i * 15
        d.polygon(lens((x, 163), (x, 172), 4, side=0), fill=K)
    # rangoli: a dotted line and scallops
    border_dots(d, 184, 24, W - 24, 12, 1)
    for x in range(30, W - 30, 24):
        d.arc([x - 12, 176, x + 12, 196], 180, 360, fill=K)
    frame(g, d)
    return g


def kalash():
    g, d = new()
    rng = random.Random(41)
    sky(g, 0.5, 0.06)
    stars(g, d, rng, 70, (10, 10, W - 11, 190), ink=WH)
    clear_disc(g, (CX, 100), 90)
    circle(d, (CX, 100), 90, outline=K, width=1)
    # mango leaves fan out behind the coconut
    top = (CX, 62)
    for ang, ln in ((-64, 46), (-40, 56), (-16, 60), (16, 60), (40, 56), (64, 46)):
        a = math.radians(ang)
        tip = (top[0] + ln * math.sin(a), top[1] - ln * math.cos(a))
        d.polygon(lens(top, tip, 10, side=0), fill=WH, outline=K)
        mid = (top[0] + (tip[0] - top[0]) * 0.85, top[1] + (tip[1] - top[1]) * 0.85)
        d.line([top, mid], fill=K)
        for k in (0.3, 0.5, 0.7):
            q = (top[0] + (tip[0] - top[0]) * k, top[1] + (tip[1] - top[1]) * k)
            dx, dy = (tip[0] - top[0]) * 0.12, (tip[1] - top[1]) * 0.12
            d.line([q, (q[0] + dy + dx, q[1] - dx + dy)], fill=K)
            d.line([q, (q[0] - dy + dx, q[1] + dx + dy)], fill=K)
    # the coconut with its tuft and husk fibres
    ellipse(d, (CX, 46), 17, 20, fill=WH, outline=K, width=3)
    d.polygon([(CX - 10, 31), (CX, 22), (CX + 10, 31), (CX + 5, 35), (CX - 5, 35)], fill=K)
    for k in (-1, 0, 1):
        d.arc([CX - 12 + k * 9, 30, CX + 12 + k * 9, 66], 100, 260 if k <= 0 else 80, fill=K)
    # the pot: rim, neck, round belly, foot
    ellipse(d, (CX, 126), 58, 44, fill=WH, outline=K, width=3)
    d.polygon([(CX - 36, 66), (CX + 36, 66), (CX + 24, 90), (CX - 24, 90)], fill=WH)
    d.line([CX - 36, 66, CX - 24, 90], fill=K, width=3)
    d.line([CX + 36, 66, CX + 24, 90], fill=K, width=3)
    d.rectangle([CX - 40, 62, CX + 40, 70], fill=K)
    d.rectangle([CX - 40, 65, CX + 40, 67], fill=WH)
    d.line([CX - 28, 84, CX + 28, 84], fill=K, width=2)
    # belly decoration: two bands, a row of petals between them, dots and a zigzag
    for yy in (104, 146):
        hw = int(58 * math.sqrt(max(0.0, 1 - ((yy - 126) / 44) ** 2)) - 2)
        d.line([CX - hw, yy, CX + hw, yy], fill=K, width=2)
    for i in range(-4, 5):
        x = CX + i * 12
        d.polygon(lens((x, 140), (x, 112 + abs(i) * 2), 6, side=0), fill=WH, outline=K)
        circle(d, (x, 108), 1, fill=K)
    for i in range(-3, 4):
        x = CX + i * 14
        d.line([x, 152, x + 7, 160, x + 14, 152], fill=K)
    d.polygon([(CX - 28, 168), (CX + 28, 168), (CX + 38, 180), (CX - 38, 180)], fill=K)
    d.line([CX - 60, 180, CX + 60, 180], fill=K, width=3)
    d.arc([CX - 124, 180, CX - 60, 196], 180, 360, fill=K)
    d.arc([CX + 60, 180, CX + 124, 196], 180, 360, fill=K)
    for sx, sy in ((50, 90), (W - 50, 90), (84, 40), (W - 84, 40), (60, 150), (W - 60, 150)):
        sparkle(d, sx, sy, 7 if sy == 90 else 5)
    frame(g, d)
    return g


def shankha():
    g, d = new()
    rng = random.Random(51)
    hor = 150
    sky(g, 0.5, 0.05, hor)
    stars(g, d, rng, 80, (10, 10, W - 11, hor - 8), ink=WH)
    clear_disc(g, (CX, 84), 80)
    circle(d, (CX, 84), 80, outline=K, width=1)
    d.rectangle([0, hor, W, H], fill=WH)
    d.line([0, hor, W, hor], fill=K, width=2)
    y = hor + 7
    while y < H - 8:
        t = (y - hor) / (H - hor)
        x = rng.randint(0, 20)
        while x < W:
            ln = 10 + 26 * t * (0.6 + rng.random())
            d.arc([x, y - 2, x + ln, y + 2 + 3 * t], 0, 180, fill=K)
            x += ln + 12 + 30 * rng.random()
        y += 8 + 3 * t
    # The conch is drawn upright on its own layer (spire at the top, the long mouth on its right side), then tilted.
    layer = Image.new("L", (W, H), WH)
    ld = ImageDraw.Draw(layer)
    ox, oy = CX, 74
    def P(x, y):
        return (ox + x, oy + y)
    right = [(0, -92), (8, -76), (20, -58), (38, -38), (54, -14), (60, 12), (56, 38), (44, 58), (26, 74), (10, 84)]
    left = [(-x, y) for x, y in right]
    left = [(x * 1.08, y) for x, y in left]
    body = [P(*p) for p in left] + [P(*p) for p in right[::-1]]
    ld.polygon(body, fill=WH)
    for yy, hw in ((-80, 6), (-68, 13), (-54, 22), (-38, 34), (-20, 48)):  # whorls of the spire
        ld.arc([ox - hw - 8, oy + yy - 7, ox + hw + 8, oy + yy + 9], 10, 170, fill=K, width=2)
    for k in range(5):  # spiral ridges following the left shoulder
        off = 10 + k * 9
        pts = []
        for i in range(0, 21):
            t = i / 20
            pts.append((ox - 8 - off * 0.9 + 4 * math.sin(math.pi * t) * 0 - (46 - off * 0.3) * 0 + (-1 if True else 1) * 0, oy - 70 + t * 150))
        ld.arc([ox - 62 + k * 7, oy - 60, ox - 6 + k * 3, oy + 84], 100, 260, fill=K, width=1)
    ld.line([P(*p) for p in left] + [P(*p) for p in right[::-1]] + [P(*left[0])], fill=K, width=3)
    # the mouth: a long almond opening with a flared lip and a black throat
    mouth = [(14, -30), (34, -10), (44, 24), (34, 62), (16, 82), (8, 50), (6, 10)]
    ld.polygon([P(*p) for p in mouth], fill=K)
    ld.polygon([P(14, -14), (ox + 30, oy + 4), (ox + 36, oy + 28), (ox + 28, oy + 54), (ox + 16, oy + 68), (ox + 14, oy + 40), (ox + 12, oy + 10)], fill=WH)
    ld.polygon([P(18, 14), P(28, 22), P(26, 44), P(18, 56)], fill=K)
    ld.line([P(*p) for p in mouth] + [P(*mouth[0])], fill=K, width=3)
    ld.arc([ox + 28, oy - 16, ox + 74, oy + 80], 280, 90, fill=K, width=3)  # the flared outer lip
    # the canal: a short tail at the foot
    ld.polygon([P(10, 84), P(-12, 88), P(-4, 100), P(6, 98)], fill=WH)
    ld.line([P(10, 84), P(8, 98), P(-4, 100), P(-12, 88)], fill=K, width=3)
    layer = layer.rotate(-16, resample=Image.BICUBIC, center=(ox, oy), fillcolor=WH).point(lambda v: 255 if v >= 128 else 0)
    mask = Image.new("L", (W, H), 0)
    md = ImageDraw.Draw(mask)
    md.polygon(body, fill=255)
    md.polygon([P(10, 84), P(-12, 88), P(-4, 100), P(6, 98)], fill=255)
    md.ellipse([ox + 24, oy - 16, ox + 76, oy + 82], fill=255)
    mask = mask.rotate(-16, resample=Image.NEAREST, center=(ox, oy), fillcolor=0)
    g.paste(layer, (0, 0), mask)
    d = ImageDraw.Draw(g)
    for sx, sy in ((50, 50), (W - 50, 50), (70, 112), (W - 70, 112), (CX - 110, 24), (CX + 110, 24)):
        sparkle(d, sx, sy, 6)
    frame(g, d)
    return g


def trishul():
    g, d = new()
    rng = random.Random(61)
    sky(g, 0.6, 0.1)
    stars(g, d, rng, 100, (10, 10, W - 11, H - 11), ink=WH)
    clear_disc(g, (352, 56), 30)
    circle(d, (352, 56), 26, fill=K)
    circle(d, (362, 50), 24, fill=WH)
    d.arc([326, 30, 378, 82], 100, 260, fill=K, width=2)
    for sx, sy in ((300, 30), (390, 108), (330, 96)):
        sparkle(d, sx, sy, 5, ink=WH)
    x = CX - 40
    clear_disc(g, (x, 104), 90)
    circle(d, (x, 104), 90, outline=K, width=1)
    d.rectangle([x - 4, 84, x + 4, 188], fill=K)  # shaft
    for yy in range(94, 188, 12):
        d.line([x - 4, yy, x + 4, yy + 5], fill=WH)
    d.polygon([(x - 6, 188), (x + 6, 188), (x, 198)], fill=K)
    for sg in (-1, 1):  # curved side prongs, each ending in a spear point
        pts = []
        for i in range(0, 31):
            t = i / 30
            pts.append((x + sg * 46 * math.sin(t * math.pi / 2), 82 - 40 * (1 - math.cos(t * math.pi / 2)) * 0.9 - 14 * t))
        d.line(pts, fill=K, width=7)
        tx, ty = pts[-1]
        d.polygon([(tx, ty - 26), (tx + 9, ty - 2), (tx - 9, ty - 2)], fill=K)
        d.polygon([(tx, ty - 16), (tx + 3, ty - 5), (tx - 3, ty - 5)], fill=WH)
    d.polygon([(x, 14), (x + 12, 40), (x + 10, 66), (x + 6, 78), (x - 6, 78), (x - 10, 66), (x - 12, 40)], fill=K)  # centre blade
    d.polygon([(x, 28), (x + 4, 42), (x + 3, 60), (x - 3, 60), (x - 4, 42)], fill=WH)
    d.rectangle([x - 14, 78, x + 14, 88], fill=K)
    d.rectangle([x - 12, 82, x + 12, 84], fill=WH)
    # damru: an hourglass drum with a skin at each end, hung from the shaft by a cord, with two knotted beads
    dc = (x + 68, 122)
    a = math.radians(-20)
    def r(px, py):
        return rot((dc[0] + px, dc[1] + py), a, dc)
    L, ww, wn = 42, 24, 6
    d.line([r(0, -wn), (x + 4, 98)], fill=K, width=2)
    d.rectangle([x - 6, 94, x + 6, 100], fill=K)
    d.polygon([r(-L, -ww), r(-5, -wn), r(5, -wn), r(L, -ww), r(L, ww), r(5, wn), r(-5, wn), r(-L, ww)], fill=WH)
    d.line([r(-L, -ww), r(-5, -wn), r(5, -wn), r(L, -ww), r(L, ww), r(5, wn), r(-5, wn), r(-L, ww), r(-L, -ww)], fill=K, width=3)
    for e in (-L, L):  # the two drum skins (ellipses turned with the drum)
        d.polygon([r(e + 5 * math.cos(q), ww * math.sin(q)) for q in [i * math.pi / 12 for i in range(24)]], fill=WH, outline=K)
    for k in (-1, 1):  # two lacing cords along the body
        d.line([r(k * (L - 6), -ww + 6), r(0, -wn + 1)], fill=K)
        d.line([r(k * (L - 6), ww - 6), r(0, wn - 1)], fill=K)
    d.line([r(-4, -wn), r(-4, wn)], fill=K, width=2)
    d.line([r(4, -wn), r(4, wn)], fill=K, width=2)
    for sgn in (-1, 1):
        c_ = r(0, wn)
        end = (c_[0] + sgn * 14, c_[1] + 28)
        d.line([c_, end], fill=K, width=2)
        circle(d, (end[0], end[1] + 3), 4, fill=K)
    d.arc([x - 30, 178, x + 30, 198], 0, 180, fill=K)
    for sx, sy in ((50, 40), (60, 150), (W - 50, 160)):
        sparkle(d, sx, sy, 6, ink=WH if sy < 60 else K)
    frame(g, d)
    return g


def feather():
    g, d = new()
    rng = random.Random(71)
    sky(g, 0.5, 0.05)
    stars(g, d, rng, 70, (10, 10, W - 11, H - 11), ink=WH)
    fc = (CX - 50, 100)
    clear_disc(g, fc, 90)
    circle(d, fc, 90, outline=K, width=1)
    def quill(t):  # t 0..1 from the base to the eye: a gentle S curve
        return (fc[0] - 6 + 14 * math.sin(t * 3.0), 188 - t * 140)
    eye_t = 0.80
    eye_c = quill(eye_t)
    def env(t):  # half width of the feather at t
        if t < 0.30:
            return 4 + 30 * t
        if t < eye_t:
            return 13 + 30 * (t - 0.30) / (eye_t - 0.30)
        return 43 * max(0.0, 1 - ((t - eye_t) / 0.24) ** 2) ** 0.5
    for i in range(6, 122, 2):
        t = i / 130
        if t > eye_t + 0.23:
            break
        p, q = quill(t), quill(t + 0.01)
        dx, dy = q[0] - p[0], q[1] - p[1]
        ln = math.hypot(dx, dy) or 1
        nx, ny = -dy / ln, dx / ln
        w = env(t)
        for sg in (-1, 1):
            tip = (p[0] + sg * nx * w - dx / ln * w * 0.5, p[1] + sg * ny * w - dy / ln * w * 0.5)
            d.line([p, tip], fill=K)
    # the eye on a clear patch with layered rings
    ellipse(d, eye_c, 30, 36, fill=WH, outline=K, width=3)
    ellipse(d, eye_c, 24, 29, fill=K)
    ellipse(d, eye_c, 18, 22, fill=WH)
    ellipse(d, eye_c, 12, 15, fill=K)
    ellipse(d, (eye_c[0] - 2, eye_c[1] - 3), 4, 5, fill=WH)
    pts = [quill(i / 60) for i in range(0, 52)]
    d.line(pts, fill=K, width=3)
    # the bansuri: a long thin flute across the lower right, with finger holes, binding rings and a tassel
    a = math.radians(-24)
    c = (CX + 80, 134)
    L, hw = 168, 7
    def f(p):
        return rot((c[0] + p[0], c[1] + p[1]), a, c)
    d.polygon([f((-L / 2, -hw)), f((L / 2, -hw)), f((L / 2, hw)), f((-L / 2, hw))], fill=WH)
    d.line([f((-L / 2, -hw)), f((L / 2, -hw)), f((L / 2, hw)), f((-L / 2, hw)), f((-L / 2, -hw))], fill=K, width=3)
    for i in range(6):
        hx = -L / 2 + 52 + i * 15 + (10 if i > 2 else 0)
        ellipse(d, f((hx, 0)), 3, 3, fill=K)
    for hx in (-L / 2 + 14, -L / 2 + 30, L / 2 - 6):
        d.line([f((hx, -hw)), f((hx, hw))], fill=K, width=3)
    tp = f((L / 2, 0))
    d.line([tp, (tp[0] + 8, tp[1] + 16), (tp[0] + 4, tp[1] + 30)], fill=K, width=2)
    d.polygon(lens((tp[0] + 4, tp[1] + 28), (tp[0] + 2, tp[1] + 50), 5, side=0), fill=K)
    for nx, ny in ((CX + 150, 56), (CX + 110, 38), (CX + 170, 88)):
        circle(d, (nx, ny), 4, fill=K)
        d.line([nx + 4, ny, nx + 4, ny - 16], fill=K, width=2)
        d.line([nx + 4, ny - 16, nx + 11, ny - 11], fill=K, width=2)
    frame(g, d)
    return g


def veena():
    g, d = new()
    rng = random.Random(81)
    sky(g, 0.55, 0.06)
    stars(g, d, rng, 80, (10, 10, W - 11, H - 11), ink=WH)
    S = 0.80
    c = (CX + 4, 104)
    clear_disc(g, (CX, 100), 92)
    circle(d, (CX, 100), 92, outline=K, width=1)
    a = math.radians(-24)
    def f(p):
        return rot((c[0] + p[0] * S, c[1] + p[1] * S), a, c)
    d.polygon([f((-80, -9)), f((130, -7)), f((130, 7)), f((-80, 9))], fill=WH)
    d.line([f((-80, -9)), f((130, -7)), f((130, 7)), f((-80, 9)), f((-80, -9))], fill=K, width=3)
    for i in range(14):
        x = -52 + i * 12
        d.line([f((x, -11)), f((x, 11))], fill=K, width=2)
    for yy in (-3, -1, 1, 3):
        d.line([f((-130, yy)), f((124, yy))], fill=K)
    gc = f((-112, 4))
    clear_disc(g, gc, 44)
    ellipse(d, gc, 40, 40, fill=WH, outline=K, width=3)
    ellipse(d, gc, 33, 33, outline=K, width=1)
    for k in range(10):
        ang = k * math.pi * 2 / 10
        circle(d, (gc[0] + 26 * math.cos(ang), gc[1] + 26 * math.sin(ang)), 2, fill=K)
    for k in range(8):
        ang = k * math.pi / 4
        d.polygon(lens(gc, (gc[0] + 17 * math.cos(ang), gc[1] + 17 * math.sin(ang)), 4, side=0), fill=WH, outline=K)
    circle(d, gc, 3, fill=K)
    d.line([f((-132, -10)), f((-132, 10))], fill=K, width=4)
    tc = f((86, 24))
    ellipse(d, tc, 20, 20, fill=WH, outline=K, width=3)
    ellipse(d, tc, 11, 11, outline=K)
    d.line([f((80, 8)), f((86, 2))], fill=K, width=3)
    d.polygon([f((124, -12)), f((152, -14)), f((156, 14)), f((124, 12))], fill=K)
    for i in range(3):
        px, py = f((132 + i * 8, -18))
        d.ellipse([px - 2, py - 2, px + 2, py + 2], fill=K)
    sc = f((163, -24))
    spiral = []
    for i in range(0, 90):
        t = i / 9.0
        r_ = 12 - t * 1.1
        if r_ < 1:
            break
        spiral.append((sc[0] + r_ * math.cos(t * 1.1 + 2.2), sc[1] + r_ * math.sin(t * 1.1 + 2.2)))
    d.line(spiral, fill=K, width=3)
    d.line([f((152, -8)), f((158, -16)), spiral[0]], fill=K, width=3)
    for i in range(-3, 4):  # a ring of lotus petals under the big gourd
        x = gc[0] + i * 14
        d.polygon(lens((x, 178), (x, 190 - abs(i) * 2), 6, side=0), fill=WH, outline=K)
    for nx, ny in ((60, 40), (W - 60, 160), (86, 150), (W - 100, 40)):
        circle(d, (nx, ny), 4, fill=K)
        d.line([nx + 4, ny, nx + 4, ny - 16], fill=K, width=2)
        d.line([nx + 4, ny - 16, nx + 11, ny - 11], fill=K, width=2)
    frame(g, d)
    return g


SCENES = [("om", om), ("lotus", lotus), ("diya", diya), ("kalash", kalash), ("shankha", shankha), ("trishul", trishul), ("feather", feather), ("veena", veena)]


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
        files[ART / f"shloka_{name}.png"] = bits
        sheet.paste(bits, ((i % 2) * (W + 12), (i // 2) * (H + 4)))
    files[ART / "shloka_sheet.png"] = sheet
    lines = [
        "// GENERATED by scripts/gen_shloka_art.py. Do not edit. Original 1-bit symbol scenes for the Shloka of the day lock page,",
        f"// {W}x{H}, .sbm bytes (parse with gfx::sbm_parse). Const data: flash, not DRAM.",
        '#include "gfx/shloka_art.h"',
        "",
        "namespace gfx {",
        "namespace {",
    ]
    for name, blob in blobs:
        lines.append(f"const uint8_t kShloka_{name}[] = {{")
        for i in range(0, len(blob), 16):
            lines.append("    " + ", ".join(f"0x{b:02X}" for b in blob[i:i + 16]) + ",")
        lines.append("};")
    lines += ["}  // namespace", "", f"const int SHLOKA_SCENES = {len(blobs)};", "const ShlokaScene SHLOKA_ART[] = {"]
    lines += [f'    {{"{n}", kShloka_{n}, sizeof kShloka_{n}}},' for n, _ in blobs]
    lines += ["};", "", "}  // namespace gfx", ""]
    return "\n".join(lines), [(ART / f"shloka_{n}.sbm", b) for n, b in blobs], files


if __name__ == "__main__":
    cpp, sbms, pngs = build()
    if "--check" in sys.argv:
        ok = CPP.exists() and CPP.read_text() == cpp and all(p.exists() and p.read_bytes() == b for p, b in sbms)
        sys.exit(0 if ok else "shloka art is not current")
    ART.mkdir(parents=True, exist_ok=True)
    CPP.write_text(cpp)
    for p, b in sbms:
        p.write_bytes(b)
    for p, im in pngs.items():
        im.save(p)
    print(f"wrote {CPP} ({len(sbms)} scenes, {sum(len(b) for _, b in sbms)} bytes)")
