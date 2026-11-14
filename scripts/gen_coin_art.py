#!/usr/bin/env python3
"""Generates the Coin ship art: an ORIGINAL 1-bit pixel-art coin, drawn procedurally (no photo, no tracing).

The design follows the public-domain description of the 1900 British India quarter-anna piece:
  HEADS  crowned bust of Queen Victoria facing left, legend VICTORIA EMPRESS round the rim, beaded border.
  TAILS  "1/4" "ANNA" "INDIA" "1900" in the centre inside a laurel wreath, beaded border.
plus three edge-on spin frames (squashed heads, edge, squashed tails).

Outputs (deterministic), all under dock/art/ (dock/ships/art is a symlink to it: drydock looks for art next to the ship,
the device keeps ship art in /ships/art):
  coin_heads.sbm coin_tails.sbm coin_spin1.sbm coin_spin2.sbm coin_spin3.sbm
      "SBM1", u16le w, u16le h, packed rows MSB first, bit set = white
  preview/*.png   1-bit previews (committed so the art is reviewable)
Lettering uses Noto Serif Bold from firmware/assets/fonts (SIL OFL).
Run: source .venv/bin/activate && python scripts/gen_coin_art.py   (--check verifies the committed files are current)
"""
import math
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "dock" / "art"
FONT = ROOT / "firmware" / "assets" / "fonts" / "subset" / "NotoSerif-Bold.ttf"
N = 300  # coin canvas, px
S = 4  # supersampling
C = N / 2.0
INK, PAPER = 0, 255


class Canvas:
    """Supersampled drawing surface; coordinates are in coin pixels (0..300)."""

    def __init__(self, size=N):
        self.size = size
        self.im = Image.new("L", (size * S, size * S), PAPER)
        self.d = ImageDraw.Draw(self.im)
        self.k, self.dx, self.dy = 1.0, 0.0, 0.0  # drawing transform about the coin centre (see transform())

    def transform(self, k=1.0, dx=0.0, dy=0.0):
        self.k, self.dx, self.dy = k, dx, dy

    def p(self, pts):
        return [((C + (x - C) * self.k + self.dx) * S, (C + (y - C) * self.k + self.dy) * S) for x, y in pts]

    def _c(self, cx, cy, r):
        (x, y), = self.p([(cx, cy)])
        return x, y, r * self.k * S

    def poly(self, pts, fill=None, outline=None, w=1.6):
        pts = self.p(pts)
        if fill is not None:
            self.d.polygon(pts, fill=fill)
        if outline is not None:
            self.d.line(pts + [pts[0]], fill=outline, width=max(1, int(w * S)), joint="curve")
            for x, y in pts:
                r = w * S / 2
                self.d.ellipse([x - r, y - r, x + r, y + r], fill=outline)

    def line(self, pts, w=1.6, fill=INK):
        pts = self.p(pts)
        self.d.line(pts, fill=fill, width=int(w * S), joint="curve")
        r = w * S / 2
        for x, y in (pts[0], pts[-1]):
            self.d.ellipse([x - r, y - r, x + r, y + r], fill=fill)

    def disc(self, cx, cy, r, fill=INK, outline=None, w=1.4):
        x, y, r = self._c(cx, cy, r)
        self.d.ellipse([x - r, y - r, x + r, y + r], fill=fill, outline=outline, width=int(w * S))

    def ring(self, cx, cy, r, w=1.6, fill=INK):
        x, y, r = self._c(cx, cy, r)
        self.d.ellipse([x - r, y - r, x + r, y + r], outline=fill, width=int(w * S))

    def ellipse(self, cx, cy, rx, ry, fill=INK, outline=None, w=1.4):
        x, y, rx = self._c(cx, cy, rx)
        ry *= self.k * S
        self.d.ellipse([x - rx, y - ry, x + rx, y + ry], fill=fill, outline=outline, width=int(w * S))

    def final(self):
        """Downsample and threshold to pure 1-bit (mode 'L' with only 0 and 255)."""
        small = self.im.resize((self.size, self.size), Image.LANCZOS)
        return small.point(lambda v: 255 if v >= 140 else 0)


def font(px):
    return ImageFont.truetype(str(FONT), int(px * S), layout_engine=ImageFont.Layout.BASIC)


