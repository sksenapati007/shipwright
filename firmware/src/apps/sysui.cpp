#include "apps/sysui.h"

#include <string.h>

#include "apps/settings.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/net.h"
#include "hal/power.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "sys/timeutil.h"

namespace apps {
namespace sysui {

using ui::chrome::Font;
using ui::chrome::Painter;
using gfx::Ink;

namespace {
int g_drawn_pct = -3;  // what the last top_bar drew: 0..100, BATT_UNKNOWN, or -3 = nothing drawn yet
int gauge_pct() {
  const hal::power::Batt b = hal::power::battery();
  return b.ok ? (int)b.pct : ui::chrome::BATT_UNKNOWN;
}
}  // namespace

bool battery_changed() { return g_drawn_pct != -3 && gauge_pct() != g_drawn_pct; }

void top_bar(Painter& p, const char* title) {
  ui::chrome::TopBar bar;
  bar.title = title;
  bar.wifi_bars = sys::radio::wifi_bars();
  const hal::power::Batt b = hal::power::battery();
  bar.battery_pct = b.ok ? (int)b.pct : ui::chrome::BATT_UNKNOWN;
  g_drawn_pct = bar.battery_pct;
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
  ui::chrome::rec::emit_icon(x, y, gfx::ICON_PX * scale, gfx::ICON_PX * scale);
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

namespace rec = ui::chrome::rec;
namespace L = ui::layout;

// Rows are laid out right to left in the right column: chevron slot (CHEVRON_X..RIGHT_X) when the row has a chevron,
// then the trail value or the signal bars (their right edge is the same on every row of the list), then the pin mark;
// the label and second line take what is left. Left to right: icon at ICON_X, text at TEXT_X (MARGIN without an icon).
int draw_row(Painter& p, int y, const Row& r) {
  gfx::Target& t = p.target();
  const int h = row_h(r);
  const Ink ink = r.selected ? Ink::White : Ink::Black;
  rec::Event ev;
  ev.kind = rec::Kind::Row;
  ev.selected = r.selected;
  ev.two_line = r.two_line;
  ev.box = rec::Box{0, y, gfx::W, h, true};
  if (r.selected) t.fill(0, y, gfx::W, h, Ink::Black);
  const int icon_y = y + L::center(h, L::ICON_PX);
  if (r.icon) {
    draw_icon_ink(t, L::ICON_X, icon_y, r.icon, r.selected);
    ev.icon = rec::Box{L::ICON_X, icon_y, L::ICON_PX, L::ICON_PX, true};
  }
  int right = L::RIGHT_X;  // right edge of the next thing to place
  if (r.chevron) {
    draw_icon_ink(t, L::CHEVRON_X, icon_y, "chevron-right", r.selected);
    ev.chevron = rec::Box{L::CHEVRON_X, icon_y, L::ICON_PX, L::ICON_PX, true};
    right = L::CHEVRON_X - L::RIGHT_GAP;
  }
  const int value_right = right;  // trail / signal right edge: the same on every row of a list
  int left = right;               // left edge of the right column's content so far
  const int sh = p.line_h(Font::Small);
  if (r.signal >= 0) {
    const int sy = y + L::center(h, L::WIFI_H);
    p.wifi_icon(value_right - L::WIFI_W, sy, r.signal, ink);
    ev.signal = rec::Box{value_right - L::WIFI_W, sy, L::WIFI_W, L::WIFI_H, true};
    left = value_right - L::WIFI_W;
  } else if (r.trail && r.trail[0]) {
    const int w = p.text_width(r.trail, Font::Small);
    const int ty = y + L::center(h, sh);
    p.text_right(value_right, ty, r.trail, Font::Small, ink);
    ev.trail = rec::Box{value_right - w, ty, w, sh, true};
    left = value_right - w;
  }
  if (r.pinned) {
    const int pr = left < value_right ? left - L::RIGHT_GAP : value_right;
    draw_icon_ink(t, pr - L::ICON_PX, icon_y, "pin", r.selected);
    ev.pin = rec::Box{pr - L::ICON_PX, icon_y, L::ICON_PX, L::ICON_PX, true};
    left = pr - L::ICON_PX;
  }
  const bool have_right = left < value_right || r.pinned;
  const int limit = have_right ? left - L::TRAIL_GAP : value_right;  // text may run to here
  const int tx = r.icon ? L::TEXT_X : L::MARGIN;
  char buf[96];
  if (r.two_line) {
    const int l1 = p.line_h(Font::BodyBold), l2 = p.line_h(Font::Small);
    const int top = y + L::center(h, l1 + L::LINE_GAP + l2);
    p.fit(r.label, Font::BodyBold, limit - tx, buf, sizeof buf);
    const int w1 = p.text(tx, top, buf, Font::BodyBold, ink);
    ev.label = rec::Box{tx, top, w1, l1, true};
    if (r.sub && r.sub[0]) {
      p.fit(r.sub, Font::Small, limit - tx, buf, sizeof buf);
      const int w2 = p.text(tx, top + l1 + L::LINE_GAP, buf, Font::Small, ink);
      ev.sub = rec::Box{tx, top + l1 + L::LINE_GAP, w2, l2, true};
    }
  } else {
    const int lh = p.line_h(Font::Body);
    const int ly = y + L::center(h, lh);
    p.fit(r.label, Font::Body, limit - tx, buf, sizeof buf);
    const int w = p.text(tx, ly, buf, Font::Body, ink);
    ev.label = rec::Box{tx, ly, w, lh, true};
  }
  if (r.rule && !r.selected) t.fill(L::MARGIN, y + h - L::RULE_H, L::CONTENT_W, L::RULE_H, Ink::Black);
  rec::emit(ev);
  return h;
}

int draw_section(Painter& p, int y, const char* text) {
  const int ty = y + L::center(L::SECTION_H - L::SECTION_PAD, p.line_h(Font::SmallBold)) + L::SECTION_PAD;
  p.text(L::ICON_X, ty, text, Font::SmallBold);
  p.target().fill(L::MARGIN, y + L::SECTION_H - L::RULE_H, L::CONTENT_W, L::RULE_H, Ink::Black);
  if (rec::active()) {
    rec::Event e;
    e.kind = rec::Kind::Section;
    e.box = rec::Box{0, y, gfx::W, L::SECTION_H, true};
    e.label = rec::Box{L::ICON_X, ty, p.text_width(text, Font::SmallBold), p.line_h(Font::SmallBold), true};
    strncpy(e.text, text, sizeof e.text - 1);
    rec::emit(e);
  }
  return L::SECTION_H;
}

int draw_divider(Painter& p, int y) {
  p.target().fill(L::MARGIN, y + L::DIVIDER_H / 2, L::CONTENT_W, L::RULE_H, Ink::Black);
  if (rec::active()) {
    rec::Event e;
    e.kind = rec::Kind::Divider;
    e.box = rec::Box{0, y, gfx::W, L::DIVIDER_H, true};
    rec::emit(e);
  }
  return L::DIVIDER_H;
}

void draw_note(Painter& p, const ui::chrome::Rect& c, const char* icon, const char* heading, const char* l1,
               const char* l2, const char* l3) {
  int y = c.y + L::NOTE_TOP;
  if (icon) {
    draw_icon_ink(p.target(), L::MARGIN, y, icon, false, 2);
    y += L::ICON_PX_2X + L::NOTE_ICON_GAP;
  }
  y = draw_para(p, L::MARGIN, y, L::CONTENT_W, heading, Font::LargeBold) + L::NOTE_HEAD_GAP;
  const char* const lines[3] = {l1, l2, l3};
  for (const char* l : lines)
    if (l && l[0]) y = draw_para(p, L::MARGIN, y, L::CONTENT_W, l, Font::Body) + L::NOTE_LINE_GAP;
}

void draw_card_state(Painter& p, const ui::chrome::Rect& c, sys::cardcheck::State s) {
  draw_note(p, c, "folder", sys::cardcheck::title(s), sys::cardcheck::hint(s));
}

int draw_para(Painter& p, int x, int y, int w, const char* text, Font f, bool centred) {
  const int lh = p.line_h(f) + L::PARA_LEAD;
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
    if (centred) p.text_centered(x + w / 2, y, line, f);
    else p.text(x, y, line, f);
    y += lh;
    s += best;
    while (*s == ' ') s++;
  }
  return y;
}

}  // namespace sysui
}  // namespace apps
