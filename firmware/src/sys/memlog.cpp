#include "sys/memlog.h"

#include <stdio.h>
#include <stdlib.h>

#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/kv.h"
#include "hal/power.h"
#include "sys/log.h"

namespace sys::memlog {
namespace {
bool g_started = false;
uint32_t g_last_ms = 0;  // millis of the last line (or of the start of this boot)

int64_t last_stamp() {
  char v[24];
  if (!hal::kv::get(kNs, kKey, v, sizeof v)) return 0;
  return (int64_t)atoll(v);
}
void write_line(uint32_t ms) {
  g_last_ms = ms;
  if (!hal::fs::mounted()) return;  // no card: SW_LOG would drop the line, so keep the stamp and try at the next wake
  SW_LOG("mem: heap %lu largest %lu psram %lu largest %lu up %lu", (unsigned long)hal::power::heap_free(),
         (unsigned long)hal::power::heap_largest(), (unsigned long)hal::power::psram_free(),
         (unsigned long)hal::power::psram_largest(), (unsigned long)(ms / 60000u));
  if (hal::clock::rtc_ok()) {
    char v[24];
    snprintf(v, sizeof v, "%lld", (long long)hal::clock::now());
    hal::kv::set(kNs, kKey, v);
  }
}
}  // namespace

void reset() {
  g_started = false;
  g_last_ms = 0;
}

void tick() {
  const uint32_t ms = hal::clock::millis();
  if (!g_started) {
    g_started = true;
    g_last_ms = ms;
    // A cold boot (wake cause 0) starts the awake hour and logs nothing. A wake from deep sleep logs when the last line is an
    // hour old or older (or the stamp is in the future: the clock was set back).
    if (hal::power::wake_reason() != 0 && hal::clock::rtc_ok()) {
      const int64_t last = last_stamp(), now = hal::clock::now();
      if (last <= 0 || now < last || now - last >= (int64_t)(kPeriodMs / 1000u)) write_line(ms);
    }
    return;
  }
  if ((uint32_t)(ms - g_last_ms) >= kPeriodMs) write_line(ms);
}

}  // namespace sys::memlog
