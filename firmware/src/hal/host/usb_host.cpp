// Host usb: a state script driven through hooks.
#include <stdio.h>
#include <stdlib.h>

#include "hal/host/hooks.h"

namespace {
hal::usb::Msc g_state = hal::usb::Msc::Idle;
bool g_suspended = false;
}

namespace hal::host {
void usb_reset() {
  g_state = usb::Msc::Idle;
  g_suspended = false;
}
void usb_set_state(usb::Msc s) { g_state = s; }
void usb_set_host_suspended(bool v) { g_suspended = v; }
}  // namespace hal::host

namespace hal::usb {
bool msc_start() {
  g_state = Msc::Waiting;
  return true;
}
Msc msc_state() { return g_state; }
bool msc_host_suspended() { return g_suspended; }
[[noreturn]] void msc_stop_and_restart() {
  fprintf(stderr, "[host] msc_stop_and_restart\n");
  exit(0);
}
}  // namespace hal::usb
