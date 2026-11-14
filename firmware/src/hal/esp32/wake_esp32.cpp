// Device side of hal/wake.h plus the RTC_NOINIT slot that keeps the alarm table across deep sleep.
#include <esp_attr.h>
#include <esp_sleep.h>

#include "hal/wake.h"
#include "sys/alarm.h"

namespace sys::alarm {
RTC_NOINIT_ATTR RtcSlot g_rtc_slot;
}

namespace hal::wake {
bool arm_timer(uint32_t seconds) {
  if (seconds < 1) seconds = 1;
  return esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL) == ESP_OK;
}
bool timer_wake() { return esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER; }
}  // namespace hal::wake
