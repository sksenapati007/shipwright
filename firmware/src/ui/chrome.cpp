#include <climits>
#include "ui/chrome.h"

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
int slot_center_x(int slot) { return (gfx::W / HINT_SLOTS) * slot + gfx::W / HINT_SLOTS / 2; }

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

Painter::Painter(uint8_t* fb)
    : tg_(fb), dt_(fb, gfx::NATIVE_W, gfx::NATIVE_H, gfx::NATIVE_STRIDE, orientation()) {
  dt_.setFont(0, fu::kJetBrains16Font);
  dt_.setFont(1, fu::kJetBrains16BoldFont);
  dt_.setFont(2, fu::kJetBrains20Font);
  dt_.setFont(3, fu::kJetBrains20BoldFont);
  dt_.setFont(4, fu::kJetBrains28Font);
  dt_.setFont(5, fu::kJetBrains28BoldFont);
}

int Painter::text_width(const char* s, Font f) const {
  return dt_.measureText((fu::FontId)f, s, fu::TextStyle{}).width;
}
int Painter::line_h(Font f) const { return dt_.lineHeight((fu::FontId)f); }

int Painter::text(int x, int y, const char* s, Font f, Ink ink) {
  fu::TextStyle st;
  st.font = (fu::FontId)f;
  st.color = ink == Ink::White ? fu::Color::White : ink == Ink::Gray ? fu::Color::LightGray : fu::Color::Black;
  const int w = text_width(s, f);
  dt_.text(fu::Rect{(int16_t)x, (int16_t)y, (int16_t)(w + 2), (int16_t)line_h(f)}, s, st);
  return w;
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

int Painter::wifi_icon(int x, int y, int bars) {
  if (bars < 0) return 0;
  if (bars > 4) bars = 4;
  const int bw = 4, gap = 2, base = y + 14;
  for (int i = 0; i < 4; i++) {
    const int h = 4 + i * 3;  // 4, 7, 10, 13
    const int bx = x + i * (bw + gap);
    if (i < bars) tg_.fill(bx, base - h, bw, h, Ink::Black);
    else tg_.fill(bx, base - 2, bw, 2, Ink::Black);  // inactive: a short stub on the baseline
  }
  return 4 * bw + 3 * gap;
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
    used = 10;
  }
  const int bx = x + used, bw = 26, bh = 14;
  tg_.frame(bx, y, bw, bh, 2);
  tg_.fill(bx + bw, y + 4, 3, bh - 8, Ink::Black);  // terminal nub
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  const int inner = bw - 6;  // 1 px air inside the 2 px frame
  const int fillw = (inner * pct + 50) / 100;
  if (fillw > 0) tg_.fill(bx + 3, y + 3, fillw, bh - 6, Ink::Black);
  return used + bw + 3;
}

void Painter::top_bar(const TopBar& bar) {
  tg_.fill(0, 0, gfx::W, TOP_H, Ink::White);
  int right = gfx::W - MARGIN;
  if (bar.show_clock) {
    char clk[10];
    format_clock(clk, sizeof clk, bar.hour, bar.minute, bar.clock_24h);
    const int w = text_width(clk, Font::SmallBold);
    text(right - w, (TOP_H - 2 - line_h(Font::SmallBold)) / 2, clk, Font::SmallBold);
    right -= w + 12;
  }
  const int icon_y = (TOP_H - 2 - 14) / 2;
  if (bar.battery_pct >= 0) {
    const int w = bar.charging ? 10 + 26 + 3 : 26 + 3;
    battery_icon(right - w, icon_y, bar.battery_pct, bar.charging);
    right -= w + 12;
  }
  if (bar.wifi_bars >= 0) {
    const int w = 4 * 4 + 3 * 2;
    wifi_icon(right - w, icon_y, bar.wifi_bars);
    right -= w + 12;
  }
  char t[96];
  fit(bar.title, Font::BodyBold, right - MARGIN, t, sizeof t);
  text(MARGIN, (TOP_H - 2 - line_h(Font::BodyBold)) / 2, t, Font::BodyBold);
  tg_.fill(0, TOP_H - 1, gfx::W, 1, Ink::Black);
}

void Painter::hint_bar(const char* const labels[HINT_SLOTS]) {
  const int y = gfx::H - HINT_H;
  tg_.fill(0, y, gfx::W, HINT_H, Ink::White);
  tg_.fill(0, y, gfx::W, 1, Ink::Black);
  const int ty = y + 1 + (HINT_H - 1 - line_h(Font::Small)) / 2;
  for (int i = 0; i < HINT_SLOTS; i++) {
    if (!labels || !labels[i] || !labels[i][0]) continue;
    char t[40];
    fit(labels[i], Font::Small, gfx::W / HINT_SLOTS - 8, t, sizeof t);
    text(slot_center_x(i) - text_width(t, Font::Small) / 2, ty, t, Font::Small);
  }
}

void Painter::status_line(const char* s) {
  const int y = gfx::H - HINT_H - STATUS_LINE_H;
  tg_.fill(0, y, gfx::W, STATUS_LINE_H, Ink::White);
  if (!s || !s[0]) return;
  char t[96];
  fit(s, Font::SmallBold, gfx::W - 2 * MARGIN, t, sizeof t);
  text(MARGIN, y + (STATUS_LINE_H - line_h(Font::SmallBold)) / 2, t, Font::SmallBold);
}

Rect Painter::content_rect(bool has_status_line) {
  const int bottom = gfx::H - HINT_H - (has_status_line ? STATUS_LINE_H : 0);
  return Rect{0, TOP_H, gfx::W, bottom - TOP_H};
}

}  // namespace chrome
}  // namespace ui
