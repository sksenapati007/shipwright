#!/usr/bin/env python3
"""Generates the Shipwright lock/sleep screen art: a 400x380 1-bit tall ship (original, drawn procedurally).

Outputs (deterministic):
  firmware/assets/art/lock_ship.sbm   "SBM1", u16le w, u16le h, packed rows MSB first, bit set = white
  firmware/assets/art/lock_ship.png   preview
  firmware/src/gfx/lock_art.cpp       committed byte array (the firmware build needs no Python)
Run: source .venv/bin/activate && python scripts/gen_lock_art.py   (--check verifies the committed files are current)
"""
import math
import random
import struct
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
W, H = 400, 380

BAYER4 = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def lerp(a, b, t):
    return a + (b - a) * t


def curve(p0, p1, bulge, n=24):
    """Points from p0 to p1 bowed sideways by `bulge` px at the middle (positive = right/down of travel)."""
    (x0, y0), (x1, y1) = p0, p1
    dx, dy = x1 - x0, y1 - y0
    ln = math.hypot(dx, dy) or 1
    nx, ny = -dy / ln, dx / ln
    pts = []
    for i in range(n + 1):
        t = i / n
        b = bulge * 4 * t * (1 - t)
        pts.append((x0 + dx * t + nx * b, y0 + dy * t + ny * b))
    return pts


