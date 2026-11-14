// Host input: a scripted queue of pressed masks.
#include <deque>
#include <utility>

#include "hal/host/hooks.h"
#include "hal/input_queue.h"

namespace {
std::deque<std::pair<uint8_t, int>> g_q;
std::deque<std::pair<uint8_t, uint32_t>> g_samples;  // scripted samples "taken during a refresh"
int g_sample_starts = 0;
}

namespace hal::host {
void input_reset() {
  g_q.clear();
  g_samples.clear();
  g_sample_starts = 0;
}
void input_sample_push(uint8_t mask, uint32_t ms) { g_samples.emplace_back(mask, ms); }
int input_sample_starts() { return g_sample_starts; }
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
void sample_start() { g_sample_starts++; }
void sample_stop() {}
bool take_sample(uint8_t* raw, uint32_t* ms) {
  if (g_samples.empty()) return false;
  *raw = g_samples.front().first;
  *ms = g_samples.front().second;
  g_samples.pop_front();
  return true;
}
}  // namespace hal::input
