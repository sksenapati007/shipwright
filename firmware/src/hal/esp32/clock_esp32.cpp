// Device clock HAL: the system clock is seeded from the BM8563 (UTC) on first use; set() writes both.
#include <Rtc.h>
#include <esp_timer.h>
#include <sys/time.h>
#include <time.h>

#include "hal/clock.h"
#include "hal/clock_probe.h"

namespace {
freeink::Rtc g_rtc;
bool g_init = false;
bool g_ok = false;

// Days since 1970-01-01 for a proleptic Gregorian date (no timegm dependency, no TZ dependence).
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}

void ensure() {
  if (g_init) return;
  g_init = true;
  if (!g_rtc.begin()) return;
  freeink::Rtc::DateTime dt;
  if (!g_rtc.now(dt)) return;  // false also when the oscillator-stopped flag is set
  const int64_t t = days_from_civil(dt.year, dt.month, dt.day) * 86400 + dt.hour * 3600 + dt.minute * 60 + dt.second;
  struct timeval tv;
  tv.tv_sec = (time_t)t;
  tv.tv_usec = 0;
  settimeofday(&tv, nullptr);
  g_ok = true;
}
}  // namespace

namespace hal::clock {
int64_t now() {
  ensure();
  return (int64_t)time(nullptr);
}

bool set(int64_t unix) {
  ensure();
  struct timeval tv;
  tv.tv_sec = (time_t)unix;
  tv.tv_usec = 0;
  if (settimeofday(&tv, nullptr) != 0) return false;
  time_t t = (time_t)unix;
  struct tm g;
  gmtime_r(&t, &g);
  freeink::Rtc::DateTime dt;
  dt.year = (uint16_t)(g.tm_year + 1900);
  dt.month = (uint8_t)(g.tm_mon + 1);
  dt.day = (uint8_t)g.tm_mday;
  dt.hour = (uint8_t)g.tm_hour;
  dt.minute = (uint8_t)g.tm_min;
  dt.second = (uint8_t)g.tm_sec;
  dt.weekday = (uint8_t)g.tm_wday;
  g_ok = g_rtc.set(dt);
  return g_ok;
}

bool rtc_ok() {
  ensure();
  return g_ok;
}
bool rtc_present() {
  ensure();
  return g_rtc.present();  // begin() succeeded: the chip ACKed at its I2C address, whatever its VL flag says
}
uint32_t millis() { return (uint32_t)(esp_timer_get_time() / 1000); }
}  // namespace hal::clock
