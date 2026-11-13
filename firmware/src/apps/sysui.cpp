#include "apps/sysui.h"

#include <string.h>

#include "apps/settings.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/net.h"
#include "hal/power.h"
#include "sys/settings.h"
#include "sys/timeutil.h"

namespace apps {
namespace sysui {

using ui::chrome::Font;
using ui::chrome::Painter;
using gfx::Ink;

void top_bar(Painter& p, const char* title) {
  ui::chrome::TopBar bar;
  bar.title = title;
  bar.wifi_bars = hal::net::joined() ? 3 : -1;  // ponytail: no RSSI in the HAL, a joined link shows 3 bars
  const hal::power::Batt b = hal::power::battery();
  bar.battery_pct = b.ok ? (int)b.pct : -1;
  bar.charging = b.ok && b.charging;
  bar.show_clock = hal::clock::rtc_ok();
  const int64_t local = timeutil::local_time(shell::load_tz(), hal::clock::now());
  const int64_t sod = ((local % 86400) + 86400) % 86400;
  bar.hour = (int)(sod / 3600);
  bar.minute = (int)(sod % 3600 / 60);
  bar.clock_24h = sys::settings::get_bool("clock.24h");
  p.top_bar(bar);
}

void hint_bar(Painter& p, const char* back, const char* ok, const char* left, const char* right) {
  const char* l[ui::chrome::HINT_SLOTS];
  for (int i = 0; i < ui::chrome::HINT_SLOTS; i++) {  // slot order lives in chrome.cpp (KEY_SLOTS)
    switch (ui::chrome::slot_key(i)) {
      case input::Key::Back: l[i] = back; break;
      case input::Key::Ok: l[i] = ok; break;
      case input::Key::Left: l[i] = left; break;
      case input::Key::Right: l[i] = right; break;
      default: l[i] = nullptr; break;
    }
  }
  p.hint_bar(l);
}

void draw_icon_ink(gfx::Target& t, int x, int y, const char* name, bool white, int scale) {
  const gfx::Icon* ic = gfx::icon(name);
  if (!ic) return;
  if (!white) {
    gfx::draw_icon(t, x, y, ic, scale);
    return;
  }
  // Inverted copy (ink bits become white) painted opaque on the black row.
  const int n = gfx::ICON_PX * scale;
  const int stride = n / 8;
  uint8_t inv[gfx::ICON_PX_2X * gfx::ICON_PX_2X / 8];
  const uint8_t* src = scale == 1 ? ic->x1 : ic->x2;
  for (int i = 0; i < stride * n; i++) inv[i] = (uint8_t)~src[i];
  t.blit(x, y, n, n, inv, stride, false);
}

int draw_row(Painter& p, int y, const Row& r) {
  gfx::Target& t = p.target();
  const int h = row_h(r);
  const Ink ink = r.selected ? Ink::White : Ink::Black;
  if (r.selected) t.fill(0, y, gfx::W, h, Ink::Black);
  const int icon_y = y + (h - gfx::ICON_PX) / 2;
  if (r.icon) draw_icon_ink(t, ICON_X, icon_y, r.icon, r.selected);
  int right = gfx::W - ui::chrome::MARGIN;
  if (r.chevron) {
    draw_icon_ink(t, right - gfx::ICON_PX, icon_y, "chevron-right", r.selected);
    right -= gfx::ICON_PX + 8;
  }
  const int tx = r.icon ? TEXT_X : ui::chrome::MARGIN;
  char buf[96];
  if (r.two_line) {
    const int l1 = p.line_h(Font::BodyBold), l2 = p.line_h(Font::Small);
    const int top = y + (h - (l1 + 2 + l2)) / 2;
    p.fit(r.label, Font::BodyBold, right - tx, buf, sizeof buf);
    p.text(tx, top, buf, Font::BodyBold, ink);
    if (r.sub && r.sub[0]) {
      p.fit(r.sub, Font::Small, right - tx, buf, sizeof buf);
      p.text(tx, top + l1 + 2, buf, Font::Small, ink);
    }
  } else {
    if (r.pinned) {
      draw_icon_ink(t, right - gfx::ICON_PX, icon_y, "pin", r.selected);
      right -= gfx::ICON_PX + 8;
    }
    if (r.trail && r.trail[0]) {
      const int w = p.text_width(r.trail, Font::Small);
      p.text(right - w, y + (h - p.line_h(Font::Small)) / 2, r.trail, Font::Small, ink);
      right -= w + 12;
    }
    p.fit(r.label, Font::Body, right - tx, buf, sizeof buf);
    p.text(tx, y + (h - p.line_h(Font::Body)) / 2, buf, Font::Body, ink);
  }
  if (r.rule && !r.selected) t.fill(ui::chrome::MARGIN, y + h - 1, gfx::W - 2 * ui::chrome::MARGIN, 1, Ink::Black);
  return h;
}

int draw_section(Painter& p, int y, const char* text) {
  p.text(ui::chrome::MARGIN, y + (SECTION_H - 4 - p.line_h(Font::SmallBold)) / 2 + 4, text, Font::SmallBold);
  p.target().fill(ui::chrome::MARGIN, y + SECTION_H - 1, gfx::W - 2 * ui::chrome::MARGIN, 1, Ink::Black);
  return SECTION_H;
}

int draw_divider(Painter& p, int y) {
  p.target().fill(ui::chrome::MARGIN, y + DIVIDER_H / 2, gfx::W - 2 * ui::chrome::MARGIN, 1, Ink::Black);
  return DIVIDER_H;
}

int draw_para(Painter& p, int x, int y, int w, const char* text, Font f) {
  const int lh = p.line_h(f) + 4;
  char line[96];
  const char* s = text;
  while (*s) {
    size_t best = 0, start = 0;
    for (;;) {  // grow word by word while the line still fits
      size_t we = start;
      while (s[we] && s[we] != ' ') we++;
      if (we >= sizeof line) {
        if (!best) best = sizeof line - 1;
        break;
      }
      memcpy(line, s, we);
      line[we] = 0;
      if (best && p.text_width(line, f) > w) break;
      best = we;
      if (!s[we] || !s[we + 1]) break;
      start = we + 1;
    }
    memcpy(line, s, best);
    line[best] = 0;
    p.text(x, y, line, f);
    y += lh;
    s += best;
    while (*s == ' ') s++;
  }
  return y;
}

}  // namespace sysui
}  // namespace apps