def bez(p0, p1, p2, n=18):
    return [((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t * t * p2[0],
             (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t * t * p2[1])
            for t in (i / n for i in range(n + 1))]


def smooth(pts, n=10):
    """Catmull-Rom through pts (open)."""
    out = []
    P = [pts[0]] + list(pts) + [pts[-1]]
    for i in range(1, len(P) - 2):
        p0, p1, p2, p3 = P[i - 1], P[i], P[i + 1], P[i + 2]
        for k in range(n):
            t = k / n
            t2, t3 = t * t, t * t * t
            out.append(tuple(0.5 * ((2 * p1[j]) + (-p0[j] + p2[j]) * t + (2 * p0[j] - 5 * p1[j] + 4 * p2[j] - p3[j]) * t2
                                    + (-p0[j] + 3 * p1[j] - 3 * p2[j] + p3[j]) * t3) for j in (0, 1)))
    out.append(pts[-1])
    return out


def pol(r, deg_from_top):
    a = math.radians(deg_from_top)
    return (C + r * math.sin(a), C - r * math.cos(a))


def arc_text(cv, text, r, center_deg, step_deg, px, outward=True):
    """Upright-to-the-centre letters along a circle; `center_deg` measured clockwise from the top."""
    f = font(px)
    n = len(text)
    for i, ch in enumerate(text):
        if ch == " ":
            continue
        a = center_deg + (i - (n - 1) / 2.0) * step_deg
        bb = f.getbbox(ch)
        gw, gh = bb[2] - bb[0], bb[3] - bb[1]
        pad = 6 * S
        tile = Image.new("L", (gw + 2 * pad, gh + 2 * pad), 0)
        ImageDraw.Draw(tile).text((pad - bb[0], pad - bb[1]), ch, font=f, fill=255)
        tile = tile.rotate(-a, resample=Image.BICUBIC, expand=True)
        # centre of the glyph sits at radius r; the glyph is `gh` tall radially
        cx, cy = pol(r + (gh / S) / 2.0 * 0, a)
        cv.im.paste(INK, (int(cx * S - tile.width / 2), int(cy * S - tile.height / 2)), tile)


def beaded_border(cv):
    cv.ring(C, C, 147.5, w=2.2)
    for i in range(60):
        x, y = pol(140.5, i * 6.0)
        cv.disc(x, y, 3.1)
    cv.ring(C, C, 132.5, w=1.6)


def flat_text(cv, text, cx, cy, px, tracking=0.0):
    f = font(px)
    # per-letter placement so tracking is exact
    widths = [f.getlength(ch) / S for ch in text]
    total = sum(widths) + tracking * (len(text) - 1)
    x = cx - total / 2.0
    bb = f.getbbox("H")
    cap_h = (bb[3] - bb[1]) / S
    for ch, w in zip(text, widths):
        cv.d.text((x * S, (cy - cap_h / 2.0) * S - bb[1]), ch, font=f, fill=INK)
        x += w + tracking


# ------------------------------------------------------------------ heads


def crown(cv):
    # arches and cap (black, with white highlights), band with jewels, fleurons on top of the band
    base_l, base_r = (113, 70), (167, 74)
    cv.poly([(116, 66), (141, 52), (164, 70)], fill=INK)
    cv.line(bez((114, 64), (118, 42), (141, 40)), w=2.4)
    cv.line(bez((166, 68), (164, 44), (141, 40)), w=2.4)
    cv.line(bez((128, 66), (132, 52), (141, 46)), w=1.6, fill=PAPER)
    cv.line(bez((154, 68), (150, 52), (141, 46)), w=1.6, fill=PAPER)
    cv.disc(141, 39, 3.6)
    cv.line([(141, 36), (141, 24)], w=2.6)
    cv.line([(136, 29), (146, 29)], w=2.6)
    for x, y in [(121, 63), (141, 61), (161, 64)]:
        cv.poly([(x - 4.5, y + 3), (x, y - 6), (x + 4.5, y + 3)], fill=INK)
        cv.disc(x, y - 7, 1.8)
    cv.poly([base_l, (141, 66), base_r, (166, 79), (141, 76), (114, 75)], fill=PAPER, outline=INK, w=1.8)
    for x in (122, 132, 141, 150, 159):
        cv.disc(x, 72.3 + (x - 141) * 0.07, 1.5)


def bust(cv):
    # ---- veil behind the head and neck (hatched)
    veil = smooth([(160, 70), (182, 78), (194, 100), (198, 130), (202, 160), (214, 180)], 8)
    cv.poly(veil + [(176, 176), (168, 150), (170, 110)], fill=PAPER, outline=INK, w=1.7)
    for k in range(8):
        x0 = 168 + k * 4.2
        y0 = 86 + k * 3
        cv.line(bez((x0, y0), (x0 + 12 + k, y0 + 24), (x0 + 12 + k * 1.9, y0 + 78)), w=1.0)
    # ---- shoulders and drapery
    body = smooth([(122, 156), (100, 166), (88, 182), (82, 208), (92, 230), (118, 244), (150, 248), (186, 243),
                   (214, 228), (226, 204), (220, 180), (204, 166), (172, 156)], 8)
    cv.poly(body, fill=PAPER, outline=INK, w=2.0)
    # drapery folds
    for k in range(7):
        x0 = 104 + k * 9
        cv.line(bez((x0, 176 + k * 1.5), (x0 - 7 + k * 2, 206), (x0 - 2 + k * 3, 240 - abs(k - 3))), w=1.0)
    # sash across the chest
    cv.line(bez((178, 160), (160, 190), (118, 226)), w=5.0)
    cv.line(bez((184, 164), (166, 194), (124, 232)), w=1.2)
    # brooch on the shoulder
    cv.disc(108, 190, 6.2, fill=PAPER, outline=INK, w=1.6)
    cv.disc(108, 190, 2.2)
    # ---- neck
    neck = [(120, 134), (124, 160), (150, 170), (172, 158), (166, 126)]
    cv.poly(neck, fill=PAPER)
    cv.line([(124, 138), (124, 160)], w=1.8)
    cv.line([(166, 126), (172, 158)], w=1.8)
    # necklace: a string of beads
    for i in range(9):
        t = i / 8.0
        x, y = 124 + t * 48, 152 + 14 * math.sin(t * math.pi) + t * 4
        cv.disc(x, y, 2.4)
    cv.disc(148, 168, 3.6, fill=PAPER, outline=INK, w=1.2)
    # ---- head (face profile looks left)
    face = smooth([(118, 73), (113, 83), (112, 91), (111, 97), (104, 108), (108, 111), (107, 116), (110, 118),
                   (108, 121), (110, 126), (111, 132), (118, 138), (130, 140), (146, 136)], 7)
    back = smooth([(146, 136), (160, 128), (168, 112), (170, 92), (163, 76), (141, 69)], 7)
    cv.poly(face + back, fill=PAPER, outline=INK, w=1.9)
    # hair: a dark mass over the ear, swept back to a bun
    hair = smooth([(118, 74), (141, 69), (163, 76), (170, 92), (168, 112), (160, 122), (158, 106), (154, 92),
                   (144, 84), (132, 80), (121, 77), (118, 74)], 6)
    cv.poly(hair, fill=INK)
    cv.line(bez((126, 80), (146, 78), (160, 90)), w=1.1, fill=PAPER)
    cv.line(bez((130, 86), (150, 86), (162, 100)), w=1.1, fill=PAPER)
    cv.line(bez((140, 91), (152, 94), (160, 108)), w=1.1, fill=PAPER)
    cv.disc(166, 112, 12.5)
    cv.ring(166, 112, 8.0, w=1.0, fill=PAPER)
    cv.ring(166, 112, 3.6, w=1.0, fill=PAPER)
    # ear
    cv.ellipse(150, 105, 3.4, 5.6, fill=PAPER, outline=INK, w=1.4)
    # eye, brow, nostril, mouth
    cv.line([(113, 86), (122, 85)], w=1.8)
    cv.ellipse(118.5, 91, 2.3, 1.4, fill=INK)
    cv.disc(107.5, 111, 0.9)
    cv.line([(110, 120), (115, 119)], w=1.2)
    # cheek line
    cv.line(bez((124, 112), (128, 122), (126, 130)), w=0.9)


def heads():
    cv = Canvas()
    beaded_border(cv)
    # legend: VICTORIA EMPRESS across the top, small stars as separators at both ends
    arc_text(cv, "VICTORIA EMPRESS", 108, 0, 12.3, 23)
    for a in (-109, 109):
        x, y = pol(116, a)
        cv.disc(x, y, 2.4)
    cv.transform(0.86, 0, 20)  # the bust sits inside the legend ring
    bust(cv)
    crown(cv)
    cv.transform()
    return cv.final()


# ------------------------------------------------------------------ tails


def laurel(cv):
    """Two laurel branches from the bottom bow up both sides of the field, leaving a gap at the top."""
    for side in (-1, 1):
        # stem as an arc from the bottom (angle 180) up to about 40 degrees from the top
        r0 = 104
        angs = [180 - 8 + i * (-4.0) for i in range(0)]
        n = 11
        a_start, a_end = 174, 38
        pts = []
        for i in range(60):
            a = a_start + (a_end - a_start) * i / 59.0
            pts.append(pol(r0, side * a if side > 0 else -a))
        cv.line(pts, w=1.6)
        for i in range(n):
            a = a_start + (a_end - a_start) * (i + 0.5) / n
            ang = side * a
            for out in (1, -1):
                x, y = pol(r0 + out * 8.2, ang + side * 3.0)
                # leaf: an ellipse tilted along the branch tangent
                tang = math.radians(ang) + math.pi / 2  # tangent direction of travel around the circle
                size = 11.5 - i * 0.28
                tilt = tang + (0.5 if out > 0 else -0.5) * (1 if side > 0 else -1) * -1
                pts_leaf = []
                for t in range(0, 25):
                    u = t / 24.0
                    ax = size * (u - 0.5) * 2
                    ay = 4.0 * math.sin(u * math.pi)
                    for sgn in (1,):
                        pts_leaf.append((ax, sgn * ay))
                lower = [(ax, -ay) for ax, ay in reversed(pts_leaf)]
                shape = pts_leaf + lower
                rot = [(x + px_ * math.cos(tilt) - py_ * math.sin(tilt), y + px_ * math.sin(tilt) + py_ * math.cos(tilt))
                       for px_, py_ in shape]
                # nudge the leaf outward from the stem so its base touches the stem
                cv.poly(rot, fill=PAPER, outline=INK, w=1.2)
                mid = [(x + (-size) * math.cos(tilt), y + (-size) * math.sin(tilt)),
                       (x + size * math.cos(tilt), y + size * math.sin(tilt))]
                cv.line(mid, w=0.8)
    # bow at the bottom
    cv.disc(C, C + 105, 4.0, fill=PAPER, outline=INK, w=1.6)
    # a small star between the branch tips
    x, y = pol(104, 0)
    cv.disc(x, y, 3.2)
    cv.line([(x - 6, y), (x + 6, y)], w=1.2)
    cv.line([(x, y - 6), (x, y + 6)], w=1.2)


def tails():
    cv = Canvas()
    beaded_border(cv)
    laurel(cv)
    flat_text(cv, "1/4", C, 112, 62, tracking=1.0)
    flat_text(cv, "ANNA", C, 154, 28, tracking=3.0)
    cv.line([(C - 38, 172), (C + 38, 172)], w=1.4)
    cv.disc(C, 172, 2.6)
    flat_text(cv, "INDIA", C, 192, 20, tracking=4.0)
    flat_text(cv, "1900", C, 220, 24, tracking=3.0)
    return cv.final()


# ------------------------------------------------------------------ spin frames


def spin_frame(face, scale, thickness):
    """The coin turned about its vertical axis: `face` squashed to `scale` of its width, plus a black edge strip."""
    w = max(2, int(round(N * scale)))
    t = int(round(thickness))
    out = Image.new("L", (w + t, N), PAPER)
    d = ImageDraw.Draw(out)
    # coin body behind: a solid black ellipse shifted right = the rim seen at an angle
    d.ellipse([t, 0, t + w - 1, N - 1], fill=INK)
    sq = face.resize((w, N), Image.LANCZOS).point(lambda v: 255 if v >= 140 else 0)
    mask = Image.new("L", (w, N), 0)
    ImageDraw.Draw(mask).ellipse([0, 0, w - 1, N - 1], fill=255)
    out.paste(sq, (0, 0), mask)
    # reeded edge: thin white notches on the strip
    if t >= 6:
        for y in range(8, N - 8, 6):
            xx = w + t // 2
            d.line([(xx - 1, y), (xx + 1, y)], fill=PAPER)
    return out


def edge_on():
    """Edge-on: a tall black bar with rounded ends and white reeding."""
    w = 30
    out = Image.new("L", (w, N), PAPER)
    d = ImageDraw.Draw(out)
    d.rounded_rectangle([0, 0, w - 1, N - 1], radius=10, fill=INK)
    for y in range(10, N - 10, 6):
        d.line([(7, y), (w - 8, y)], fill=PAPER)
    d.line([(w // 2, 0), (w // 2, N)], fill=INK)
    return out


def build_all():
    h, t = heads(), tails()
    return {
        "coin_heads": h,
        "coin_tails": t,
        "coin_spin1": spin_frame(h, 0.72, 16),
        "coin_spin2": edge_on(),
        "coin_spin3": spin_frame(t, 0.46, 24),
    }


# ------------------------------------------------------------------ output


def to_sbm(img):
    w, h = img.size
    stride = (w + 7) // 8
    px = img.load()
    rows = bytearray()
    for y in range(h):
        for bx in range(stride):
            byte = 0
            for k in range(8):
                x = bx * 8 + k
                bit = 1 if (x >= w or px[x, y]) else 0  # pad right edge white
                byte |= bit << (7 - k)
            rows.append(byte)
    return b"SBM1" + struct.pack("<HH", w, h) + bytes(rows)


def png_bytes(img):
    import io

    buf = io.BytesIO()
    img.convert("1").save(buf, "PNG", optimize=False)
    return buf.getvalue()


def main():
    imgs = build_all()
    outs = {}
    for name, im in imgs.items():
        outs[OUT / (name + ".sbm")] = to_sbm(im)
        outs[OUT / "preview" / (name + ".png")] = png_bytes(im)
    if "--check" in sys.argv:
        bad = [str(p) for p, b in outs.items() if not p.exists() or p.read_bytes() != b]
        if bad:
            print("stale:", *bad)
            return 1
        return 0
    for p, b in outs.items():
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b)
    return 0


if __name__ == "__main__":
    sys.exit(main())
