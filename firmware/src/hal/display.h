// FROZEN in Phase 0 (plan 2.4). A change goes through the phase reviewer.
// hal/display.h      framebuffer: 48,000 bytes, native 800x480, MSB first, 1 = white
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::display {
enum class Mode : uint8_t { Deep, Clean, FastSafe, Fast };
enum class Ctl : uint8_t { Unknown, SSD1677, UC8179, UC8279 };
struct Info {
  Ctl ctl;
  uint8_t ver_id;
  bool probe_ok;
};
bool begin(bool seamless);  // GPIO1 rail, VER probe, driver select, init; false = fault
Info info();
uint8_t* fb();              // write buffer
const uint8_t* prev();      // last displayed frame
bool show(Mode m, uint32_t* busy_ms);  // blocking; false when the deadline fired or init failed
bool show_window(int x, int y, int w, int h, uint32_t* busy_ms);  // native coords, byte-aligned x/w
void sleep();               // controller deep sleep, rails off; next show() re-inits seamlessly
bool apply_tuning(const uint8_t* blob, size_t n);  // only after display::lut_check accepted the blob
bool fault_latched();       // previous boot ended in a display deadline
}  // namespace hal::display
