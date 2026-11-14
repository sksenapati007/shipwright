#!/usr/bin/env python3
"""Regenerate firmware/src/gfx/fonts/*.h with FreeInkUI's tools/gen_font.py (run from the venv).

Generated headers are committed; the firmware build needs no Python.
Wrapper reason: gen_font.py's default Pillow layout engine (raqm) fails on C1 control
codepoints in U+0080..U+009F, so we force Pillow's BASIC layout engine. gen_font.py itself is untouched.
"""
import os, runpy, sys
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GEN = os.path.join(ROOT, "firmware/vendor/freeink-sdk/libs/ui/FreeInkUI/tools/gen_font.py")
FONTS = "firmware/assets/fonts"  # relative: the path is recorded in the generated header comments
OUT = "firmware/src/gfx/fonts"

_orig = ImageFont.truetype
def _basic(*a, **k):
    k.setdefault("layout_engine", ImageFont.Layout.BASIC)
    return _orig(*a, **k)
ImageFont.truetype = _basic

# 1-bit glyphs: gen_font.py (without --alpha) draws into a mode '1' image, which Pillow would
# render with its own dithering. Ink only where the hinted 8-bit coverage is >= INK_THRESHOLD.
INK_THRESHOLD = 128
_text = ImageDraw.ImageDraw.text
def _thresholded_text(self, xy, text, *a, **k):
    if self.im.mode != '1':
        return _text(self, xy, text, *a, **k)
    cov = Image.new('L', self.im.size, 0)
    _text(ImageDraw.Draw(cov), xy, text, *a, **{**k, 'fill': 255})
    self._image.paste(1, (0, 0), cov.point(lambda v: 255 if v >= INK_THRESHOLD else 0).convert('1'))
ImageDraw.ImageDraw.text = _thresholded_text

# (ttf, size, symbol, first, last)
JOBS = [
    ("NotoSans/NotoSans-Regular.ttf", 14, "NotoSans14", 0x20, 0x17F),
    ("NotoSans/NotoSans-Regular.ttf", 20, "NotoSans20", 0x20, 0x17F),
    ("NotoSans/NotoSans-Bold.ttf", 20, "NotoSans20Bold", 0x20, 0x17F),
    ("NotoSans/NotoSans-Regular.ttf", 120, "NotoSansClock120", 0x30, 0x3A),  # digits and colon
    ("JetBrainsMono/JetBrainsMono-Medium.ttf", 16, "JetBrains16", 0x20, 0x17F),
    ("JetBrainsMono/JetBrainsMono-Bold.ttf", 16, "JetBrains16Bold", 0x20, 0x17F),
    ("JetBrainsMono/JetBrainsMono-Medium.ttf", 20, "JetBrains20", 0x20, 0x17F),
    ("JetBrainsMono/JetBrainsMono-Bold.ttf", 20, "JetBrains20Bold", 0x20, 0x17F),
    ("JetBrainsMono/JetBrainsMono-Medium.ttf", 28, "JetBrains28", 0x20, 0xFF),
    ("JetBrainsMono/JetBrainsMono-Bold.ttf", 28, "JetBrains28Bold", 0x20, 0xFF),
]

def main():
    os.chdir(ROOT)
    os.makedirs(OUT, exist_ok=True)
    for ttf, size, name, first, last in JOBS:
        sys.argv = [GEN, "--ttf", os.path.join(FONTS, ttf), "--size", str(size), "--name", name,
                    "--first", hex(first), "--last", hex(last),
                    "--out", os.path.join(OUT, name + "Font.h")]
        try:
            runpy.run_path(GEN, run_name="__main__")
        except SystemExit as e:
            if e.code not in (None, 0):
                raise

if __name__ == "__main__":
    main()
