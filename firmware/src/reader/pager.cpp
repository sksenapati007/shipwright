#include "reader/pager.h"

#include <stdio.h>
#include <string.h>

namespace reader {

using freeink::book::BookStatus;

void apply_geometry(freeink::book::LayoutParams& p) {
  p.pageWidth = PAGE_W;
  p.pageHeight = BODY_H;
  p.marginLeft = MARGIN_X;
  p.marginRight = MARGIN_X;
  p.marginTop = MARGIN_TOP;
  p.marginBottom = MARGIN_BOTTOM;
}

void percent_text(int permille, char* out, int cap) {
  if (permille < 0) permille = 0;
  if (permille > 1000) permille = 1000;
  snprintf(out, (size_t)cap, "%d%%", permille / 10);
}

// Copies `s` into `out`, cutting on a UTF-8 boundary and appending "..." until it fits `max_w`.
static void fit_text(const gfx::Target& t, const char* s, int max_w, char* out, size_t cap) {
  snprintf(out, cap, "%s", s);
  if (t.text_width(out, gfx::Font::Small) <= max_w) return;
  size_t n = strlen(out);
  while (n > 0) {
    n--;
    while (n > 0 && ((uint8_t)out[n] & 0xC0) == 0x80) n--;  // back to a lead byte
    char tmp[96];
    snprintf(tmp, sizeof tmp, "%.*s...", (int)n, out);
    if (t.text_width(tmp, gfx::Font::Small) <= max_w || n == 0) {
      snprintf(out, cap, "%s", tmp);
      return;
    }
  }
}

void draw_footer(gfx::Target& t, const Footer& f) {
  const int top = PAGE_H - FOOTER_H;
  t.hline(MARGIN_X, top, PAGE_W - 2 * MARGIN_X, 1);
  // Progress bar: a 3 px track under the rule, filled in proportion.
  const int track_w = PAGE_W - 2 * MARGIN_X;
  int pm = f.permille < 0 ? 0 : (f.permille > 1000 ? 1000 : f.permille);
  t.fill(MARGIN_X, top + 4, (track_w * pm) / 1000, 3, gfx::Ink::Black);
  t.fill(MARGIN_X + (track_w * pm) / 1000, top + 5, track_w - (track_w * pm) / 1000, 1, gfx::Ink::Gray);

  const int ty = top + 12;
  char right[32];
  char pct[8];
  percent_text(pm, pct, sizeof pct);
  if (f.pages > 0 && f.page > 0)
    snprintf(right, sizeof right, "%d/%d  %s", f.page, f.pages, pct);
  else
    snprintf(right, sizeof right, "%s", pct);
  const int rw = t.text_width(right, gfx::Font::Small);
  t.text(PAGE_W - MARGIN_X - rw, ty, right, gfx::Font::Small);

  if (f.chapter && f.chapter[0]) {
    char title[96];
    fit_text(t, f.chapter, PAGE_W - 2 * MARGIN_X - rw - 16, title, sizeof title);
    t.text(MARGIN_X, ty, title, gfx::Font::Small);
  }
}

Result render(uint8_t* native_fb, const freeink::book::Page& page, freeink::book::FontChain& fonts, const Source& src,
              const Footer* footer) {
  using namespace freeink::book;
  Result r;
  memset(native_fb, 0xFF, (size_t)gfx::NATIVE_STRIDE * gfx::NATIVE_H);
  const FrameRotation rot = board::UI_ORIENTATION == board::UiOrientation::Portrait ? FrameRotation::Portrait
                                                                                     : FrameRotation::PortraitInverted;
  FrameTarget ft{native_fb, (int16_t)gfx::NATIVE_W, (int16_t)gfx::NATIVE_H, (int16_t)gfx::NATIVE_STRIDE,
                 FrameFormat::Mono1Dithered, rot};
  r.missing_glyphs = PageRenderer::renderText(page, fonts, ft);
  gfx::Target t(native_fb);
  if (page.imageCount > 0) {
    if (src.source && src.zip && src.scratch) {
      const size_t mark = src.scratch->mark();
      r.images = PageRenderer::renderImages(page, *src.source, *src.zip, *src.scratch, ft);
      src.scratch->release(mark);
    } else {
      r.images = BookStatus::NotFound;
    }
    if (r.images != BookStatus::Ok) {
      // ponytail: one outline per image on any failure, a per-image status and an icon if a real book shows this.
      for (uint16_t i = 0; i < page.imageCount; i++)
        t.frame(page.images[i].x, page.images[i].y, page.images[i].width, page.images[i].height, 1);
    }
  }
  if (footer) draw_footer(t, *footer);
  return r;
}

}  // namespace reader
