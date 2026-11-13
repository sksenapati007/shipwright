#include "gfx/digits.h"

#include <string.h>

namespace gfx {
namespace digits {
namespace {

struct Glyph {
  char ch;
  uint8_t w;
  const char* rows[CELLS_H];  // 'X' = ink
};

const Glyph GLYPHS[] = {
    {'0', 5, {"XXXXX", "XX..X", "X.X.X", "X.X.X", "X.X.X", "X..XX", "XXXXX"}},
    {'1', 5, {"..X..", ".XX..", "..X..", "..X..", "..X..", "..X..", ".XXX."}},
    {'2', 5, {"XXXXX", "....X", "....X", "XXXXX", "X....", "X....", "XXXXX"}},
    {'3', 5, {"XXXXX", "....X", "....X", ".XXXX", "....X", "....X", "XXXXX"}},
    {'4', 5, {"X...X", "X...X", "X...X", "XXXXX", "....X", "....X", "....X"}},
    {'5', 5, {"XXXXX", "X....", "X....", "XXXXX", "....X", "....X", "XXXXX"}},
    {'6', 5, {"XXXXX", "X....", "X....", "XXXXX", "X...X", "X...X", "XXXXX"}},
    {'7', 5, {"XXXXX", "....X", "....X", "...X.", "..X..", "..X..", "..X.."}},
    {'8', 5, {"XXXXX", "X...X", "X...X", "XXXXX", "X...X", "X...X", "XXXXX"}},
    {'9', 5, {"XXXXX", "X...X", "X...X", "XXXXX", "....X", "....X", "XXXXX"}},
    {':', 1, {".", ".", "X", ".", "X", ".", "."}},
    {'/', 5, {"....X", "....X", "...X.", "..X..", ".X...", "X....", "X...."}},
    {'-', 4, {".", ".", ".", "XXXX", ".", ".", "."}},
    {'a', 5, {".", ".", ".XXX.", "....X", ".XXXX", "X...X", ".XXXX"}},
    {'p', 5, {".", ".", "XXXX.", "X...X", "X...X", "XXXX.", "X...."}},
    {'^', 3, {"XXX", "X.X", "XXX", ".", ".", ".", "."}},  // degree
};

const Glyph* find(char c) {
  for (const Glyph& g : GLYPHS)
    if (g.ch == c) return &g;
  return nullptr;
}

// Next drawable glyph at *s (advances *s); nullptr at the end. Unknown bytes are skipped.
const Glyph* next(const char** s) {
  while (**s) {
    const unsigned char c = (unsigned char)**s;
    (*s)++;
    if (c == 0xC2 && (unsigned char)**s == 0xB0) {  // UTF-8 degree sign
      (*s)++;
      return find('^');
    }
    if (const Glyph* g = find((char)c)) return g;
  }
  return nullptr;
}

}  // namespace

int width(const char* s, int scale) {
  if (!s || scale < 1) return 0;
  int cells = 0;
  while (const Glyph* g = next(&s)) cells += g->w + GAP;
  return cells ? (cells - GAP) * scale : 0;
}

int draw(Target& t, int x, int y, int scale, const char* s, Ink ink) {
  if (!s || scale < 1) return 0;
  int cx = 0;
  while (const Glyph* g = next(&s)) {
    for (int r = 0; r < CELLS_H; r++) {
      const char* row = g->rows[r];
      const int n = (int)strlen(row);
      for (int c = 0; c < n;) {  // one rect per run of ink cells
        if (row[c] != 'X') {
          c++;
          continue;
        }
        int e = c;
        while (e < n && row[e] == 'X') e++;
        t.fill(x + (cx + c) * scale, y + r * scale, (e - c) * scale, scale, ink);
        c = e;
      }
    }
    cx += g->w + GAP;
  }
  return cx ? (cx - GAP) * scale : 0;
}

}  // namespace digits
}  // namespace gfx
