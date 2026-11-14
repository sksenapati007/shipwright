// Host power: scripted battery / heap values; idle() advances virtual time.
#include <stdlib.h>

#include <unordered_map>

#include "hal/host/hooks.h"
#include "sys/perf.h"
#include "sys/powerlog.h"

namespace {
hal::power::Batt g_batt = {true, 80, 3900, false};
bool g_usb = false;
int g_wake = 0;
uint32_t g_heap_free = 300 * 1024, g_heap_largest = 150 * 1024;
uint32_t g_psram_total = 8u * 1024 * 1024;
uint32_t g_psram_used = 0;
uint32_t g_idle_total = 0;
uint32_t g_light_total = 0;
int g_light_count = 0;
int g_restarts = 0;
std::unordered_map<void*, size_t> g_blocks;
void (*g_ds_hook)() = nullptr;
bool g_ds_strict = false;  // set by power_reset() (test setUp): a deep sleep nobody hooked is a test bug
}  // namespace

namespace hal::host {
void power_reset() {
  g_batt = {true, 80, 3900, false};
  g_usb = false;
  g_wake = 0;
  g_heap_free = 300 * 1024;
  g_heap_largest = 150 * 1024;
  g_psram_total = 8u * 1024 * 1024;
  for (auto& kv : g_blocks) free(kv.first);
  g_blocks.clear();
  g_psram_used = 0;
  g_idle_total = 0;
  g_light_total = 0;
  g_light_count = 0;
  g_restarts = 0;
  sys::perf::reset();
  sys::powerlog::reset();
  g_ds_hook = nullptr;
  g_ds_strict = true;
}
void power_set_battery(const power::Batt& b) { g_batt = b; }
void power_set_usb_host(bool v) { g_usb = v; }
void power_set_wake_reason(int r) { g_wake = r; }
void power_set_heap(uint32_t f, uint32_t l) {
  g_heap_free = f;
  g_heap_largest = l;
}
void power_set_deep_sleep_hook(void (*fn)()) { g_ds_hook = fn; }
void power_set_psram_total(uint32_t bytes) { g_psram_total = bytes; }
uint32_t power_idle_total_ms() { return g_idle_total; }
uint32_t power_light_sleep_total_ms() { return g_light_total; }
int power_light_sleep_count() { return g_light_count; }
int power_restart_count() { return g_restarts; }
}  // namespace hal::host

namespace hal::power {
Batt battery() { return g_batt; }
bool usb_host() { return g_usb; }
void idle(uint32_t ms) {
  g_idle_total += ms;
  // The same rule the device uses (sys::powerlog::light_sleep_allowed): the host only counts what would be slept.
  if (ms > 0 && sys::powerlog::light_sleep_allowed_now()) {
    g_light_total += ms;
    g_light_count++;
    sys::powerlog::note_light_sleep(ms);
  }
  hal::host::advance_ms(ms);
  sys::powerlog::poll();
}
[[noreturn]] void deep_sleep() {
  sys::powerlog::before_deep_sleep();
  if (g_ds_hook) g_ds_hook();
  fprintf(stderr, "[host] deep_sleep\n");
  if (g_ds_strict) {  // a test that sleeps without a hook would end the whole process with exit 0 and skip the rest
    fprintf(stderr, "[host] deep_sleep with no hook installed inside a test: aborting\n");
    exit(70);
  }
  exit(0);
}
int wake_reason() { return g_wake; }
void restart() { g_restarts++; }
uint32_t heap_free() { return g_heap_free; }
uint32_t heap_largest() { return g_heap_largest; }
uint32_t psram_free() { return g_psram_total - g_psram_used; }
uint32_t psram_largest() { return g_psram_total - g_psram_used; }
void* psram_alloc(size_t n) {
  if (n == 0 || n > psram_free()) return nullptr;
  void* p = malloc(n);
  if (p) {
    g_blocks[p] = n;
    g_psram_used += (uint32_t)n;
  }
  return p;
}
void psram_free_block(void* p) {
  auto it = g_blocks.find(p);
  if (it == g_blocks.end()) return;
  g_psram_used -= (uint32_t)it->second;
  g_blocks.erase(it);
  free(p);
}
}  // namespace hal::power
