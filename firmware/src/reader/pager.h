// Pager view (plan 5, Phase 3, task 3B; Phase 4.5 chrome): renders one laid-out FreeInkBook page into the native
// framebuffer between the Shipwright top bar (book title, Wi-Fi, battery, clock) and key-hint bar ("shelf", page
// counter, "prev", "next"). Pure and portable: no HAL, no Arduino, no file access. The caller (reader session, and
// the Phase 5 browser) owns fonts, the book source and the scratch arena.
//
// Geometry (ONE table, below): pages are laid out on the full 480 x 800 logical portrait page with the chrome bands
// folded into the top and bottom margins (apply_geometry fills a LayoutParams), so the bars never overlap text or
// images and the page renderer needs no offset.
#pragma once
#include <stdint.h>

#include <FreeInkBook.h>
#include <layout/ChapterLayout.h>
#include <render/PageRenderer.h>
#include <render/TtfFont.h>

#include "gfx/target.h"
#include "ui/chrome.h"

namespace reader {

constexpr int PAGE_W = gfx::W;
constexpr int PAGE_H = gfx::H;
constexpr int TOP_H = ui::chrome::TOP_H;     // top bar band (title, indicators)
constexpr int HINT_H = ui::chrome::HINT_H;   // bottom key-hint band
constexpr int BODY_TOP = TOP_H;              // first row of the text area
constexpr int BODY_BOTTOM = PAGE_H - HINT_H; // one past the last row of the text area
constexpr int BODY_H = BODY_BOTTOM - BODY_TOP;
constexpr int MARGIN_X = 24;
constexpr int MARGIN_TOP = 20;
constexpr int MARGIN_BOTTOM = 12;
constexpr int NUM_TEXT_SIZES = 4;
constexpr uint16_t TEXT_SIZES_PX[NUM_TEXT_SIZES] = {16, 19, 22, 26};  // body size per "text size" setting (index 0..3)
constexpr int DEFAULT_TEXT_SIZE = 1;
// Line-height multiplier (percent) for the "Roomy" spacing setting; "Normal" is 100 (the face's own line height).
// ~1.9x the text size for both faces (Noto Serif 1.36 em, JetBrains Mono 1.32 em natural height).
constexpr uint16_t SPACING_NORMAL_PCT = 100;
constexpr uint16_t SPACING_ROOMY_PCT = 140;

// Page geometry (width, height, margins) for layout; leaves every other field untouched.
void apply_geometry(freeink::book::LayoutParams& p);

// Everything the chrome bars show; the caller fills the live values (battery, clock, Wi-Fi) from the HAL.
struct Footer {
  ui::chrome::TopBar top;  // title (the book title), Wi-Fi, battery, clock
  int page = 0;            // 1-based page within the chapter (0 hides the counter)
  int pages = 0;           // pages in the chapter (0 hides the counter)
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

// Clears `native_fb` (white), draws the page, then the top and hint bars when `footer` is non-null.
Result render(uint8_t* native_fb, const freeink::book::Page& page, freeink::book::FontChain& fonts, const Source& src,
              const Footer* footer);

// Chrome bars only (also used by the browser). Does not clear the text area.
void draw_chrome(uint8_t* native_fb, const Footer& f);

// Percent text for a permille value: "0%".."100%" (written into out, cap >= 5).
void percent_text(int permille, char* out, int cap);

}  // namespace reader
