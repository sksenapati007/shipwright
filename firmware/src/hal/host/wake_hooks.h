// Test hooks for hal/host/wake_host.cpp. Host only.
#pragma once
#include <stdint.h>

namespace hal::host {
void wake_reset();                 // forget the armed request and the timer-wake flag
void wake_set_timer_wake(bool v);  // the next boot "was" a timer wake
bool wake_armed();                 // arm_timer() was called since wake_reset()
uint32_t wake_armed_seconds();     // the last requested delay
}  // namespace hal::host
