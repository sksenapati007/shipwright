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
#include <esp_task_wdt.h>

#include "board.h"
#include "hal/esp32/usb_boot.h"
#include "hal/esp32/wdt.h"
#include "sys/perf.h"
#include "sys/powerlog.h"
#include "sys/sleep_gate.h"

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

// SOF-frame detection lives in usb_esp32.cpp (the only file allowed near the USB peripheral, S4).
bool usb_host() { return usb_host_present(); }

namespace {
// Keys are active low (board.h). GPIO0 is a strapping pin, but straps are sampled only at chip reset, so a light-sleep
// low-level wake on it cannot change how the chip boots; GPIO19/20 (USB) are never touched (S4).
constexpr int kKeyPins[] = {board::KEY_PREV, board::KEY_NEXT, board::KEY_LEFT, board::KEY_RIGHT,
                            board::KEY_OK,   board::KEY_BACK, board::KEY_POWER};
// Longest single light sleep: far below the 30 s task watchdog, which is also fed right after each wake.
constexpr uint32_t kMaxSleepMs = 5000;
// Shorter than this the sleep entry/exit costs more than it saves.
constexpr uint32_t kMinSleepMs = 2;

bool g_init = false;

sys::sleepgate::Gate g_gate;  // S4 timing policy: sys/sleep_gate.h

void set_cpu_mhz(int mhz) { setCpuFrequencyMhz((uint32_t)mhz); }

// First idle(): drop to the base clock and let sys::perf::Boost raise it for heavy work.
void init_once() {
  if (g_init) return;
  g_init = true;
  sys::sleepgate::on_boot(g_gate, millis());  // hold awake after every boot so USB can enumerate (S4)
  sys::perf::set_backend(set_cpu_mhz);
}

bool any_key_down() {
  for (const int pin : kKeyPins)
    if (digitalRead(pin) == LOW) return true;
  return false;
}

// Returns true when the sleep ran. Light sleep keeps RAM and the pads' pull-ups; the timer and any key wake it.
bool light_sleep(uint32_t ms) {
  if (any_key_down()) {  // a low level would wake us at once: just poll, and hold awake for recovery
    sys::sleepgate::on_key(g_gate, millis());
    return false;
  }
  for (const int pin : kKeyPins) gpio_wakeup_enable(static_cast<gpio_num_t>(pin), GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup((uint64_t)ms * 1000u);
  const uint32_t t0 = millis();
  const esp_err_t err = esp_light_sleep_start();
  const bool key_wake = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO;
  for (const int pin : kKeyPins) gpio_wakeup_disable(static_cast<gpio_num_t>(pin));
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
  wdt_feed();  // the task watchdog's own timer is compensated across sleep, but the feed makes the margin explicit
  if (key_wake) sys::sleepgate::on_key(g_gate, millis());
  if (err != ESP_OK) return false;
  sys::powerlog::note_light_sleep(millis() - t0);
  return true;
}
}  // namespace

// Light sleep only with no USB host (this includes USB Drive, S4), no Wi-Fi (a transfer holds it) and no BLE.
void idle(uint32_t ms) {
  init_once();
  if (ms >= kMinSleepMs && sys::sleepgate::may_sleep(g_gate, millis(), sys::powerlog::light_sleep_allowed_now())) {
    const uint32_t want = ms > kMaxSleepMs ? kMaxSleepMs : ms;
    const uint32_t t0 = millis();
    if (light_sleep(want)) {
      sys::sleepgate::on_slept(g_gate, millis() - t0);
      sys::powerlog::poll();
      return;
    }
  }
  // No light sleep (a key is down, the key window after a wake, USB host, charger, radio): wait at most one key
  // sample period. A longer delay starved the key logic: the Clock asks for 1 s slices, so with delay(1000) a key
  // was sampled once a second and a tap (3 samples needed) was lost: the Clock "hung" (on-device session 1).
  delay(ms > board::KEY_SAMPLE_MS ? board::KEY_SAMPLE_MS : ms);
  sys::powerlog::poll();
}

[[noreturn]] void deep_sleep() {
  sys::powerlog::before_deep_sleep();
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
