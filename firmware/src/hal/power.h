// FROZEN in Phase 0 (plan 2.4).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::power {
struct Batt {
  bool ok;
  uint8_t pct;
  uint16_t mv;
  bool charging;
};
Batt battery();
bool usb_host();                // USB host present (SOF seen)
void idle(uint32_t ms);         // light sleep when no USB host and no radio, else delay
[[noreturn]] void deep_sleep(); // wake: power key only
int wake_reason();
void restart();
uint32_t heap_free();
uint32_t heap_largest();
uint32_t psram_free();
uint32_t psram_largest();
void* psram_alloc(size_t n);
void psram_free_block(void* p);
}  // namespace hal::power
