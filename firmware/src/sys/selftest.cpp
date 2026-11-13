#include "sys/selftest.h"

#include <string.h>

#include "budget.h"
#include "hal/input.h"

namespace sys::selftest {

Verdict evaluate(const Probes& p) {
  if (!p.panel_ok) return {false, Reason::Panel, "panel init failed"};
  if (!p.first_refresh_ok || p.display_fault) return {false, Reason::Refresh, "first refresh failed"};
  if (!p.rtc_ok) return {false, Reason::Rtc, "RTC not answering"};
  if (!p.gauge_ok) return {false, Reason::Gauge, "battery gauge not answering"};
  if (p.stuck_keys) return {false, Reason::KeyStuck, "key stuck"};
  if (p.heap_internal < budget::INTERNAL_FREE_FLOOR) return {false, Reason::Heap, "internal heap low"};
  if (p.psram_free < budget::PSRAM_FREE_FLOOR) return {false, Reason::Psram, "PSRAM low"};
  return {true, Reason::None, "ok"};
}

void KeyWatch::reset(bool back_escape) {
  memset(since, 0, sizeof since);
  prev = 0;
  back_is_escape = back_escape;
}

uint8_t KeyWatch::feed(uint8_t mask, uint32_t now_ms) {
  if (back_is_escape) mask &= (uint8_t)~hal::input::Back;
  uint8_t stuck = 0;
  for (int i = 0; i < 7; i++) {
    uint8_t bit = (uint8_t)(1u << i);
    if (!(mask & bit)) continue;
    if (!(prev & bit)) since[i] = now_ms;
    else if (now_ms - since[i] >= KEY_STUCK_MS) stuck |= bit;
  }
  prev = mask;
  return stuck;
}

}  // namespace sys::selftest
