// Changed bounding box between two native-orientation framebuffers (800x480, MSB first). Pure.
#pragma once
#include <stdint.h>

namespace display {

struct Box {
  int x = 0, y = 0, w = 0, h = 0;  // native px; x and w are multiples of 8
  bool empty() const { return w == 0 || h == 0; }
  long area() const { return (long)w * h; }
};

Box dirty_box(const uint8_t* fb, const uint8_t* prev);

// True when the box is non-empty and under limits::WINDOW_MAX_PERCENT of the panel.
bool use_window(const Box& b);

}  // namespace display
