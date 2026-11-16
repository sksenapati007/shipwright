#include "sys/reset.h"

#include <stdio.h>

#include "hal/fs.h"
#include "hal/kv.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "sys/usage.h"

namespace sys {
namespace reset {
namespace {
bool g_restart = false;

// Deletes every key of one of Shipwright's own namespaces. A few passes: keys() lists a bounded batch.
void wipe_ns(const char* ns) {
  char names[32][16];
  for (int pass = 0; pass < 16; pass++) {
    const int n = hal::kv::keys(ns, names, 32);
    if (n <= 0) return;
    int deleted = 0;
    for (int i = 0; i < n; i++)
      if (hal::kv::del(ns, names[i])) deleted++;
    if (deleted == 0) return;  // nothing can be removed: do not spin
  }
}
}  // namespace

void perform(Kind k) {
  if (hal::fs::mounted()) {
    hal::fs::remove(sys::settings::PATH);
    char tmp[64];
    snprintf(tmp, sizeof tmp, "%s.tmp", sys::settings::PATH);
    hal::fs::remove(tmp);
    hal::fs::remove(sys::usage::PATH);  // launch counts: Frequent starts empty after a Reset
    snprintf(tmp, sizeof tmp, "%s.tmp", sys::usage::PATH);
    hal::fs::remove(tmp);
  }
  sys::settings::reset();  // memory back to defaults so nothing re-saves the old values
  wipe_ns("sw_disp");
  if (k == Kind::Everything) wipe_ns(sys::secrets::kNs);
  g_restart = true;
}

void request_restart() { g_restart = true; }
bool restart_requested() { return g_restart; }
void clear_request() { g_restart = false; }

}  // namespace reset
}  // namespace sys
