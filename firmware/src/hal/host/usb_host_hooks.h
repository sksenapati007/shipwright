// Extra host-only test hooks for the usb HAL (hooks.h is frozen shared; these live beside usb_host.cpp). Host only.
#pragma once
#include "hal/usb.h"

namespace hal::host {
// Next msc_start() fails (returns false, state Error). Cleared by usb_reset().
void usb_fail_next_start(bool v);
// Snapshot taken inside the last msc_start(): was the filesystem still mounted / Wi-Fi still joined?
bool usb_start_saw_fs_mounted();
bool usb_start_saw_wifi_joined();
int usb_start_count();
// msc_stop_and_restart() count. With a hook set, the hook runs instead of exit() (it may longjmp out of the noreturn
// call); without one the process exits as before.
int usb_stop_count();
void usb_set_stop_hook(void (*fn)());
}  // namespace hal::host
