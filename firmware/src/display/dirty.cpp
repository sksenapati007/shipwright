#include "display/dirty.h"

#include "display/limits.h"

namespace display {

Box dirty_box(const uint8_t* fb, const uint8_t* prev) {
  constexpr int row = limits::PANEL_W / 8;
  int minx = row, maxx = -1, miny = limits::PANEL_H, maxy = -1;
  for (int y = 0; y < limits::PANEL_H; y++) {
    const uint8_t* a = fb + y * row;
    const uint8_t* b = prev + y * row;
    for (int x = 0; x < row; x++) {
      if (a[x] != b[x]) {
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
      }
    }
  }
  Box box;
  if (maxx < 0) return box;
  box.x = minx * 8;
  box.w = (maxx - minx + 1) * 8;
  box.y = miny;
  box.h = maxy - miny + 1;
  return box;
}

bool use_window(const Box& b) {
  if (b.empty()) return false;
  return b.area() * 100 < (long)limits::WINDOW_MAX_PERCENT * limits::PANEL_W * limits::PANEL_H;
}

}  // namespace display
