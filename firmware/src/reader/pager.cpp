#include "reader/pager.h"

#include <stdio.h>
#include <string.h>

#include "budget.h"
#include "hal/power.h"

namespace reader {

using freeink::book::BookStatus;

void apply_geometry(freeink::book::LayoutParams& p) {
  p.pageWidth = PAGE_W;
  p.pageHeight = PAGE_H;
  p.marginLeft = MARGIN_X;
  p.marginRight = MARGIN_X;
  p.marginTop = BODY_TOP + MARGIN_TOP;
  p.marginBottom = HINT_H + MARGIN_BOTTOM;
}

void percent_text(int permille, char* out, int cap) {
  if (permille < 0) permille = 0;
  if (permille > 1000) permille = 1000;
  snprintf(out, (size_t)cap, "%d%%", permille / 10);
}

void draw_chrome(uint8_t* native_fb, const Footer& f) {
  using ui::chrome::Font;
  ui::chrome::Painter pt(native_fb);
  const ui::chrome::TopBar& tb = f.top;
  pt.top_bar(tb);
  char counter[24] = "";
  if (f.pages > 0 && f.page > 0) snprintf(counter, sizeof counter, "%d / %d", f.page, f.pages);
  // Slots follow ui::chrome::slot_key(): Back = shelf, Ok = page counter, Left = prev, Right = next.
  const char* labels[ui::chrome::HINT_SLOTS] = {"shelf", counter, "prev", "next"};
  pt.hint_bar(labels);
}

// Text is rasterised to Gray8 in a PSRAM scratch frame and thresholded here at TEXT_INK_MIN coverage (5.5a): no dither
// speckle, and the SDK's Mono1Sharp cut-off of 120 is too high for Noto Serif (commas lose their tail, 'e' its bar).
// Images still diffuse. ponytail: budget::READER_TEXT_SCRATCH (384 KB) PSRAM per render, a banded render if PSRAM gets tight; falls back to
// Mono1Sharp when the allocation fails.
constexpr uint8_t TEXT_INK_MIN = 72;  // coverage >= this is ink: lum <= 255 - TEXT_INK_MIN

static uint32_t render_text_gray(uint8_t* native_fb, const freeink::book::Page& page, freeink::book::FontChain& fonts,
                                 freeink::book::FrameRotation rot) {
  using namespace freeink::book;
  const size_t n = (size_t)gfx::NATIVE_W * gfx::NATIVE_H;
  static_assert((size_t)gfx::NATIVE_W * gfx::NATIVE_H <= budget::READER_TEXT_SCRATCH, "text scratch frame fits its budget");
  uint8_t* g = (uint8_t*)hal::power::psram_alloc(n);
  if (!g) {
    FrameTarget ft{native_fb, (int16_t)gfx::NATIVE_W, (int16_t)gfx::NATIVE_H, (int16_t)gfx::NATIVE_STRIDE,
                   FrameFormat::Mono1Sharp, rot};
    return PageRenderer::renderText(page, fonts, ft);
  }
  memset(g, 0xFF, n);
  FrameTarget ft{g, (int16_t)gfx::NATIVE_W, (int16_t)gfx::NATIVE_H, (int16_t)gfx::NATIVE_W, FrameFormat::Gray8, rot};
  const uint32_t missing = PageRenderer::renderText(page, fonts, ft);
  for (int y = 0; y < gfx::NATIVE_H; y++) {
    const uint8_t* row = g + (size_t)y * gfx::NATIVE_W;
    uint8_t* dst = native_fb + (size_t)y * gfx::NATIVE_STRIDE;
    for (int x = 0; x < gfx::NATIVE_W; x++)
      if (row[x] <= 255 - TEXT_INK_MIN) dst[x >> 3] &= (uint8_t)~(0x80u >> (x & 7));
  }
  hal::power::psram_free_block(g);
  return missing;
}

Result render(uint8_t* native_fb, const freeink::book::Page& page, freeink::book::FontChain& fonts, const Source& src,
              const Footer* footer) {
  using namespace freeink::book;
  Result r;
  memset(native_fb, 0xFF, (size_t)gfx::NATIVE_STRIDE * gfx::NATIVE_H);
  const FrameRotation rot = board::UI_ORIENTATION == board::UiOrientation::Portrait ? FrameRotation::Portrait
                                                                                     : FrameRotation::PortraitInverted;
  FrameTarget ft{native_fb, (int16_t)gfx::NATIVE_W, (int16_t)gfx::NATIVE_H, (int16_t)gfx::NATIVE_STRIDE,
                 FrameFormat::Mono1Sharp, rot};
  r.missing_glyphs = render_text_gray(native_fb, page, fonts, rot);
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
  if (footer) draw_chrome(native_fb, *footer);
  return r;
}

}  // namespace reader
