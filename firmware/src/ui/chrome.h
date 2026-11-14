// Shipwright chrome (the "Shipwright look" phase): top status bar, bottom key-hint bar, optional status line and
// the content rect between them, in JetBrains Mono. Signal and battery icons are drawn as code (tiny rects).
// Drawn directly on the native framebuffer like ui/widgets (a flow-layout DisplayList cannot place a bar at fixed
// coordinates); screens that use the display list render it into the content rect.
//
// Bottom key slots, left to right on the X4 front edge (board.h gives pins, not positions; the order is the
// CrossPoint/X4 front-button order and is the single table KEY_SLOTS in chrome.cpp, so a device check can reorder it):
//   slot 0 = Back, slot 1 = Ok (Confirm), slot 2 = Left, slot 3 = Right.
// Portable: no Arduino or SDK hardware includes.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <FreeInkUIDisplayTarget.h>

#include "gfx/target.h"
#include "input/keys.h"
#include "ui/layout.h"

namespace ui {
namespace chrome {

// Geometry lives in ui/layout.h; these are the chrome's names for it.
constexpr int TOP_H = layout::TOP_H;
constexpr int HINT_H = layout::HINT_H;
constexpr int STATUS_LINE_H = layout::STATUS_LINE_H;
constexpr int MARGIN = layout::MARGIN;
constexpr int HINT_SLOTS = layout::HINT_SLOTS;

// TopBar::battery_pct values besides 0..100.
constexpr int BATT_NONE = -1;     // no battery indicator
constexpr int BATT_UNKNOWN = -2;  // gauge not answering: "?%" and an empty icon

struct Rect {
  int x, y, w, h;
};

// JetBrains Mono slots (font ids on the chrome's DisplayTarget).
enum class Font : uint8_t { Small = 0, SmallBold, Body, BodyBold, Large, LargeBold };

// Slot -> physical key, left to right along the bottom edge.
input::Key slot_key(int slot);
// Centre x of a slot's label (the slots are the four 120 px quarters of the 480 px width).
int slot_center_x(int slot);

struct TopBar {
  const char* title = "";   // left, bold; truncated with "..." to fit
  int wifi_bars = -1;       // 0..4 bars; -1 = Wi-Fi off (nothing drawn)
  int battery_pct = -1;     // 0..100 shows "87%" then the icon; BATT_NONE = nothing; BATT_UNKNOWN = "?%"
  bool charging = false;    // adds a bolt mark beside the battery
  int hour = 0, minute = 0; // 0..23, 0..59
  bool clock_24h = false;   // false: "10:42a", true: "22:42"
  bool show_clock = true;
};

// "h:mma" style ("10:42a", "12:05p", "9:07a") or 24 h ("22:42", "09:07"). Returns the length written (NUL-terminated,
// buf of at least 8 bytes; smaller returns 0).
int format_clock(char* buf, size_t n, int hour, int minute, bool clock_24h);

// Geometry recording (tests only; one null check when off): when a hook is set, every text, icon, hint label, list row,
// section heading and divider drawn through Painter / sysui reports its box here, so a host test can assert alignment
// without reading pixels. No effect on drawing.
namespace rec {
enum class Kind : uint8_t { Text, Icon, Hint, Row, Section, Divider };
enum class Align : uint8_t { Left, Center, Right };
struct Box {
  int x = 0, y = 0, w = 0, h = 0;
  bool ok = false;  // present
  int right() const { return x + w; }
  int mid_x2() const { return 2 * x + w; }  // twice the centre x (exact)
  int mid_y2() const { return 2 * y + h; }
};
struct Event {
  Kind kind = Kind::Text;
  Align align = Align::Left;  // Text: how it was placed
  int anchor = 0;             // Text: the x asked for (left edge / centre axis / right edge); Hint: slot index
  Box box;                    // Text, Icon, Hint, Section, Divider; Row: the whole row
  char text[32] = "";         // Text, Hint, Section: first characters
  bool selected = false, two_line = false;  // Row
  Box icon, label, sub, trail, chevron, pin, signal;  // Row parts (ok = present)
};
using Hook = void (*)(const Event&);
void set_hook(Hook h);  // nullptr = off
bool active();
void emit(const Event& e);
void emit_text(Align a, int anchor, const Box& b, const char* s);  // for text drawn outside Painter::text
void emit_icon(int x, int y, int w, int h);
}  // namespace rec

class Painter {
 public:
  explicit Painter(uint8_t* native_fb);
  // Landscape variant (reader): the bars span the logical width (800 px in landscape) and the hint slots are the four
  // quarters of it. The portrait constructor is this one with the board orientation.
  Painter(uint8_t* native_fb, freeink::ui::Orientation o);
  int width() const { return w_; }
  int height() const { return h_; }
  gfx::Target& target() { return tg_; }

  int text(int x, int y, const char* s, Font f = Font::Small, gfx::Ink ink = gfx::Ink::Black);
  // Text centred on the axis cx, or with its right edge at rx; both return the width.
  int text_centered(int cx, int y, const char* s, Font f = Font::Small, gfx::Ink ink = gfx::Ink::Black);
  int text_right(int rx, int y, const char* s, Font f = Font::Small, gfx::Ink ink = gfx::Ink::Black);
  int text_width(const char* s, Font f = Font::Small) const;
  int line_h(Font f = Font::Small) const;
  // Longest prefix of s (UTF-8 safe) that fits in max_w, with "..." when cut; written into out (cap bytes).
  void fit(const char* s, Font f, int max_w, char* out, size_t cap) const;

  // Clears the band, draws title and indicators, hairline at the bottom (y = TOP_H - 1).
  void top_bar(const TopBar& bar);
  // Clears the band, hairline on top (y = H - HINT_H), labels centred under their slots; null or "" = blank.
  void hint_bar(const char* const labels[HINT_SLOTS]);
  // Clears the line above the hint bar and draws text, left, small bold. null/"" just clears it.
  void status_line(const char* text);

  // Free area for screens: below the top bar, above the hint bar (and above the status line when has_status_line).
  static Rect content_rect(bool has_status_line = false, int w = gfx::W, int h = gfx::H);

  // Indicator pieces (drawn into the top bar; public for tests and reuse). Each returns the width used.
  int wifi_icon(int x, int y, int bars, gfx::Ink ink = gfx::Ink::Black);  // top-left at (x, y); 22 x 14
  int battery_icon(int x, int y, int pct, bool charging);  // top-left at (x, y); 30 x 14, bolt included when charging

 private:
  int place(int x, int y, const char* s, Font f, gfx::Ink ink, rec::Align a, int anchor);
  int w_, h_;
  gfx::Target tg_;
  freeink::ui::DisplayTarget dt_;
};

}  // namespace chrome
}  // namespace ui
