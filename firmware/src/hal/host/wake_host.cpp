// Host side of hal/wake.h: records the request; the alarm slot is a plain global.
#include "hal/host/wake_hooks.h"
#include "hal/wake.h"
#include "sys/alarm.h"

namespace sys::alarm {
RtcSlot g_rtc_slot;
}

namespace {
bool g_armed = false, g_timer_wake = false;
uint32_t g_secs = 0;
}  // namespace

namespace hal::host {
void wake_reset() {
  g_armed = g_timer_wake = false;
  g_secs = 0;
}
void wake_set_timer_wake(bool v) { g_timer_wake = v; }
bool wake_armed() { return g_armed; }
uint32_t wake_armed_seconds() { return g_secs; }
}  // namespace hal::host

namespace hal::wake {
bool arm_timer(uint32_t seconds) {
  g_armed = true;
  g_secs = seconds < 1 ? 1 : seconds;
  return true;
}
bool timer_wake() { return g_timer_wake; }
}  // namespace hal::wake