def build():
    g = Image.new("L", (W, H), 255)
    d = ImageDraw.Draw(g)
    K, WH = 0, 255

    # ---- sky: soft sun disc with dithered halo, thin clouds ----
    sun = (318, 92)
    for y in range(0, 250):
        for x in range(W):
            r = math.hypot(x - sun[0], y - sun[1])
            if 30 < r < 78:
                v = 255 - int(20 * (1 - (r - 30) / 48))
                g.putpixel((x, y), v)
    d.ellipse([sun[0] - 30, sun[1] - 30, sun[0] + 30, sun[1] + 30], outline=K, width=2)
    d.ellipse([sun[0] - 23, sun[1] - 23, sun[0] + 23, sun[1] + 23], outline=K, width=1)
    for (cx, cy, ln) in [(60, 70, 70), (95, 84, 46), (26, 120, 40), (330, 168, 50)]:
        d.line([cx, cy, cx + ln, cy], fill=K, width=1)
        d.line([cx + 12, cy + 5, cx + ln - 6, cy + 5], fill=K, width=1)

    # ---- sea: clean white water, horizon, sparse crisp wave strokes ----
    hor = 238
    d.line([0, hor, W, hor], fill=K, width=1)
    rng = random.Random(11)
    wl = 312  # waterline at mid-ship
    y = hor + 8
    while y < H - 2:
        t = (y - hor) / (H - hor)
        x = rng.randint(0, 40)
        while x < W:
            prox = math.exp(-(((x - 215) / 170.0) ** 2)) * math.exp(-(((y - wl) / 48.0) ** 2))
            gap = lerp(120, 44, t) / (1 + 2.2 * prox)
            ln = lerp(9, 34, t) * (0.7 + 0.6 * rng.random())
            amp = 1.5 + 3.5 * t
            w = 1 if t < 0.3 else 2
            d.line([(x + i * ln / 12, y - amp * math.sin(math.pi * i / 12)) for i in range(13)], fill=K, width=w)
            if t > 0.25 and rng.random() < 0.5:  # smaller trailing crest
                x2 = x + ln + 3
                d.line([(x2 + i * ln * 0.5 / 8, y - amp * 0.55 * math.sin(math.pi * i / 8)) for i in range(9)], fill=K, width=w)
            x += ln + gap * (0.6 + 0.8 * rng.random())
        y += 6 + 9 * t
    # distant sails
    for (bx, s) in [(70, 1.0), (150, 0.7)]:
        d.polygon([(bx, hor - 1), (bx, hor - 16 * s), (bx + 8 * s, hor - 1)], fill=WH, outline=K)
        d.line([bx - 4, hor, bx + 10 * s, hor], fill=K)

    # ---- ship ----
    # hull: sheer line rising to bow and stern, curved bilge, raked bow, rounded stern, raised quarterdeck
    def sheer(x):
        t = (x - 74) / 294.0
        return 280 - 18 * (1 - t) ** 2 - 30 * t ** 3

    def top_y(x):
        return sheer(x) - 11 * min(1.0, max(0.0, (138 - x) / 14.0))

    def keel(x):
        t = (x - 86) / 266.0
        u = abs(2 * t - 1)
        return 324 - (24 * u ** 2.4 if t < 0.5 else 32 * u ** 1.8)

    hull_y = top_y
    bow_top, bow_keel = (378, 246), (352, keel(352))
    hull = [(x, top_y(x)) for x in range(72, 374, 2)] + [bow_top]
    hull += curve(bow_top, bow_keel, -5, 14)[1:]
    hull += [(x, keel(x)) for x in range(350, 86, -2)]
    hull += curve((86, keel(86)), (72, top_y(72)), -5, 12)
    # soft shadow of the hull on the water (very light dither)
    for x in range(92, 352):
        for yy in range(int(keel(x)) - 2, int(keel(x)) + 5):
            if g.getpixel((x, yy)) == 255:
                g.putpixel((x, yy), 214)
    d.polygon(hull, fill=WH)
    # dark lower hull below the lower wale, solid black
    m_hull = Image.new("L", (W, H), 0)
    ImageDraw.Draw(m_hull).polygon(hull, fill=255)
    m_low = Image.new("L", (W, H), 0)
    ImageDraw.Draw(m_low).polygon([(x, sheer(x) + 28) for x in range(60, 392, 4)] + [(392, 400), (60, 400)], fill=255)
    g.paste(K, mask=ImageChops.multiply(m_hull, m_low))
    # a white bilge highlight following the curve
    d.line(hull + [hull[0]], fill=K, width=2)
    # wale stripes and gun ports (follow the sheer)
    d.line([(x, sheer(x) + 12) for x in range(78, 366, 4)], fill=K, width=2)
    d.line([(x, sheer(x) + 28) for x in range(80, 358, 4)], fill=K, width=1)
    for x in range(146, 342, 21):
        y = sheer(x) + 20
        d.rectangle([x, y - 3, x + 8, y + 3], fill=K)
        d.line([x + 1, y - 6, x + 7, y - 6], fill=K)
    # quarterdeck: stern windows set into the hull, rail on top
    for wx in (82, 92, 102, 112):
        wy = top_y(wx) + 8
        d.rectangle([wx, wy, wx + 5, wy + 9], fill=K)
    d.line([(x, top_y(x) + 5) for x in range(74, 140, 3)], fill=K, width=1)
    # bulwark rail uprights along the waist
    for x in range(146, 346, 10):
        yy = sheer(x)
        d.line([x, yy, x, yy - 6], fill=K)
    d.line([(x, sheer(x) - 6) for x in range(140, 368, 6)], fill=K, width=1)
    # bowsprit: one clear spar rising from the stem
    bs0, bs1 = (360, 256), (396, 232)
    d.line([bs0, bs1], fill=K, width=3)
    d.line([(356, 258), (366, 258)], fill=K, width=1)

    deck = lambda x: hull_y(x) - 7
    masts = [(122, 62), (206, 30), (290, 66)]  # x, top y
    # ---- sails (drawn before masts so the masts overlay) ----
    def square_sail(cx, ytop, ybot, wtop, wbot, billow):
        L1, R1 = (cx - wtop / 2, ytop), (cx + wtop / 2, ytop)
        L2, R2 = (cx - wbot / 2, ybot), (cx + wbot / 2, ybot)
        bottom = curve(R2, L2, -billow, 20)
        poly = [L1, R1] + curve(R1, R2, billow * 0.4, 8)[1:] + bottom[1:] + curve(L2, L1, billow * 0.4, 8)[1:-1]
        d.polygon(poly, fill=WH)
        # shading: dithered right half (shadow side)
        shade = Image.new("L", (W, H), 0)
        sd = ImageDraw.Draw(shade)
        sd.polygon(poly, fill=255)
        sh = [(cx + wtop * 0.12, ytop), R1] + curve(R1, R2, billow * 0.4, 8)[1:] + curve(R2, (cx + wbot * 0.12, ybot), -billow * 0.5, 10)[1:]
        shd = Image.new("L", (W, H), 0)
        ImageDraw.Draw(shd).polygon(sh, fill=255)
        for y in range(int(ytop) - 2, int(ybot) + 8):
            for x in range(int(cx - wbot), int(cx + wbot) + 2):
                if 0 <= x < W and 0 <= y < H and shade.getpixel((x, y)) and shd.getpixel((x, y)):
                    t = (x - cx) / max(wtop, wbot)
                    g.putpixel((x, y), int(lerp(232, 185, min(1, max(0, t * 2.2)))))
        d.line(poly + [poly[0]], fill=K, width=2)
        # seams (cloth panels) and reef bands
        for k in range(1, 3):
            yy = lerp(ytop, ybot, k / 3)
            half = lerp(wtop, wbot, k / 3) / 2
            d.line(curve((cx - half, yy), (cx + half, yy), billow * 0.3, 12), fill=K, width=1)
        d.line([cx, ytop, cx, ybot - 2], fill=K, width=1)
        # yard
        d.line([cx - wtop / 2 - 6, ytop, cx + wtop / 2 + 6, ytop], fill=K, width=3)

    for (mx, top) in masts:
        s = 1.0
        # course, topsail, topgallant, royal (narrowing upward)
        y_course_bot = deck(mx) - 24
        sections = []
        total = y_course_bot - (top + 16)
        h_c, h_t, h_g, h_r = total * 0.40, total * 0.31, total * 0.20, total * 0.09
        yb = y_course_bot
        widths = [(78, 70), (66, 58), (50, 44), (34, 30)]
        hs = [h_c, h_t, h_g, h_r]
        yt = yb
        bb = [9, 8, 6, 4]
        for i in range(4):
            ytp = yt - hs[i] + 3
            wt, wb = widths[i][1] * s, widths[i][0] * s
            # sail topped narrower than its bottom edge
            square_sail(mx, ytp, yt, wt * 0.92, wb, bb[i])
            yt = ytp - 3
    # masts
    for (mx, top) in masts:
        d.line([mx, top, mx, deck(mx) + 4], fill=K, width=4)
        d.line([mx - 5, top + 8, mx + 5, top + 8], fill=K, width=2)
        # crow's nest
        ny = (top + deck(mx)) // 2 + 20
        d.rectangle([mx - 8, ny - 14, mx + 8, ny - 10], fill=WH, outline=K)
        # pennant
        d.line([mx, top, mx, top - 8], fill=K, width=1)
        flag = [(mx, top - 8), (mx + 26, top - 4), (mx, top - 0)]
        pts = [(mx + (i / 12) * 28, top - 6 + 2.2 * math.sin(i / 12 * 6.28)) for i in range(13)]
        d.polygon([(mx, top - 8)] + pts + [(mx, top - 1)], fill=K)
    # spanker (gaff sail) aft of mizzen... mast 3 is mizzen: draw gaff to the stern
    mx = masts[0][0]
    # fore: three jibs set on stays running from the foremast to the single bowsprit
    fm = masts[2][0]
    def bsp(s):
        return (bs0[0] + (bs1[0] - bs0[0]) * s, bs0[1] + (bs1[1] - bs0[1]) * s)
    for i, (hy, s) in enumerate([(masts[2][1] + 24, 1.0), (masts[2][1] + 62, 0.66), (masts[2][1] + 98, 0.34)]):
        head = (fm + 4, hy)
        tack = bsp(s)
        clew = (tack[0] - 26 + 6 * i, tack[1] + 10 - 3 * i)
        poly = [head] + curve(head, tack, 0, 2)[1:] + curve(tack, clew, 3, 6)[1:] + curve(clew, head, -2, 10)[1:-1]
        d.polygon(poly, fill=WH)
        d.line(poly + [poly[0]], fill=K, width=2)
    # spanker aft of the rear mast
    rm = masts[0][0]
    sp = [(rm - 5, 128), (rm - 5, deck(rm) - 12)] + curve((rm - 5, deck(rm) - 12), (rm - 60, deck(rm) - 10), 4, 10)[1:]
    sp += curve((rm - 60, deck(rm) - 10), (rm - 36, 140), 6, 10)[1:]
    d.polygon(sp, fill=WH)
    d.line(sp + [sp[0]], fill=K, width=2)
    d.line([rm - 5, 128, rm - 36, 140], fill=K, width=3)
    d.line([rm - 5, 176, rm - 48, deck(rm) - 40], fill=K, width=1)
    d.line([rm - 5, 218, rm - 54, deck(rm) - 25], fill=K, width=1)
    # ---- rigging: shrouds, stays, bowsprit stay ----
    for (mx, top) in masts:
        ny = (top + deck(mx)) // 2 + 20
        for off in (-30, -20, 20, 30):
            xa = mx + off * 0.9
            d.line([mx + (3 if off > 0 else -3), ny - 12, xa, deck(mx) - 7], fill=K, width=1)
        # ratlines
        for k in range(1, 6):
            yy = lerp(ny - 12, deck(mx) - 7, k / 6.5)
            fl = (yy - (ny - 12)) / (deck(mx) - 7 - (ny - 12))
            d.line([mx - 3 - 27 * fl, yy, mx - 3, yy], fill=K, width=1)
            d.line([mx + 3, yy, mx + 3 + 27 * fl, yy], fill=K, width=1)
    for a, b in zip(masts, masts[1:]):
        d.line(curve((a[0], a[1] + 14), (b[0], b[1] + 14), 5, 20), fill=K, width=1)
    d.line([masts[2][0], masts[2][1] + 6, 396, 232], fill=K, width=1)
    d.line([masts[0][0], masts[0][1] + 4, 73, 241], fill=K, width=1)
    d.line([73, 251, 73, 240], fill=K, width=2)
    d.rectangle([69, 233, 77, 240], fill=WH, outline=K)
    # ---- bow wave, wake and foam: crisp strokes only ----
    for k, (cx, cy, r) in enumerate([(356, wl - 2, 14), (338, wl + 6, 18), (316, wl + 12, 22)]):
        d.arc([cx - r, cy - r // 2, cx + r, cy + r // 2], 180, 360, fill=K, width=2)
    for k in range(6):  # wake streaks trailing aft
        yy = wl + 4 + k * 6
        x1 = 90 - k * 4
        d.line([x1 - 50 - k * 8, yy + 1, x1, yy], fill=K, width=1 if k > 1 else 2)
    # waterline: white foam band cutting across the hull, black wave line under it
    d.line([(x, wl + 4 + 2.5 * math.sin(x / 11.0)) for x in range(90, 350, 3)], fill=WH, width=4)
    d.line([(x, wl + 7 + 2.5 * math.sin(x / 11.0)) for x in range(90, 350, 3)], fill=K, width=2)
    for row, yy in enumerate((wl + 16, wl + 26)):
        xs = 100 + row * 31
        while xs < 340:
            d.arc([xs, yy - 4, xs + 22, yy + 4], 180, 360, fill=K, width=2)
            xs += 62
    # gulls
    for (gx, gy, s) in [(248, 120, 14), (284, 140, 10), (36, 190, 12), (352, 205, 9), (160, 22, 11)]:
        d.line(curve((gx - s, gy + 3), (gx, gy), -4, 8) + curve((gx, gy), (gx + s, gy + 3), -4, 8), fill=K, width=2)
    return g


def dither(g):
    out = Image.new("1", (W, H), 1)
    px, src = out.load(), g.load()
    for y in range(H):
        for x in range(W):
            v = src[x, y]
            if v <= 8:
                b = 0
            elif v >= 247:
                b = 1
            else:
                b = 1 if (v + 1) / 256 * 16 > BAYER4[y & 3][x & 3] + 0.5 else 0
            px[x, y] = 255 if b else 0
    return out


def to_sbm(img):
    stride = (W + 7) // 8
    rows = bytearray()
    px = img.load()
    for y in range(H):
        for bx in range(stride):
            byte = 0
            for k in range(8):
                x = bx * 8 + k
                bit = 1 if (x >= W or px[x, y]) else 0  # pad right edge white
                byte |= bit << (7 - k)
            rows.append(byte)
    return b"SBM1" + struct.pack("<HH", W, H) + bytes(rows)


def to_cpp(sbm):
    lines = []
    for i in range(0, len(sbm), 16):
        lines.append("    " + ", ".join("0x%02X" % b for b in sbm[i:i + 16]) + ",")
    return (
        "// GENERATED by scripts/gen_lock_art.py. Do not edit. Original 1-bit tall-ship art, 400x380, .sbm bytes.\n"
        '#include "gfx/lock_art.h"\n\nnamespace gfx {\n\n'
        "const uint8_t LOCK_ART_SBM[] = {\n" + "\n".join(lines) + "\n};\n"
        "const size_t LOCK_ART_SBM_LEN = sizeof LOCK_ART_SBM;\n\n}  // namespace gfx\n"
    )


def main():
    img = dither(build())
    sbm = to_sbm(img)
    outs = {
        ROOT / "firmware/assets/art/lock_ship.sbm": sbm,
        ROOT / "firmware/src/gfx/lock_art.cpp": to_cpp(sbm).encode(),
    }
    if "--check" in sys.argv:
        bad = [str(p) for p, b in outs.items() if not p.exists() or p.read_bytes() != b]
        if bad:
            print("stale:", *bad)
            return 1
        return 0
    for p, b in outs.items():
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b)
    img.save(ROOT / "firmware/assets/art/lock_ship.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
