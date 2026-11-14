// Host card probes: scriptable through reliability_hooks.h. Default: a known 32 GB FAT32 card, free space real.
#include <stdio.h>
#include <string.h>

#include "hal/host/reliability_hooks.h"

namespace {
bool g_known = true;
uint64_t g_total = 32ull << 30;
char g_fs[12] = "FAT32";
sys::cardcheck::Presence g_presence = sys::cardcheck::Presence::Unknown;
bool g_free_on = false;
uint64_t g_free = 0;
}  // namespace

namespace hal::host {
void cardinfo_set(bool known, uint64_t total, const char* fs) {
  g_known = known;
  g_total = total;
  snprintf(g_fs, sizeof g_fs, "%s", fs ? fs : "unknown");
}
void cardinfo_set_presence(sys::cardcheck::Presence p) { g_presence = p; }
void cardinfo_set_free(bool on, uint64_t f) {
  g_free_on = on;
  g_free = f;
}
void reliability_reset() {
  crash_clear();
  g_known = true;
  g_total = 32ull << 30;
  snprintf(g_fs, sizeof g_fs, "FAT32");
  g_presence = sys::cardcheck::Presence::Unknown;
  g_free_on = false;
  g_free = 0;
}
}  // namespace hal::host

namespace sys::cardcheck {
bool platform_info(Info* out) {
  if (!out) return false;
  out->known = g_known;
  out->total = g_total;
  snprintf(out->fs, sizeof out->fs, "%s", g_fs);
  return g_known;
}
Presence platform_presence() { return g_presence; }
bool platform_free_override(uint64_t* out) {
  if (!g_free_on) return false;
  *out = g_free;
  return true;
}
}  // namespace sys::cardcheck
