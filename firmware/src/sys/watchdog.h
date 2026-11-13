// Watchdog feed hook (plan 2.4). Portable code that blocks for a while (the refresh-tier timing in Diagnostics and
// Calibration) calls sys::watchdog::feed(); the device installs the real feed in main.cpp, the host does nothing.
#pragma once

namespace sys {
namespace watchdog {
void set_feed(void (*fn)());
void feed();
}  // namespace watchdog
}  // namespace sys
