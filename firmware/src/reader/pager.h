// Pager view (plan 5, Phase 3, task 3B): renders one laid-out FreeInkBook page into the native framebuffer and draws
// the progress footer (chapter title, page, percent, progress bar). Pure and portable: no HAL, no Arduino, no file
// access. The caller (reader session, and the Phase 5 browser) owns fonts, the book source and the scratch arena.
//
// Geometry: pages are laid out at 480 x (800 - FOOTER_H) in the logical portrait space (apply_geometry fills a
// LayoutParams), so the footer band never overlaps text or images.
#pragma once
#include <stdint.h>

#include <FreeInkBook.h>
#include <layout/ChapterLayout.h>
#include <render/PageRenderer.h>
#include <render/TtfFont.h>

#include "gfx/target.h"

namespace reader {

constexpr int PAGE_W = gfx::W;
constexpr int PAGE_H = gfx::H;
constexpr int FOOTER_H = 40;                 // band at the bottom of the logical screen
constexpr int BODY_H = PAGE_H - FOOTER_H;    // height handed to layout
constexpr int MARGIN_X = 24;
constexpr int MARGIN_TOP = 20;
constexpr int MARGIN_BOTTOM = 12;
constexpr int NUM_TEXT_SIZES = 4;
constexpr uint16_t TEXT_SIZES_PX[NUM_TEXT_SIZES] = {16, 19, 22, 26};  // body size per "text size" setting (index 0..3)
constexpr int DEFAULT_TEXT_SIZE = 1;

// Page geometry (width, height, margins) for layout; leaves every other field untouched.
void apply_geometry(freeink::book::LayoutParams& p);

struct Footer {
  const char* chapter = nullptr;  // chapter title, UTF-8; truncated with "..." to fit; null or "" = none
  int page = 0;                   // 1-based page within the chapter (0 hides the page counter)
  int pages = 0;                  // pages in the chapter (0 hides the counter)
  int permille = 0;               // book progress 0..1000, drives the percent text and the bar
};

// What image decoding needs; both null for TXT (no images).
struct Source {
  freeink::book::BookSource* source = nullptr;
  const freeink::book::ZipCatalog* zip = nullptr;
  freeink::book::Arena* scratch = nullptr;  // transient; the mark is restored before return
};

struct Result {
  freeink::book::BookStatus images = freeink::book::BookStatus::Ok;  // first image failure (placeholder frame drawn)
  uint32_t missing_glyphs = 0;  // codepoints no font could draw
};

// Clears `native_fb` (white), draws the page, then the footer when `footer` is non-null.
Result render(uint8_t* native_fb, const freeink::book::Page& page, freeink::book::FontChain& fonts, const Source& src,
              const Footer* footer);

// Footer only (also used by the browser). Does not clear.
void draw_footer(gfx::Target& t, const Footer& f);

// Percent text for a permille value: "0%".."100%" (written into out, cap >= 5).
void percent_text(int permille, char* out, int cap);

}  // namespace reader
