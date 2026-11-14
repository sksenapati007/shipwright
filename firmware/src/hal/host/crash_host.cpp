// Host core dump: a fake summary set by tests through reliability_hooks.h.
#include <string.h>

#include "hal/host/reliability_hooks.h"

namespace {
uint64_t g_id = 0;
sys::crash::Summary g_sum;
bool g_fail = false;
}  // namespace

namespace hal::host {
void crash_set(uint64_t id, const sys::crash::Summary& s) {
  g_id = id;
  g_sum = s;
}
void crash_set_summary_fails(bool v) { g_fail = v; }
void crash_clear() {
  g_id = 0;
  g_fail = false;
  memset(&g_sum, 0, sizeof g_sum);
}
}  // namespace hal::host

namespace sys::crash {
bool dump_present(uint64_t* id) {
  if (g_id == 0) return false;
  if (id) *id = g_id;
  return true;
}
bool dump_summary(Summary* out) {
  if (g_id == 0 || g_fail || !out) return false;
  *out = g_sum;
  return true;
}
}  // namespace sys::crash
