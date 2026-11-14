# Hindi (Devanagari) book text

Shipwright draws Devanagari in book text with correct conjuncts, reph, the left-placed short-i matra, nukta and marks.
FreeInkBook (the SDK layout and renderer) works one codepoint at a time and has no complex-script shaping, so Shipwright adds
a small shaping step in its own code; the SDK is not modified.

## How it works

1. **Fold (layout time).** The SDK layout asks the font chain `ligature(left, right)` for every adjacent pair and, while the
   answer is non-zero, replaces the pair with that one codepoint, left to right; the result is what the page cache stores.
   `src/text/deva.*` uses this to fold each syllable into one private codepoint, an *atom* (planes 4 to 13, unassigned in
   Unicode, `U+40000` upward). An atom is a mixed-radix number of the syllable's parts: optional reph, a consonant, an optional
   second consonant after a halant, a vowel sign or a halant state, a mark. Syllables with three consonants fold when the third
   is RA, YA, VA, MA, SSA, NA or TA. `unfold()` is the exact inverse. Latin text never reaches this code path (a one-compare test).
2. **Shape (draw and measure time).** `src/text/deva_font.*` is a font face that, for an atom, asks HarfBuzz (HB_TINY build in
   `firmware/lib/harfbuzz`, script Deva) to shape the Unicode the atom stands for, caches the glyph list, and rasterises the
   glyphs with stb_truetype at sub-pixel positions into one bitmap per atom. The face measures with the same em as the Latin face
   next to it, times 1.12. Everything HarfBuzz allocates comes from PSRAM, on the first Hindi syllable only.
3. **Fonts.** Noto Serif Devanagari Regular and Bold, OFL, subset to U+0900-097F, U+1CD0-1CFF, ZWNJ, ZWJ and U+25CC with all
   layout features (see `firmware/assets/fonts/NotoSerifDevanagari/SOURCE.txt` for URL and sha256). Latin runs keep Noto Serif;
   the chain picks the face per codepoint. There is no italic: italic Hindi uses the regular face.
4. **Reader plumbing.** `reader/session.*` adds the two faces to the chain (only when the font data is linked in), mixes a
   fingerprint into the layout generation while they are present (cached pages hold atoms), and splits the glyph cache over five
   faces. Word selection (notes, dictionary) and search convert atoms back to Unicode, and selection counts source characters per
   atom, so highlights and positions stay exact.

## Known limits

- Clusters with four or more consonants (for example र्त्स्न्य), or with a third consonant outside the set above, are folded as far
  as the structure allows; the rest follows as further atoms. The visible difference is a halant sign where a conjunct form would
  be, never a wrong letter order. Marks on a third consonant, vedic stress accents (U+0951-0954) and a nukta on a consonant without a
  precomposed nukta letter (for example च़) are not folded: the nukta or accent is then drawn on its own with a dotted circle.
- No language tag is passed to HarfBuzz (its language table is a process-wide allocation); the Hindi forms are the font's default,
  Marathi alternates are not selected.
- Line height is the Latin face's (the first face of the chain): at "Normal" spacing the tallest Devanagari stacks fit, but a
  stack with a below-mark under a reph is close to the next line.
- Hyphenation does not exist for Hindi (none for any language except through the SDK's English patterns).

## Build and tests

- `python3 scripts/subset_fonts.py` rewrites the subsets; `--check` verifies them.
- `platformio.ini` must list both subsets in `board_build.embed_files`; without them the firmware links (the symbols are weak)
  and Hindi text shows no glyphs, everything else is unchanged.
- `pio test -d firmware -e native -f test_deva`: fold and unfold of the whole atom space, 3,150 syllables shaped piecewise and compared
  with HarfBuzz (`test/test_deva/gen_ref.py`, venv with `uharfbuzz`), bitmaps under a tiny glyph cache, the Hindi fixture EPUB
  (`test/test_deva/hindi.epub`, Tulsidas, public domain) through the session with goldens `deva_c*_s*` at two text sizes,
  position preservation across a size change, selection offsets, PSRAM given back.
