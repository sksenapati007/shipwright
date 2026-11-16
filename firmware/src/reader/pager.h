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
// Owner, session 1: 25 % larger than the first set (16/19/22/26) and a 5th step. Index 1 (Medium) stays the default.
constexpr int NUM_TEXT_SIZES = 5;
constexpr uint16_t TEXT_SIZES_PX[NUM_TEXT_SIZES] = {20, 24, 28, 34, 42};  // body size per "text size" setting (index 0..4)
constexpr const char* TEXT_SIZE_NAMES[NUM_TEXT_SIZES] = {"Small", "Medium", "Large", "Extra large", "Huge"};
constexpr int DEFAULT_TEXT_SIZE = 1;
// Line-height multiplier (percent) for the "Roomy" spacing setting; "Normal" is 100 (the face's own line height).
// ~1.9x the text size for both faces (Noto Serif 1.36 em, JetBrains Mono 1.32 em natural height).
constexpr uint16_t SPACING_NORMAL_PCT = 100;
constexpr uint16_t SPACING_ROOMY_PCT = 140;

// ---- orientation (setting reader.orientation = "portrait" | "landscape" | "landscape-flip"; reader only) ----
// Landscape is the panel's native 800 x 480 frame (SDK LandscapeCounterClockwise, FrameRotation::None); the flipped
// variant is the same turned 180 degrees (LandscapeClockwise, FrameRotation::UpsideDown), for holding the device with
// the other hand. Keys: the logical keys do not change (Right/Down-style = next page, Left/Up-style = prev, Back, Ok);
// the physical front buttons sit on one short edge in landscape, so the hint bar is a legend in key order along the
// bottom, not a row above the buttons. The browser and every other screen stay portrait.
enum class Orient : uint8_t { Portrait, Landscape, LandscapeFlip };
inline bool is_landscape(Orient o) { return o != Orient::Portrait; }
// Parses the setting value (unset or unknown = portrait).
Orient orient_from_setting(const char* v);
// SDK orientation the chrome and gfx::Target draw in for `o` (portrait follows the board mounting).
freeink::ui::Orientation ui_orientation(Orient o);

// THE geometry table: logical page size, bar bands and text margins per orientation.
struct Geometry {
  int page_w, page_h;
  int top_h, hint_h;
  int margin_x, margin_top, margin_bottom;
  int body_top() const { return top_h; }
  int body_bottom() const { return page_h - hint_h; }
  int body_h() const { return body_bottom() - body_top(); }
};
const Geometry& geometry(Orient o);

// Page geometry (width, height, margins) for layout; leaves every other field untouched.
void apply_geometry(freeink::book::LayoutParams& p, Orient o = Orient::Portrait);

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

// Clears `native_fb` (white), draws the page, then the top and hint bars when `footer` is non-null. The page must have
// been laid out with apply_geometry(p, o) for the same `o`. This is the ONE page-drawing function (R3 hooks here).
Result render(uint8_t* native_fb, const freeink::book::Page& page, freeink::book::FontChain& fonts, const Source& src,
              const Footer* footer, Orient o = Orient::Portrait);

// Overlay hook (Phase 7.5 R3, highlights): when set, render() calls it after the page text and images are drawn and
// before the chrome bars, with the page's own geometry. It draws 1-bit marks over the page without touching layout.
// One hook at a time; nullptr clears it. reader/notes installs and removes its own while a book's notes are open.
using OverlayFn = void (*)(uint8_t* native_fb, const freeink::book::Page& page, freeink::book::FontChain& fonts, Orient o);
void set_overlay(OverlayFn fn);

// Chrome bars only (also used by the browser). Does not clear the text area.
void draw_chrome(uint8_t* native_fb, const Footer& f, Orient o = Orient::Portrait);

// Percent text for a permille value: "0%".."100%" (written into out, cap >= 5).
void percent_text(int permille, char* out, int cap);

}  // namespace reader
