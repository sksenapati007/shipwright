#!/usr/bin/env python3
"""Regenerates the serif fonts of the Thought of the day page: firmware/src/gfx/fonts/NotoSerif{20,24,30}Font.h.

Same wrapper as scripts/gen_fonts.py (1-bit thresholded glyphs, BASIC layout engine); only the job list differs. Noto Serif Regular,
U+0020..U+00FF (plain quotes need no more: the quote sanitizer drops anything outside that range). Run from the venv.
"""
import os, runpy, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_fonts  # noqa: E402  (installs the Pillow wrappers on import; main() only runs under __main__)

JOBS = [("NotoSerif/NotoSerif-Regular.ttf", size, f"NotoSerif{size}", 0x20, 0xFF) for size in (20, 24, 30)]


def main():
    os.chdir(gen_fonts.ROOT)
    for ttf, size, name, first, last in JOBS:
        sys.argv = [gen_fonts.GEN, "--ttf", os.path.join(gen_fonts.FONTS, ttf), "--size", str(size), "--name", name,
                    "--first", hex(first), "--last", hex(last), "--out", os.path.join(gen_fonts.OUT, name + "Font.h")]
        try:
            runpy.run_path(gen_fonts.GEN, run_name="__main__")
        except SystemExit as e:
            if e.code not in (None, 0):
                raise


if __name__ == "__main__":
    main()
