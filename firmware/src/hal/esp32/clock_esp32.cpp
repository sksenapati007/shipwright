// Device clock HAL. System clock only; the BM8563 seed and write-through are Phase 2.
#include <esp_timer.h>
#include <sys/time.h>
#include <time.h>

#include "hal/clock.h"

namespace hal::clock {
int64_t now() { return (int64_t)time(nullptr); }
bool set(int64_t unix) {
  // ponytail: system clock only, Phase 2 also writes the BM8563
  struct timeval tv;
  tv.tv_sec = (time_t)unix;
  tv.tv_usec = 0;
  return settimeofday(&tv, nullptr) == 0;
}
bool rtc_ok() { return false; }  // ponytail: stub until the BM8563 is read in Phase 2
uint32_t millis() { return (uint32_t)(esp_timer_get_time() / 1000); }
}  // namespace hal::clock
