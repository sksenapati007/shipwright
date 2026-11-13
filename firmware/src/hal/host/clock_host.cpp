// Host clock: virtual time. millis() and now() move only through hal::host::advance_ms() (idle() calls it).
#include "hal/host/hooks.h"

namespace {
constexpr int64_t kDefaultUnix = 1767225600;  // 2026-01-01T00:00:00Z
uint32_t g_ms = 0;
int64_t g_ref_unix = kDefaultUnix;
uint32_t g_ref_ms = 0;
bool g_rtc_ok = true;
}  // namespace

namespace hal::host {
void clock_reset() {
  g_ms = 0;
  g_ref_unix = kDefaultUnix;
  g_ref_ms = 0;
  g_rtc_ok = true;
}
void advance_ms(uint32_t ms) { g_ms += ms; }
void clock_set_rtc_ok(bool v) { g_rtc_ok = v; }
}  // namespace hal::host

namespace hal::clock {
int64_t now() { return g_ref_unix + (int64_t)((g_ms - g_ref_ms) / 1000); }
bool set(int64_t unix) {
  g_ref_unix = unix;
  g_ref_ms = g_ms;
  return true;
}
bool rtc_ok() { return g_rtc_ok; }
uint32_t millis() { return g_ms; }
}  // namespace hal::clock
