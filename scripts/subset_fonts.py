#!/usr/bin/env python3
"""Subset the embedded reader TTFs into firmware/assets/fonts/subset/ (run from the venv).

  python3 scripts/subset_fonts.py          rewrite the subset files
  python3 scripts/subset_fonts.py --check  fail if the committed files differ from a fresh run

Ranges keep Latin, Latin Extended-A/B + Additional, modifier letters, combining diacritics, general punctuation, currency, letterlike, arrows, minus and
the f-ligatures. Layout features (kerning, ligatures) and hinting are kept.
Noto Serif Devanagari (Hindi book text, Phase 9 D1) keeps U+0900-097F, U+1CD0-1CFF, ZWNJ/ZWJ and U+25CC with every layout feature
(the shaper needs GSUB/GPOS); its hinting is dropped (stb_truetype does not hint), which is most of the size saving.
"""
import os, sys, tempfile
from fontTools import subset
from fontTools.ttLib import TTFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS = os.path.join(ROOT, "firmware/assets/fonts")
OUT = os.path.join(FONTS, "subset")
SOURCES = [
    "NotoSerif/NotoSerif-Regular.ttf",
    "NotoSerif/NotoSerif-Italic.ttf",
    "NotoSerif/NotoSerif-Bold.ttf",
    "JetBrainsMono/JetBrainsMono-Medium.ttf",
    "JetBrainsMono/JetBrainsMono-Bold.ttf",
    "NotoSerifDevanagari/NotoSerifDevanagari-Regular.ttf",
    "NotoSerifDevanagari/NotoSerifDevanagari-Bold.ttf",
]
DEVA_UNICODES = "U+0900-097F,U+1CD0-1CFF,U+200C,U+200D,U+25CC"
UNICODES = ("U+0020-007E,U+00A0-024F,U+02B0-02FF,U+0300-036F,U+1E00-1EFF,U+2000-206F,U+20A0-20CF,"
            "U+2100-214F,U+2190-21FF,U+2212,U+25CC,U+FB00-FB06,U+FFFD")

def build(src, dst):
    deva = "Devanagari" in src
    opts = subset.Options()
    opts.layout_features = ["*"]
    opts.hinting = not deva
    opts.notdef_outline = True
    opts.glyph_names = False
    opts.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
    opts.drop_tables += ["DSIG"]
    font = TTFont(src, recalcTimestamp=False)  # keep the build byte-reproducible
    sub = subset.Subsetter(opts)
    sub.populate(unicodes=subset.parse_unicodes(DEVA_UNICODES if deva else UNICODES))
    sub.subset(font)
    font.save(dst)

def main():
    check = "--check" in sys.argv
    bad = 0
    os.makedirs(OUT, exist_ok=True)
    for rel in SOURCES:
        name = os.path.basename(rel)
        target = os.path.join(OUT, name)
        if check:
            with tempfile.TemporaryDirectory() as td:
                tmp = os.path.join(td, name)
                build(os.path.join(FONTS, rel), tmp)
                ok = os.path.exists(target) and open(tmp, "rb").read() == open(target, "rb").read()
            print(("ok       " if ok else "DIFFERS  ") + name)
            bad += 0 if ok else 1
        else:
            build(os.path.join(FONTS, rel), target)
            print("wrote %s (%d bytes)" % (name, os.path.getsize(target)))
    return 1 if bad else 0

if __name__ == "__main__":
    sys.exit(main())
