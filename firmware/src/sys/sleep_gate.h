// Light-sleep timing policy for hal::power::idle() (S4). Pure logic so it is host-testable; the device HAL feeds it
// the clock, the allowed rule and the wake cause.
//  - A USB host / charger / radio present: stay awake kHoldOffMs after the last sighting.
//  - After kSleepBudgetMs of accumulated sleep: stay awake kDetectWindowMs so the host can debounce, reset, enumerate
//    and send SOFs and the SOF sample is re-taken awake (the pad is disabled in light sleep).
//  - After every boot: stay awake kKeyHoldMs (a deep-sleep wake by Power resets the chip; the host re-enumerates).
//  - After any key press or key wake: stay awake kKeyHoldMs so recovery (press Power, then flash status) works.
#pragma once
#include <stdint.h>

namespace sys::sleepgate {

constexpr uint32_t kSleepBudgetMs = 3000;
constexpr uint32_t kDetectWindowMs = 1000;
constexpr uint32_t kHoldOffMs = 2000;
constexpr uint32_t kKeyHoldMs = 5000;

struct Gate {
  uint32_t slept_since_window = 0;
  uint32_t awake_until = 0;
  bool window_set = false;
};

// True when idle() may light-sleep now. May open a hold-off / detection window (and so return false).
bool may_sleep(Gate& g, uint32_t now, bool allowed);
void on_slept(Gate& g, uint32_t slept_ms);
void on_boot(Gate& g, uint32_t now);  // every boot (incl. deep-sleep wake): stay awake kKeyHoldMs so USB can enumerate
void on_key(Gate& g, uint32_t now);  // key wake or key seen down

}  // namespace sys::sleepgate
