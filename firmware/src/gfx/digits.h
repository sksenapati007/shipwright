// Big blocky pixel digits (Shipwright look): our own 5x7 cell glyphs for 0-9 : degree / - a p, drawn as runs of
// filled rectangles at an integer scale (clock about 120 px tall at scale 17, weather about 100 px at scale 14).
// Designed from scratch for this project. Portable: only gfx::Target.
#pragma once
#include "gfx/target.h"

namespace gfx {
namespace digits {

constexpr int CELLS_H = 7;  // glyph height in cells
constexpr int GAP = 1;      // cells between glyphs

// Characters drawn: '0'-'9' ':' '/' '-' 'a' 'p' and the degree sign (UTF-8 0xC2 0xB0, or '^' as an ASCII alias).
// Anything else is skipped (no advance). 'a' and 'p' are x-height (rows 2..6), bottom aligned with the digits.
int width(const char* s, int scale);        // pixels, trailing gap excluded
inline int height(int scale) { return CELLS_H * scale; }
// Draws with the top-left at (x, y); returns the pixel width drawn. scale >= 1.
int draw(Target& t, int x, int y, int scale, const char* s, Ink ink = Ink::Black);

}  // namespace digits
}  // namespace gfx
