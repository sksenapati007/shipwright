// Device power HAL: heap/PSRAM and restart are direct; battery wraps BatteryMonitor; deep sleep follows CrossPoint's
// S3 sequence (hold the latch, power down rails, arm the power key, sleep).
#include <Arduino.h>
#include <BatteryMonitor.h>
#include <BoardConfig.h>
#include <PowerManager.h>
#include <driver/gpio.h>
#include <initializer_list>
#include <esp_heap_caps.h>
#include <esp_sleep.h>
#include <esp_system.h>

#include "hal/power.h"

namespace hal::power {
Batt battery() {
  static const BatteryMonitor mon;
  const BatteryMonitor::Status st = mon.readStatus();
  Batt b = {false, 0, 0, false};
  b.ok = st.percentageKnown && st.millivoltsKnown;
  if (b.ok) {
    b.pct = (uint8_t)(st.percentage > 100 ? 100 : st.percentage);
    b.mv = st.millivolts;
  }
  b.charging = st.chargingKnown && st.charging;
  return b;
}

// ponytail: always false, so light sleep is never entered; Phase 2 detects a host without touching GPIO19/20 (S4),
// e.g. from Serial/CDC state, before enabling light sleep in idle().
bool usb_host() { return false; }

// ponytail: plain delay, Phase 2 adds light sleep when no USB host and no radio is active.
void idle(uint32_t ms) { delay(ms); }

[[noreturn]] void deep_sleep() {
  Serial.end();  // clean CDC disconnect so USB-powered GPIO wake still works
  // deepSleep() isolates pads: re-arm the keep-alive hold on every power latch so the rail survives sleep.
  for (const int8_t pin : {BoardConfig::ACTIVE.power.latch0, BoardConfig::ACTIVE.power.latch1}) {
    if (pin < 0) continue;
    const auto g = static_cast<gpio_num_t>(pin);
    gpio_hold_dis(g);
    pinMode(pin, OUTPUT);
    digitalWrite(pin, HIGH);
    gpio_hold_en(g);
  }
  // Caller has already run display::sleep() so the panel got its deep-sleep command while its rail was up.
  freeink::PowerManager::powerDownRailsForSleep();
  freeink::PowerManager::deepSleepUntilPowerButton();  // waits for release, arms the power key only (never GPIO0)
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
