// FROZEN in Phase 0 (plan 2.4).
// hal/clock.h   (system clock seeded from the BM8563 at boot; set() writes both)
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::clock {
int64_t now();
bool set(int64_t unix);
bool rtc_ok();
uint32_t millis();
}  // namespace hal::clock
