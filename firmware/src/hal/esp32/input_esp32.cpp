// Device input HAL: wraps the SDK InputManager. Pins come from the board profile (see board.h for the table).
// InputManager::getState() returns the live pressed mask with bit i = button index i, which is exactly hal::input::Bit
// (Back, Confirm, Left, Right, Up, Down, Power). Debounce lives in input/keys.cpp, not here.
#include <InputManager.h>

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>

#include "hal/input.h"
#include "hal/input_queue.h"

namespace hal::input {
static_assert(InputManager::BTN_BACK == 0 && InputManager::BTN_CONFIRM == 1 && InputManager::BTN_LEFT == 2 &&
                  InputManager::BTN_RIGHT == 3 && InputManager::BTN_UP == 4 && InputManager::BTN_DOWN == 5 &&
                  InputManager::BTN_POWER == 6,
              "hal::input::Bit mirrors the SDK button indices");

namespace {
InputManager& mgr() {
  static InputManager m;
  static bool begun = false;
  if (!begun) {
    begun = true;
    m.begin();
  }
  return m;
}

// Single producer (the esp_timer task), single consumer (the loop task): head is written only by the timer
// callback, tail only by take_sample().
struct Sample {
  uint8_t raw;
  uint32_t ms;
};
Sample* g_ring = nullptr;  // kSampleRing entries in PSRAM (internal RAM is at its budget), allocated on first use
volatile uint32_t g_head = 0, g_tail = 0;
volatile bool g_sampling = false;
volatile uint8_t g_last = 0;
volatile bool g_in_tick = false;  // a callback runs now (esp_timer_stop does not wait for it)
uint32_t g_t0 = 0, g_ticks = 0;   // sample times are g_t0 + 10 ms * n: exact steps for input::Keys (SAMPLE_MS = 10)
esp_timer_handle_t g_timer = nullptr;

void on_tick(void*) {
  g_in_tick = true;
  if (g_sampling) {
    const uint8_t m = (uint8_t)(mgr().getState() & 0x7F);
    g_last = m;
    // A late callback still gets the next 10 ms step, so Keys never sees a 9 ms gap and skips a sample. The step
    // time never runs ahead of millis(): the shell clamps its live poll time to the last sample time anyway.
    uint32_t t = g_t0 + 10u * (++g_ticks);
    const uint32_t real = (uint32_t)millis();
    if ((int32_t)(t - real) > 0) t = real;
    const uint32_t h = g_head;
    if (h - g_tail < (uint32_t)kSampleRing) {  // full: drop the newest (the ring covers 2.5 s)
      g_ring[h % kSampleRing] = {m, t};
      __atomic_store_n(&g_head, h + 1, __ATOMIC_RELEASE);
    }
  }
  g_in_tick = false;
}
}  // namespace

uint8_t raw() {
  // While the timer samples, it is the only reader of the ADC and the key pins.
  if (g_sampling) return g_last;
  return (uint8_t)(mgr().getState() & 0x7F);
}

void sample_start() {
  if (g_sampling) return;
  mgr();
  if (!g_ring) {
    g_ring = static_cast<Sample*>(heap_caps_malloc(sizeof(Sample) * kSampleRing, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!g_ring) return;  // no ring: keys during a refresh are lost, as before
  }
  if (!g_timer) {
    esp_timer_create_args_t a = {};
    a.callback = on_tick;
    a.dispatch_method = ESP_TIMER_TASK;
    a.name = "keys";
    if (esp_timer_create(&a, &g_timer) != ESP_OK) {
      g_timer = nullptr;
      return;
    }
  }
  g_last = (uint8_t)(mgr().getState() & 0x7F);
  g_t0 = (uint32_t)millis();
  g_ticks = 0;
  g_sampling = true;
  if (esp_timer_start_periodic(g_timer, 10 * 1000) != ESP_OK) g_sampling = false;
}

void sample_stop() {
  if (!g_sampling) return;
  g_sampling = false;  // a callback that starts now reads nothing
  esp_timer_stop(g_timer);
  // esp_timer_stop() does not wait for a callback that already runs (on the esp_timer task): wait for it, so the
  // loop task's next raw() is the only reader of the ADC and the key pins.
  const uint32_t t0 = (uint32_t)millis();
  while (g_in_tick && (uint32_t)millis() - t0 < 20) delay(1);
}

bool take_sample(uint8_t* raw_out, uint32_t* ms) {
  const uint32_t t = g_tail;
  if (t == __atomic_load_n(&g_head, __ATOMIC_ACQUIRE)) return false;
  *raw_out = g_ring[t % kSampleRing].raw;
  *ms = g_ring[t % kSampleRing].ms;
  g_tail = t + 1;
  return true;
}
}  // namespace hal::input
