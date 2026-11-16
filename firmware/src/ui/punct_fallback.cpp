#include "ui/punct_fallback.h"

#include <string.h>

#include <new>

namespace ui {
namespace fu = freeink::ui;

const char* punct_standin(uint32_t cp) {
  switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0x2032: case 0x02BC: case 0x02B9: return "'";
    case 0x201C: case 0x201D: case 0x201E: case 0x201F: case 0x2033: case 0x02BA: return "\"";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212: return "-";
    case 0x2022: case 0x2023: case 0x2043: case 0x2219: return "\xC2\xB7";  // U+00B7 middle dot (in the fonts)
    case 0x2026: return "...";
    case 0x2039: return "<";
    case 0x203A: return ">";
    case 0x2002: case 0x2003: case 0x2004: case 0x2005: case 0x2006: case 0x2007: case 0x2008: case 0x2009:
    case 0x200A: case 0x202F: case 0x205F: case 0x3000: return " ";
    case 0x200B: case 0x200C: case 0x200D: case 0x2060: case 0xFEFF: return "";  // zero width
    case 0x20AC: return "EUR";
    case 0x20B9: return "Rs";
    case 0x2122: return "TM";
    case 0x2190: return "<-";
    case 0x2192: return "->";
    case 0xFFFD: return "?";
    default: return nullptr;
  }
}

namespace {
// Next codepoint of a short UTF-8 stand-in (only ASCII and U+00B7 occur).
uint32_t next_cp(const char*& p) {
  const uint8_t c = (uint8_t)*p;
  if (c < 0x80) {
    p++;
    return c;
  }
  if ((c & 0xE0) == 0xC0 && p[1]) {
    const uint32_t cp = ((c & 0x1F) << 6) | ((uint8_t)p[1] & 0x3F);
    p += 2;
    return cp;
  }
  p++;
  return '?';
}

const fu::FontGlyph* glyph_of(const fu::BitmapFont& f, uint32_t cp) {
  if (cp < f.first || cp > f.last) return nullptr;
  return &f.glyphs[cp - f.first];
}

bool ink_at(const fu::BitmapFont& f, const fu::FontGlyph& g, int x, int y, uint8_t* cov) {
  const uint8_t* bits = f.bitmap + g.bitmapOffset;
  if (f.bpp == 4) {
    const int i = y * g.width + x;
    const uint8_t v = (bits[i >> 1] >> ((i & 1) ? 0 : 4)) & 0x0F;
    *cov = (uint8_t)(v * 17);
    return v != 0;
  }
  const int i = y * g.width + x;
  const bool on = (bits[i >> 3] >> (7 - (i & 7))) & 1;
  *cov = on ? 255 : 0;
  return on;
}

// One composed glyph at a time (the SDK draws it before asking again). Heap, allocated on first use: no static RAM.
constexpr int kBufW = 96, kBufH = 64;
uint8_t* g_buf = nullptr;
}  // namespace

void PunctFallback::add(const fu::BitmapFont& f) {
  if (n_ < kMaxFonts) fonts_[n_++] = &f;
}

const fu::BitmapFont* PunctFallback::font_for(uint16_t pixel_size) const {
  for (int i = 0; i < n_; i++)
    if (fonts_[i]->yAdvance == pixel_size) return fonts_[i];
  return nullptr;
}

int16_t PunctFallback::advance(uint32_t codepoint, uint16_t pixelSize) {
  const char* s = punct_standin(codepoint);
  const fu::BitmapFont* f = font_for(pixelSize);
  if (!s || !f) return 0;
  int adv = 0;
  for (const char* p = s; *p;) {
    const fu::FontGlyph* g = glyph_of(*f, next_cp(p));
    if (g) adv += g->xAdvance;
  }
  return (int16_t)(adv > 0 ? adv : 1);  // zero-width: 1 px (the SDK treats 0 as 'no glyph' when it measures)
}

bool PunctFallback::glyph(uint32_t codepoint, uint16_t pixelSize, Glyph* out) {
  const char* s = punct_standin(codepoint);
  const fu::BitmapFont* f = font_for(pixelSize);
  if (!s || !f || !out) return false;
  // Bounding box of the sequence relative to the pen origin and the baseline.
  int top = 0, bottom = 0, pen = 0, left = 0, right = 0;
  bool any = false;
  for (const char* p = s; *p;) {
    const fu::FontGlyph* g = glyph_of(*f, next_cp(p));
    if (!g) continue;
    if (g->width && g->height) {
      const int x0 = pen + g->xOffset, x1 = x0 + g->width, y0 = g->yOffset, y1 = y0 + g->height;
      if (!any || x0 < left) left = x0;
      if (!any || x1 > right) right = x1;
      if (!any || y0 < top) top = y0;
      if (!any || y1 > bottom) bottom = y1;
      any = true;
    }
    pen += g->xAdvance;
  }
  out->advance = (int16_t)(pen > 0 ? pen : 1);  // same rule as advance()
  if (!any) {  // spaces and zero-width characters: advance only
    out->coverage = nullptr;
    out->width = out->height = 0;
    out->xoff = out->yoff = 0;
    return true;
  }
  const int w = right - left, h = bottom - top;
  if (w <= 0 || h <= 0 || w > kBufW || h > kBufH) return false;
  if (!g_buf) g_buf = new (std::nothrow) uint8_t[kBufW * kBufH];
  if (!g_buf) return false;
  memset(g_buf, 0, (size_t)(w * h));
  pen = 0;
  for (const char* p = s; *p;) {
    const fu::FontGlyph* g = glyph_of(*f, next_cp(p));
    if (!g) continue;
    for (int y = 0; y < g->height; y++)
      for (int x = 0; x < g->width; x++) {
        uint8_t c;
        if (!ink_at(*f, *g, x, y, &c)) continue;
        const int bx = pen + g->xOffset + x - left, by = g->yOffset + y - top;
        if (bx >= 0 && bx < w && by >= 0 && by < h) g_buf[by * w + bx] = c;
      }
    pen += g->xAdvance;
  }
  out->coverage = g_buf;
  out->width = (uint16_t)w;
  out->height = (uint16_t)h;
  out->xoff = (int16_t)left;
  out->yoff = (int16_t)top;
  return true;
}

}  // namespace ui
