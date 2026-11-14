// Sunrise / sunset glyphs and the "up 06:58  down 17:21" line shared by the Weather app and the weather lock page.
// The fonts cover U+0020-017F only, so the arrows are drawn as small pixel icons (sun on the horizon with an arrow above
// it), not as glyphs. Times are local (the API gives local time) and follow the clock.24h setting: "06:58" or, in
// 12-hour mode, "6:58a" (same format as the status-bar clock).
// ponytail: drawn in code, not from pixelarticons (the icon set has no sunrise glyph and gfx/ is not this task's);
// upgrade path: add sunrise / sunset to scripts/gen_icons.py. Portable, header-only.
#pragma once
#include <stdio.h>

#include "gfx/target.h"
#include "net/openmeteo.h"
#include "sys/settings.h"
#include "ui/chrome.h"

namespace apps {
namespace suninfo {

// s x s glyph at (x, y): half sun on a horizon rule, an arrow above it pointing up (sunrise) or down (sunset).
inline void draw_glyph(gfx::Target& t, int x, int y, bool rising, int s) {
  const int hz = y + s - 2;                // horizon rule, 2 px
  const int r = s / 4 < 3 ? 3 : s / 4;
  const int cx = x + s / 2 - 1;
  t.fill(x, hz, s, 2, gfx::Ink::Black);
  for (int dy = 0; dy <= r; dy++)
    for (int dx = -r; dx <= r; dx++)
      if (dx * dx + dy * dy <= r * r + r / 2) t.pixel(cx + dx, hz - 1 - dy, gfx::Ink::Black);
  const int top = y, bot = hz - r - 2;     // arrow occupies [top, bot]
  if (bot - top < 3) return;
  t.fill(cx, top, 2, bot - top + 1, gfx::Ink::Black);  // 2 px shaft
  const int hd = bot - top >= 6 ? 3 : 2;  // arrow head depth (a solid triangle, widest 2*hd+2 px: reads as up / down at 14 px)
  for (int i = 1; i <= hd; i++) {
    const int yy = rising ? top + i : bot - i;
    t.fill(cx - i, yy, 2 + 2 * i, 1, gfx::Ink::Black);
  }
}

inline void hm(int m, char* out, size_t cap) {
  if (m < 0) snprintf(out, cap, "-");
  else ui::chrome::format_clock(out, cap, m / 60, m % 60, sys::settings::get_bool("clock.24h"));
}

// Draws "[up glyph] 06:58   [down glyph] 17:21" with its text top at y; returns the width used. Missing times show "-".
inline int draw_line(ui::chrome::Painter& p, int x, int y, const net::openmeteo::Day& d, ui::chrome::Font f, int glyph) {
  char a[8], b[8];
  hm(d.sunrise, a, sizeof a);
  hm(d.sunset, b, sizeof b);
  const int th = p.line_h(f);
  const int gy = y + (th - glyph) / 2;
  int cx = x;
  draw_glyph(p.target(), cx, gy, true, glyph);
  cx += glyph + 4;
  p.text(cx, y, a, f);
  cx += p.text_width(a, f) + 14;
  draw_glyph(p.target(), cx, gy, false, glyph);
  cx += glyph + 4;
  p.text(cx, y, b, f);
  cx += p.text_width(b, f);
  return cx - x;
}

}  // namespace suninfo
}  // namespace apps
