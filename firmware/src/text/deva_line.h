// Draws lines of Devanagari text straight into a 1-bit target, for pages that are not book text (the Shloka of the day lock page).
//
// The reader's path is reused as it is: text/deva.h folds each orthographic syllable into one atom, deva::Face shapes the atom with
// HarfBuzz (conjuncts, reph, matras) and rasterises it with stb_truetype; this class lays the atoms out left to right and thresholds
// the 8-bit coverage to black pixels. All memory is PSRAM (one arena block for the face's caches and glyph bitmaps, HarfBuzz's own
// allocations through the hb_*_impl hooks); open() takes it, close() gives all of it back. Portable: hal/power, reader fonts, gfx.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <FontArena.h>

#include "gfx/target.h"
#include "text/deva_font.h"

namespace deva {

class LineDrawer {
 public:
  LineDrawer() = default;
  LineDrawer(const LineDrawer&) = delete;
  LineDrawer& operator=(const LineDrawer&) = delete;
  ~LineDrawer() { close(); }

  // bold: Noto Serif Devanagari Bold (the heavier strokes survive 1-bit e-paper better); false: Regular. False when the font or the
  // PSRAM block is missing (then nothing is drawn and widths are 0).
  bool open(bool bold = true);
  void close();
  bool ok() const { return ok_; }

  int width(const char* utf8, int size_px);  // pixels of the shaped line (spaces included)
  int line_h(int size_px);                   // advance from one line to the next at this size
  int ascent(int size_px);                   // top of the line to its baseline
  // Draws with the top-left of the line box at (x, y); returns the width. Coverage >= kInkThreshold becomes black.
  int draw(gfx::Target& t, int x, int y, const char* utf8, int size_px);

  // Measurements for tests and the device estimate.
  size_t arena_used() const { return arena_.highWater(); }
  size_t arena_size() const { return cap_; }
  uint32_t shapes() const { return face_.shapes_done(); }

  static constexpr size_t kArenaBytes = 320 * 1024;  // ponytail: sized for ~70 atoms at 44 px plus HarfBuzz scratch, upgrade path: measure on device
  static constexpr int kInkThreshold = 104;
  static constexpr int kMaxCp = 160;

 private:
  int run(gfx::Target* t, int x, int y, const char* utf8, int size_px);
  bool ok_ = false;
  void* block_ = nullptr;
  size_t cap_ = 0;
  freeink::font::Arena arena_;
  Face face_;
};

}  // namespace deva
