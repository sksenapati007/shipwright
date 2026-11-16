#include "text/deva_line.h"

#include <string.h>

#include "hal/power.h"
#include "reader/session.h"
#include "text/deva.h"

namespace deva {

bool LineDrawer::open(bool bold) {
  close();
  reader::FontSet fs;
  if (!reader::builtin_fonts_deva(&fs)) return false;
  const uint8_t* data = bold ? fs.bold : fs.regular;
  const uint32_t len = bold ? fs.bold_n : fs.regular_n;
  if (!data || len < 12) return false;
  block_ = hal::power::psram_alloc(kArenaBytes);
  if (!block_) return false;
  cap_ = kArenaBytes;
  arena_.init(block_, cap_);
  if (!face_.init(data, len, arena_, nullptr, 0)) {
    close();
    return false;
  }
  ok_ = true;
  return true;
}

void LineDrawer::close() {
  face_.reset();  // before the arena memory goes away
  if (block_) hal::power::psram_free_block(block_);
  block_ = nullptr;
  cap_ = 0;
  ok_ = false;
  arena_ = freeink::font::Arena();
}

namespace {
// UTF-8 to code points (invalid bytes are skipped); returns the count, at most cap.
int decode(const char* s, uint32_t* out, int cap) {
  int n = 0;
  const unsigned char* p = (const unsigned char*)s;
  while (*p && n < cap) {
    uint32_t cp;
    int extra;
    if (*p >= 0xF0) { cp = *p & 7; extra = 3; }
    else if (*p >= 0xE0) { cp = *p & 15; extra = 2; }
    else if (*p >= 0xC0) { cp = *p & 31; extra = 1; }
    else if (*p >= 0x80) { p++; continue; }
    else { cp = *p; extra = 0; }
    p++;
    while (extra-- > 0 && (*p & 0xC0) == 0x80) cp = (cp << 6) | (*p++ & 63);
    out[n++] = cp;
  }
  return n;
}
bool is_mark(uint32_t c) { return (c >= 0x900 && c <= 0x903) || c == 0x93C || (c >= 0x951 && c <= 0x954); }
}  // namespace

int LineDrawer::ascent(int size_px) { return ok_ ? face_.ascent((uint16_t)size_px) : size_px; }
int LineDrawer::line_h(int size_px) { return ok_ ? face_.lineHeight((uint16_t)size_px) : size_px; }
int LineDrawer::width(const char* utf8, int size_px) { return run(nullptr, 0, 0, utf8, size_px); }
int LineDrawer::draw(gfx::Target& t, int x, int y, const char* utf8, int size_px) { return run(&t, x, y, utf8, size_px); }

int LineDrawer::run(gfx::Target* t, int x, int y, const char* utf8, int size_px) {
  if (!ok_ || !utf8) return 0;
  uint32_t cps[kMaxCp];
  const int n = decode(utf8, cps, kMaxCp);
  const int space = (size_px * 3 + 5) / 10;  // a word gap: 0.3 em
  const int base = y + face_.ascent((uint16_t)size_px);
  int pen = 0;
  for (int i = 0; i < n;) {
    uint32_t cp = cps[i++];
    if (cp == ' ') {
      pen += space;
      continue;
    }
    while (i < n) {  // fold the syllable into one atom, exactly as the reader's chain does
      const uint32_t a = is_fold_candidate(cp) ? fold(cp, cps[i]) : 0;
      if (!a) break;
      cp = a;
      i++;
    }
    const freeink::font::GlyphBitmap* g;
    if (i < n && is_mark(cps[i])) {
      // The fold stopped before a mark (anusvara, candrabindu, visarga, nukta, accent): the atoms cannot carry it after a three-consonant
      // conjunct. Shaped alone it would sit on a dotted circle, so the whole syllable goes to HarfBuzz as plain Unicode.
      uint32_t seq[24];
      int m = unfold(cp, seq);
      if (m <= 0) {
        seq[0] = cp;
        m = 1;
      }
      while (i < n && is_mark(cps[i]) && m < 24) seq[m++] = cps[i++];
      g = face_.rasterize_seq(seq, m, (uint16_t)size_px);
    } else {
      g = face_.rasterize(cp, (uint16_t)size_px);
    }
    if (!g) continue;  // not in the font (no tofu is ever drawn: the face skips .notdef)
    if (t && g->pixels) {
      for (int gy = 0; gy < g->height; gy++) {
        const uint8_t* row = g->pixels + (size_t)gy * g->width;
        for (int gx = 0; gx < g->width; gx++)
          if (row[gx] >= kInkThreshold) t->pixel(x + pen + g->xoff + gx, base + g->yoff + gy, gfx::Ink::Black);
      }
    }
    pen += g->advance;
  }
  return pen;
}

}  // namespace deva
