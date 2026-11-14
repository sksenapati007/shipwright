#!/usr/bin/env python3
"""Generate firmware/src/gfx/icons.cpp from the vendored pixelarticons SVGs (firmware/assets/icons/*.svg).

pixelarticons v2.4.2 (MIT, Gerrit Halfmann), https://github.com/halfmage/pixelarticons, release tag v2.4.2,
archive sha256 c33e5b14a11607718bb80ff76a553f68ba8ed94472b0aac827fcf8125a75b68e (see firmware/assets/icons/SOURCE).

Each 24x24 SVG is rasterised exactly: the paths are axis-aligned polygons on an integer grid, so a pixel is ink when
its centre has a non-zero winding number. Any non-axis-aligned or curved command is an error (no approximation).
Output: a 24x24 1-bit bitmap per icon plus a 2x (48x48) nearest-neighbour scale, both stored 1 = white (the
frame convention), rows packed MSB first.

  python3 scripts/gen_icons.py            # rewrite firmware/src/gfx/icons.cpp
  python3 scripts/gen_icons.py --check    # exit 1 when the committed icons.cpp is stale
No dependencies beyond the standard library; the firmware build never runs this.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SVG_DIR = os.path.join(ROOT, "firmware", "assets", "icons")
OUT = os.path.join(ROOT, "firmware", "src", "gfx", "icons.cpp")
HEADER = os.path.join(ROOT, "firmware", "src", "gfx", "icons.h")

# Shipwright icon name -> pixelarticons SVG (without .svg). Keep in step with the table in icons.h.
ICONS = [
    ("book", "book-open"), ("library", "library"), ("gamepad", "gamepad"), ("globe", "globe"),
    ("calendar", "calendar"), ("chat", "message-text"), ("message", "message"), ("inbox", "inbox"),
    ("bell", "bell"), ("github", "github"), ("code", "code"), ("chart", "chart"), ("clock", "clock"),
    ("cloud", "cloud"), ("sun", "sun"), ("moon", "moon"), ("cloud-sun", "cloud-sun"),
    ("rain", "waves-arrow-down"), ("snow", "snowflake"), ("fog", "waves"), ("thunder", "zap"),
    ("mail", "mail"), ("gmail", "gmail"), ("folder", "folder"), ("drive", "server"), ("wifi", "wifi"),
    ("usb", "usb"), ("settings", "sliders"), ("gear", "gear"), ("download", "download"),
    ("upload", "upload"), ("transfer", "arrows-horizontal"), ("anchor", "anchor"), ("ship", "ship"),
    ("flag", "flag"), ("pin", "map-pin"), ("chevron-right", "chevron-right"), ("heart", "heart"),
    ("info", "circle-info"), ("battery", "battery"), ("invert", "invert"),
    ("timer", "hourglass"), ("focus", "target"), ("add", "plus-box"), ("files", "files"), ("stats", "chart-line"),
    ("news", "article"), ("connect", "link"),
]
N = 24


def tokens(d):
    return re.findall(r"[A-Za-z]|-?\d*\.?\d+", d)


def subpaths(d, name):
    """Yield closed polygons (lists of (x, y)) from path data restricted to M m H h V v L l Z z with integer coords."""
    t = tokens(d)
    i = 0
    cmd = None
    x = y = 0.0
    sx = sy = 0.0
    poly = []
    out = []

    def num():
        nonlocal i
        v = float(t[i])
        i += 1
        if v != int(v):
            raise SystemExit("%s: non-integer coordinate %s" % (name, v))
        return int(v)

    def close():
        nonlocal poly, x, y
        if len(poly) >= 3:
            out.append(poly)
        poly = []
        x, y = sx, sy

    while i < len(t):
        if t[i].isalpha():
            cmd = t[i]
            i += 1
            if cmd in "Zz":
                close()
                continue
            if cmd in "Mm":
                if poly:
                    close()
        elif cmd is None:
            raise SystemExit("%s: path data without command" % name)
        elif cmd in "Zz":
            raise SystemExit("%s: number after Z" % name)
        if cmd in "Mm":
            nx, ny = num(), num()
            if cmd == "m":
                nx, ny = x + nx, y + ny
            x, y = nx, ny
            sx, sy = x, y
            poly = [(x, y)]
            cmd = "L" if cmd == "M" else "l"  # extra pairs after M are lines
        elif cmd in "Hh":
            v = num()
            x = x + v if cmd == "h" else v
            poly.append((x, y))
        elif cmd in "Vv":
            v = num()
            y = y + v if cmd == "v" else v
            poly.append((x, y))
        elif cmd in "Ll":
            nx, ny = num(), num()
            if cmd == "l":
                nx, ny = x + nx, y + ny
            if nx != x and ny != y:
                raise SystemExit("%s: diagonal line, not a pixel-grid icon" % name)
            x, y = nx, ny
            poly.append((x, y))
        else:
            raise SystemExit("%s: unsupported path command %r (curves/diagonals need a real rasteriser)" % (name, cmd))
    if poly:
        close()
    return out


def raster(svg_name):
    path = os.path.join(SVG_DIR, svg_name + ".svg")
    with open(path) as f:
        svg = f.read()
    if 'viewBox="0 0 24 24"' not in svg:
        raise SystemExit("%s: viewBox is not 0 0 24 24" % svg_name)
    if "fill-rule" in svg or "transform" in svg or "<circle" in svg or "<rect" in svg:
        raise SystemExit("%s: unsupported SVG feature" % svg_name)
    polys = []
    for d in re.findall(r'<path[^>]*\sd="([^"]*)"', svg):
        polys += subpaths(d, svg_name)
    if not polys:
        raise SystemExit("%s: no paths" % svg_name)
    # vertical edges (x, y0, y1, direction) for a ray cast to the right from each pixel centre
    edges = []
    for p in polys:
        for k in range(len(p)):
            (ax, ay), (bx, by) = p[k], p[(k + 1) % len(p)]
            if ax == bx and ay != by:
                edges.append((ax, min(ay, by), max(ay, by), 1 if by > ay else -1))
    ink = [[False] * N for _ in range(N)]
    for py in range(N):
        cy = py + 0.5
        for px in range(N):
            cx = px + 0.5
            w = 0
            for ex, y0, y1, dr in edges:
                if ex > cx and y0 < cy < y1:
                    w += dr
            ink[py][px] = w != 0
    return ink


def pack(ink, scale):
    n = N * scale
    stride = (n + 7) // 8
    rows = []
    for y in range(n):
        row = bytearray(stride)
        for x in range(n):
            if not ink[y // scale][x // scale]:  # 1 = white
                row[x >> 3] |= 0x80 >> (x & 7)
        rows.append(bytes(row))
    return b"".join(rows)


def emit():
    names = [n for n, _ in ICONS]
    if len(set(names)) != len(names):
        raise SystemExit("duplicate icon name")
    with open(HEADER) as f:
        hdr = f.read()
    for n, s in ICONS:
        if n not in hdr or s not in hdr:
            raise SystemExit("icons.h mapping table is missing %s -> %s" % (n, s))
    out = []
    out.append("// GENERATED by scripts/gen_icons.py from firmware/assets/icons/*.svg (pixelarticons v2.4.2, MIT, Gerrit")
    out.append("// Halfmann; see NOTICE and firmware/assets/icons/LICENSE). Do not edit by hand. 1 = white, MSB first.")
    out.append('#include "gfx/icons.h"')
    out.append("")
    out.append("#include <string.h>")
    out.append("")
    out.append("namespace gfx {")
    out.append("namespace {")
    for n, s in ICONS:
        ink = raster(s)
        ident = n.replace("-", "_")
        for scale, tag in ((1, "x1"), (2, "x2")):
            data = pack(ink, scale)
            out.append("const uint8_t k_%s_%s[%d] = {" % (ident, tag, len(data)))
            for i in range(0, len(data), 24):
                out.append("    " + ", ".join("0x%02X" % b for b in data[i:i + 24]) + ",")
            out.append("};")
    out.append("")
    out.append("const Icon k_icons[] = {")
    for n, _ in ICONS:
        ident = n.replace("-", "_")
        out.append('    {"%s", k_%s_x1, k_%s_x2},' % (n, ident, ident))
    out.append("};")
    out.append("}  // namespace")
    out.append("")
    out.append("int icon_count() { return (int)(sizeof k_icons / sizeof k_icons[0]); }")
    out.append("const Icon* icon_at(int i) { return i >= 0 && i < icon_count() ? &k_icons[i] : nullptr; }")
    out.append("")
    out.append("const Icon* icon(const char* name) {")
    out.append("  if (!name) return nullptr;")
    out.append("  for (int i = 0; i < icon_count(); i++)")
    out.append("    if (strcmp(k_icons[i].name, name) == 0) return &k_icons[i];")
    out.append("  return nullptr;")
    out.append("}")
    out.append("")
    out.append("}  // namespace gfx")
    return "\n".join(out) + "\n"


def main():
    text = emit()
    if "--check" in sys.argv:
        cur = open(OUT).read() if os.path.exists(OUT) else ""
        if cur != text:
            print("icons.cpp is stale: run scripts/gen_icons.py")
            return 1
        print("icons.cpp is up to date")
        return 0
    with open(OUT, "w") as f:
        f.write(text)
    print("wrote %s (%d icons)" % (OUT, len(ICONS)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
