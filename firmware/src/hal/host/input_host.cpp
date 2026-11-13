// Host input: a scripted queue of pressed masks.
#include <deque>
#include <utility>

#include "hal/host/hooks.h"

namespace {
std::deque<std::pair<uint8_t, int>> g_q;
}

namespace hal::host {
void input_reset() { g_q.clear(); }
void input_push(uint8_t mask, int polls) {
  if (polls > 0) g_q.emplace_back(mask, polls);
}
void input_clear() { g_q.clear(); }
}  // namespace hal::host

namespace hal::input {
uint8_t raw() {
  if (g_q.empty()) return 0;
  uint8_t m = g_q.front().first;
  if (--g_q.front().second <= 0) g_q.pop_front();
  return m;
}
}  // namespace hal::input
