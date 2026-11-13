// FROZEN in Phase 0 (plan 2.4).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::usb {
enum class Msc : uint8_t { Idle, Waiting, Connected, Ejected, Error };
bool msc_start();
Msc msc_state();
bool msc_host_suspended();
[[noreturn]] void msc_stop_and_restart();
}  // namespace hal::usb
