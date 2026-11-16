#include <climits>
#include "ui/punct_fallback.h"
#include "ui/chrome.h"
#include "input/keys.h"

#include <stdio.h>
#include <string.h>

#include "board.h"
#include "gfx/fonts/JetBrains16BoldFont.h"
#include "gfx/fonts/JetBrains16Font.h"
#include "gfx/fonts/JetBrains20BoldFont.h"
#include "gfx/fonts/JetBrains20Font.h"
#include "gfx/fonts/JetBrains28BoldFont.h"
#include "gfx/fonts/JetBrains28Font.h"

namespace ui {
namespace chrome {
namespace fu = freeink::ui;
using gfx::Ink;

// The one slot -> key table (see chrome.h).
static const input::Key KEY_SLOTS[HINT_SLOTS] = {input::Key::Back, input::Key::Ok, input::Key::Left,
                                                 input::Key::Right};

input::Key slot_key(int slot) { return slot >= 0 && slot < HINT_SLOTS ? KEY_SLOTS[slot] : input::Key::None; }
int slot_center_x(int slot) { return layout::slot_center_x(slot); }

int format_clock(char* buf, size_t n, int hour, int minute, bool clock_24h) {
  if (!buf || n < 8) return 0;
  if (hour < 0 || hour > 23) hour = 0;
  if (minute < 0 || minute > 59) minute = 0;
  if (clock_24h) return snprintf(buf, n, "%02d:%02d", hour, minute);
  const int h12 = hour % 12 == 0 ? 12 : hour % 12;
  return snprintf(buf, n, "%d:%02d%c", h12, minute, hour < 12 ? 'a' : 'p');
}

static fu::Orientation orientation() {
  return board::UI_ORIENTATION == board::UiOrientation::Portrait ? fu::Orientation::Portrait
                                                                 : fu::Orientation::PortraitInverted;
}

Painter::Painter(uint8_t* fb) : Painter(fb, orientation()) {}

Painter::Painter(uint8_t* fb, fu::Orientation o)
    : w_(gfx::is_landscape(o) ? gfx::NATIVE_W : gfx::NATIVE_H),
      h_(gfx::is_landscape(o) ? gfx::NATIVE_H : gfx::NATIVE_W),
      tg_(fb, o),
      dt_(fb, gfx::NATIVE_W, gfx::NATIVE_H, gfx::NATIVE_STRIDE, o) {
  dt_.setFont(0, fu::kJetBrains16Font);
  dt_.setFont(1, fu::kJetBrains16BoldFont);
  dt_.setFont(2, fu::kJetBrains20Font);
  dt_.setFont(3, fu::kJetBrains20BoldFont);
  dt_.setFont(4, fu::kJetBrains28Font);
  dt_.setFont(5, fu::kJetBrains28BoldFont);
  static ::ui::PunctFallback pfb;  // curly quotes, dashes, special spaces: drawn from these fonts (punct_fallback.h)
  static bool init = false;
  if (!init) {
    init = true;
    pfb.add(fu::kJetBrains16Font);
    pfb.add(fu::kJetBrains20Font);
    pfb.add(fu::kJetBrains28Font);
  }
  dt_.setGlyphFallback(&pfb);
}

int Painter::text_width(const char* s, Font f) const {
  return dt_.measureText((fu::FontId)f, s, fu::TextStyle{}).width;
}
int Painter::line_h(Font f) const { return dt_.lineHeight((fu::FontId)f); }

namespace rec {
static Hook g_hook = nullptr;
void set_hook(Hook h) { g_hook = h; }
bool active() { return g_hook != nullptr; }
void emit(const Event& e) {
  if (g_hook) g_hook(e);
}
static void copy_text(char* dst, size_t cap, const char* s) {
  size_t n = s ? strlen(s) : 0;
  if (n >= cap) n = cap - 1;
  if (n) memcpy(dst, s, n);
  dst[n] = 0;
}
void emit_text(Align a, int anchor, const Box& b, const char* s) {
  if (!g_hook) return;
  Event e;
  e.kind = Kind::Text;
  e.align = a;
  e.anchor = anchor;
  e.box = b;
  e.box.ok = true;
  copy_text(e.text, sizeof e.text, s);
  g_hook(e);
}
void emit_icon(int x, int y, int w, int h) {
  if (!g_hook) return;
  Event e;
  e.kind = Kind::Icon;
  e.box = Box{x, y, w, h, true};
  g_hook(e);
}
}  // namespace rec

int Painter::place(int x, int y, const char* s, Font f, Ink ink, rec::Align a, int anchor) {
  fu::TextStyle st;
  st.font = (fu::FontId)f;
  st.color = ink == Ink::White ? fu::Color::White : ink == Ink::Gray ? fu::Color::LightGray : fu::Color::Black;
  const int w = text_width(s, f);
  dt_.text(fu::Rect{(int16_t)x, (int16_t)y, (int16_t)(w + 2), (int16_t)line_h(f)}, s, st);
  rec::emit_text(a, anchor, rec::Box{x, y, w, line_h(f), true}, s);
  return w;
}

int Painter::text(int x, int y, const char* s, Font f, Ink ink) {
  return place(x, y, s, f, ink, rec::Align::Left, x);
}
int Painter::text_centered(int cx, int y, const char* s, Font f, Ink ink) {
  return place(cx - text_width(s, f) / 2, y, s, f, ink, rec::Align::Center, cx);
}
int Painter::text_right(int rx, int y, const char* s, Font f, Ink ink) {
  return place(rx - text_width(s, f), y, s, f, ink, rec::Align::Right, rx);
}

void Painter::fit(const char* s, Font f, int max_w, char* out, size_t cap) const {
  if (!out || cap == 0) return;
  out[0] = 0;
  if (!s) return;
  size_t len = strlen(s);
  if (len >= cap) len = cap - 1;
  memcpy(out, s, len);
  out[len] = 0;
  if (text_width(out, f) <= max_w) return;
  // Cut one UTF-8 character at a time, leaving room for the dots.
  while (len > 0) {
    len--;
    while (len > 0 && ((unsigned char)out[len] & 0xC0) == 0x80) len--;
    char tmp[160];
    const size_t k = len < sizeof tmp - 4 ? len : sizeof tmp - 4;
    memcpy(tmp, out, k);
    memcpy(tmp + k, "...", 4);
    if (k + 4 <= cap && text_width(tmp, f) <= max_w) {
      memcpy(out, tmp, k + 4);
      return;
    }
  }
  out[0] = 0;
}

int Painter::wifi_icon(int x, int y, int bars, Ink ink) {
  if (bars < 0) return 0;
  if (bars > 4) bars = 4;
  const int bw = 4, gap = 2, base = y + layout::WIFI_H;
  for (int i = 0; i < 4; i++) {
    const int h = 4 + i * 3;  // 4, 7, 10, 13
    const int bx = x + i * (bw + gap);
    if (i < bars) tg_.fill(bx, base - h, bw, h, ink);
    else tg_.fill(bx, base - 2, bw, 2, ink);  // inactive: a short stub on the baseline
  }
  rec::emit_icon(x, y, layout::WIFI_W, layout::WIFI_H);
  return layout::WIFI_W;
}

int Painter::battery_icon(int x, int y, int pct, bool charging) {
  int used = 0;
  if (charging) {  // bolt, 8 x 14, left of the body
    tg_.fill(x + 4, y, 4, 2, Ink::Black);
    tg_.fill(x + 3, y + 2, 3, 2, Ink::Black);
    tg_.fill(x + 2, y + 4, 3, 2, Ink::Black);
    tg_.fill(x + 1, y + 6, 6, 2, Ink::Black);
    tg_.fill(x + 3, y + 8, 3, 2, Ink::Black);
    tg_.fill(x + 2, y + 10, 3, 2, Ink::Black);
    tg_.fill(x + 1, y + 12, 3, 2, Ink::Black);
    used = layout::BATT_BOLT_W;
  }
  const int bx = x + used, bw = layout::BATT_W, bh = layout::BATT_H;
  tg_.frame(bx, y, bw, bh, 2);
  tg_.fill(bx + bw, y + 4, layout::BATT_NUB_W, bh - 8, Ink::Black);  // terminal nub
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  const int inner = bw - 6;  // 1 px air inside the 2 px frame
  const int fillw = (inner * pct + 50) / 100;
  if (fillw > 0) tg_.fill(bx + 3, y + 3, fillw, bh - 6, Ink::Black);
  rec::emit_icon(x, y, used + bw + layout::BATT_NUB_W, bh);
  return used + bw + layout::BATT_NUB_W;
}

void Painter::top_bar(const TopBar& bar) {
  using namespace layout;
  tg_.fill(0, 0, w_, TOP_H, Ink::White);
  int right = w_ - MARGIN;
  if (bar.show_clock) {
    char clk[10];
    format_clock(clk, sizeof clk, bar.hour, bar.minute, bar.clock_24h);
    const int w = text_right(right, center(TOP_INNER_H, line_h(Font::SmallBold)), clk, Font::SmallBold);
    right -= w + BAR_GAP;
  }
  const int icon_y = center(TOP_INNER_H, BATT_H);
  if (bar.battery_pct != BATT_NONE) {
    // "87%" (or "?%" when the gauge is unknown) left of the icon, charging bolt inside the icon's span.
    const bool unknown = bar.battery_pct < 0;
    const int pct = unknown ? 0 : bar.battery_pct > 100 ? 100 : bar.battery_pct;
    char txt[8];
    if (unknown) snprintf(txt, sizeof txt, "?%%");
    else snprintf(txt, sizeof txt, "%d%%", pct);
    const int iw = (bar.charging ? BATT_BOLT_W : 0) + BATT_W + BATT_NUB_W;
    battery_icon(right - iw, icon_y, pct, bar.charging);
    const int tw = text_right(right - iw - BATT_TEXT_GAP, center(TOP_INNER_H, line_h(Font::SmallBold)), txt,
                              Font::SmallBold);
    right -= iw + BATT_TEXT_GAP + tw + BAR_GAP;
  }
  if (bar.wifi_bars >= 0) {
    wifi_icon(right - WIFI_W, icon_y, bar.wifi_bars);
    right -= WIFI_W + BAR_GAP;
  }
  char t[96];
  fit(bar.title, Font::BodyBold, right - MARGIN, t, sizeof t);
  text(MARGIN, center(TOP_INNER_H, line_h(Font::BodyBold)), t, Font::BodyBold);
  tg_.fill(0, TOP_H - 1, w_, 1, Ink::Black);
}

void Painter::hint_bar(const char* const labels[HINT_SLOTS]) {
  using namespace layout;
  const int y = h_ - HINT_H;
  tg_.fill(0, y, w_, HINT_H, Ink::White);
  tg_.fill(0, y, w_, 1, Ink::Black);
  const int ty = y + 1 + center(HINT_H - 1, line_h(Font::Small));
  // The label written for slot i belongs to the logical key of that slot in the default layout; it is drawn above the
  // physical button that actually produces that key (input::slot_for), so button remaps keep the hints truthful.
  static const input::Key kSlotKey[HINT_SLOTS] = {input::Key::Back, input::Key::Ok, input::Key::Left, input::Key::Right};
  for (int src = 0; src < HINT_SLOTS; src++) {
    if (!labels || !labels[src] || !labels[src][0]) continue;
    int i = src;
    const input::Key phys = input::slot_for(kSlotKey[src]);
    for (int j = 0; j < HINT_SLOTS; j++)
      if (kSlotKey[j] == phys) i = j;
    char t[40];
    fit(labels[src], Font::Small, w_ / HINT_SLOTS - HINT_PAD, t, sizeof t);
    const int w = text_width(t, Font::Small);
    const int x = (w_ / HINT_SLOTS * i + w_ / HINT_SLOTS / 2) - w / 2;
    // Drawn without a Text event: the recorder gets one Hint event with the slot.
    fu::TextStyle st;
    st.font = (fu::FontId)Font::Small;
    st.color = fu::Color::Black;
    dt_.text(fu::Rect{(int16_t)x, (int16_t)ty, (int16_t)(w + 2), (int16_t)line_h(Font::Small)}, t, st);
    if (rec::active()) {
      rec::Event e;
      e.kind = rec::Kind::Hint;
      e.anchor = i;
      e.box = rec::Box{x, ty, w, line_h(Font::Small), true};
      strncpy(e.text, t, sizeof e.text - 1);
      rec::emit(e);
    }
  }
}

void Painter::status_line(const char* s) {
  const int y = h_ - HINT_H - STATUS_LINE_H;
  tg_.fill(0, y, w_, STATUS_LINE_H, Ink::White);
  if (!s || !s[0]) return;
  char t[96];
  fit(s, Font::SmallBold, w_ - 2 * MARGIN, t, sizeof t);
  text(MARGIN, y + layout::center(STATUS_LINE_H, line_h(Font::SmallBold)), t, Font::SmallBold);
}

Rect Painter::content_rect(bool has_status_line, int w, int h) {
  const int bottom = h - HINT_H - (has_status_line ? STATUS_LINE_H : 0);
  return Rect{0, TOP_H, w, bottom - TOP_H};
}

}  // namespace chrome
}  // namespace ui
