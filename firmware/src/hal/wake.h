// Deep-sleep timer wake (alarms, Phase 7F). A device-private header: the frozen hal/power.h only knows the power-key
// wake. arm_timer() is called right before hal::power::deep_sleep(); a timer wake is a reboot like any other, so the
// boot self-test runs again (S5) and the shell goes through the normal boot flow.
// Host: hal/host/wake_host.cpp records the request (hal/host/wake_hooks.h); device: hal/esp32/wake_esp32.cpp.
#pragma once
#include <stdint.h>

namespace hal::wake {
// Wake the chip from deep sleep after `seconds` (at least 1). False when the request could not be armed.
bool arm_timer(uint32_t seconds);
// True when this boot was caused by that timer (read it once at boot: later light sleeps overwrite the cause).
bool timer_wake();
}  // namespace hal::wake
