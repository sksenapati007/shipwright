// Devanagari (Hindi) clusters for book text (DEVLOG Q17). Portable: no HAL, no HarfBuzz.
//
// FreeInkBook lays text out one codepoint at a time and bakes the result into page text, with no complex-script
// shaping. Devanagari needs it (conjuncts, reph, the i matra that sits left of its consonant, nukta, marks that attach
// above and below). The one hook the layout offers is Font::ligature(left, right): while it returns non-zero the pair is
// replaced by that single codepoint, left to right, and the result is what lands in the page cache and what the
// renderer draws. This module uses that hook to fold each orthographic syllable into ONE private "atom" codepoint, and
// text/deva_font.* draws an atom by shaping the syllable it stands for with HarfBuzz.
//
// An atom is a 20-bit mixed-radix number of the syllable's parts, placed in the unassigned planes 4..13 (U+40000...):
//   T0  independent vowel + optional mark                          (100 values)
//   T1  [reph] consonant [halant plain-consonant] [vowel sign or halant state] [mark]   (383,040 values)
//   T2  consonant halant plain-consonant halant {RA YA VA MA SSA NA TA} [vowel sign or halant state]  (261,072 values)
// A syllable that does not fit (four consonants, a mark on a third consonant, a stress accent, ...) is folded as far as
// the structure allows and the rest follows as further atoms or plain codepoints; fold() never produces a wrong
// reordering, it only loses a conjunct. ZWJ and ZWNJ after a halant are kept (half form / visible halant).
//
// unfold() is the exact inverse (decomposed nukta), so the reader can count source characters per atom and a future
// search over baked text can recover the Unicode.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace deva {

constexpr uint32_t ATOM_BASE = 0x40000;
constexpr uint32_t ATOM_COUNT = 644212;
constexpr int MAX_UNFOLD = 12;

inline bool is_atom(uint32_t cp) { return cp >= ATOM_BASE && cp < ATOM_BASE + ATOM_COUNT; }

// Codepoints a Devanagari face is asked about: the block U+0900..097F, ZWNJ, ZWJ and the atoms.
inline bool is_deva(uint32_t cp) { return (cp >= 0x900 && cp <= 0x97F) || cp == 0x200C || cp == 0x200D || is_atom(cp); }

// Cheap pre-test for ligature(): can `cp` start or continue a fold at all?
inline bool is_fold_candidate(uint32_t cp) { return (cp >= 0x900 && cp <= 0x97F) || is_atom(cp); }

// The atom for the pair, or 0 when `right` cannot be folded onto `left` (the caller then emits `left` as it is).
// `left` is a raw codepoint or an atom this function produced earlier; `right` is always raw.
uint32_t fold(uint32_t left, uint32_t right);

// The Unicode sequence an atom stands for, in logical order. Returns the count (0 for a non-atom).
int unfold(uint32_t atom, uint32_t out[MAX_UNFOLD]);

// Source characters a baked codepoint stands for: the unfold length for an atom, 1 for everything else (the layout's
// own f-ligature folding is not corrected here; the reader has always counted U+FB01 as one).
int source_chars(uint32_t baked_cp);

// Copies UTF-8 text with every atom replaced by the Unicode it stands for (whole codepoints only, NUL not written).
// Returns the bytes written (<= cap). Used where baked page text leaves the renderer: word selection (notes,
// dictionary) and search, so what is stored or compared is real Hindi, not private codepoints.
size_t unfold_utf8(const char* in, size_t n, char* out, size_t cap);

}  // namespace deva
