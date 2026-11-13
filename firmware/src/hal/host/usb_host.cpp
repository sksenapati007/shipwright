// Host usb: a state script driven through hooks.
#include <stdio.h>
#include <stdlib.h>

#include "hal/host/hooks.h"
#include "hal/host/usb_host_hooks.h"

namespace {
hal::usb::Msc g_state = hal::usb::Msc::Idle;
bool g_suspended = false;
bool g_fail_next = false, g_saw_fs = false, g_saw_wifi = false;
int g_starts = 0, g_stops = 0;
void (*g_stop_hook)() = nullptr;
}

namespace hal::host {
void usb_reset() {
  g_state = usb::Msc::Idle;
  g_suspended = false;
  g_fail_next = g_saw_fs = g_saw_wifi = false;
  g_starts = g_stops = 0;
  g_stop_hook = nullptr;
}
void usb_fail_next_start(bool v) { g_fail_next = v; }
bool usb_start_saw_fs_mounted() { return g_saw_fs; }
bool usb_start_saw_wifi_joined() { return g_saw_wifi; }
int usb_start_count() { return g_starts; }
int usb_stop_count() { return g_stops; }
void usb_set_stop_hook(void (*fn)()) { g_stop_hook = fn; }
void usb_set_state(usb::Msc s) { g_state = s; }
void usb_set_host_suspended(bool v) { g_suspended = v; }
}  // namespace hal::host

namespace hal::usb {
bool msc_start() {
  g_starts++;
  g_saw_fs = fs::mounted();
  g_saw_wifi = net::joined();
  if (g_fail_next) {
    g_fail_next = false;
    g_state = Msc::Error;
    return false;
  }
  g_state = Msc::Waiting;
  return true;
}
Msc msc_state() { return g_state; }
bool msc_host_suspended() { return g_suspended; }
[[noreturn]] void msc_stop_and_restart() {
  g_stops++;
  if (g_stop_hook) g_stop_hook();
  fprintf(stderr, "[host] msc_stop_and_restart\n");
  exit(0);
}
}  // namespace hal::usb
