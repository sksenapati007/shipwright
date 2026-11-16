// Moon icon for the Weather app: drawn in code from the phase fraction (no art). The unlit part is black, the lit part
// white, a ring round the disc; the lit side is on the right while waxing and on the left while waning (northern sky).
// Header-only, portable.
#pragma once
#include <math.h>

#include "gfx/target.h"
#include "sys/moon.h"

namespace apps {
namespace mooninfo {

// s x s icon with its top-left at (x, y).
inline void draw_icon(gfx::Target& t, int x, int y, int s, double fraction) {
  const double r = s / 2.0 - 1.0;
  const double cx = s / 2.0, cy = s / 2.0;
  const bool waxing = fraction < 0.5;
  const double phi = 2.0 * 3.14159265358979323846 * (waxing ? fraction : 1.0 - fraction);  // 0 new .. pi full
  const double k = cos(phi);
  for (int row = 0; row < s; row++) {
    const double dy = row + 0.5 - cy;
    const double h2 = r * r - dy * dy;
    if (h2 < -r) continue;
    const double half = h2 > 0 ? sqrt(h2) : 0;
    for (int col = 0; col < s; col++) {
      const double dx = col + 0.5 - cx;
      const double d = sqrt(dx * dx + dy * dy);
      if (d > r + 0.5) continue;
      if (d > r - 1.5) {  // ring
        t.pixel(x + col, y + row, gfx::Ink::Black);
        continue;
      }
      // Terminator: x = k * half (right-lit when waxing); lit when beyond it on the lit side.
      const double xt = k * half;
      const bool lit = waxing ? dx > xt : -dx > xt;
      t.pixel(x + col, y + row, lit ? gfx::Ink::White : gfx::Ink::Black);
    }
  }
}

}  // namespace mooninfo
}  // namespace apps
