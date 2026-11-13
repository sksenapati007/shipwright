// Device power HAL. Memory and restart functions are real; battery, USB host and sleep are Phase 1/2.
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_sleep.h>
#include <esp_system.h>

#include "hal/power.h"

namespace hal::power {
Batt battery() { return {false, 0, 0, false}; }  // ponytail: stub, Phase 1 wraps BatteryMonitor (CW2017)
bool usb_host() { return false; }                // ponytail: stub, Phase 2 reads SOF; until then light sleep is never entered
void idle(uint32_t ms) { delay(ms); }            // ponytail: plain delay, Phase 2 adds light sleep when no USB host and no radio
[[noreturn]] void deep_sleep() {
  // ponytail: bare deep sleep, Phase 2 adds the rail-hold sequence copied from CrossPoint HalPowerManager
  esp_deep_sleep_start();
}
int wake_reason() { return (int)esp_sleep_get_wakeup_cause(); }
void restart() { esp_restart(); }
uint32_t heap_free() { return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
uint32_t heap_largest() { return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
uint32_t psram_free() { return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM); }
uint32_t psram_largest() { return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM); }
void* psram_alloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
void psram_free_block(void* p) { heap_caps_free(p); }
}  // namespace hal::power
