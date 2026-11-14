#include "sys/sleep_gate.h"

namespace sys::sleepgate {

static void extend(Gate& g, uint32_t now, uint32_t ms) {
  const uint32_t until = now + ms;
  if (!g.window_set || (int32_t)(until - g.awake_until) > 0) g.awake_until = until;
  g.window_set = true;
}

bool may_sleep(Gate& g, uint32_t now, bool allowed) {
  if (!allowed) {
    extend(g, now, kHoldOffMs);
    g.slept_since_window = 0;
    return false;
  }
  if (g.window_set && (int32_t)(g.awake_until - now) > 0) return false;
  if (g.slept_since_window >= kSleepBudgetMs) {
    g.slept_since_window = 0;
    extend(g, now, kDetectWindowMs);
    return false;
  }
  return true;
}

void on_slept(Gate& g, uint32_t slept_ms) { g.slept_since_window += slept_ms; }

void on_boot(Gate& g, uint32_t now) {
  extend(g, now, kKeyHoldMs);
  g.slept_since_window = 0;
}

void on_key(Gate& g, uint32_t now) {
  extend(g, now, kKeyHoldMs);
  g.slept_since_window = 0;
}

}  // namespace sys::sleepgate
