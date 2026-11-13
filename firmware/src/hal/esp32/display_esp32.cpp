// Device display HAL. Phase 0 stub: compiles and links, drives nothing.
// Phase 1 wraps the SDK EInkDisplay (VER probe, deadline timer, RTC_NOINIT fault flag; plan 2.5).
#include "hal/display.h"

namespace hal::display {
// ponytail: stub, no framebuffer yet; Phase 1 allocates the two 48,000 byte buffers with hal::power::psram_alloc.
bool begin(bool) { return false; }
Info info() { return {Ctl::Unknown, 0, false}; }
uint8_t* fb() { return nullptr; }
const uint8_t* prev() { return nullptr; }
bool show(Mode, uint32_t* busy_ms) {
  if (busy_ms) *busy_ms = 0;
  return false;
}
bool show_window(int, int, int, int, uint32_t* busy_ms) {
  if (busy_ms) *busy_ms = 0;
  return false;
}
void sleep() {}
bool apply_tuning(const uint8_t*, size_t) { return false; }
bool fault_latched() { return false; }
}  // namespace hal::display
