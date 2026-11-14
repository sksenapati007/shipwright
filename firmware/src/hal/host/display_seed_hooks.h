// Test hooks for hal::display::seed_baseline() on the host. Host only.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::host {
void display_reset();                        // a deep-sleep reboot: both frame buffers white, panel asleep, calls cleared
int display_seed_calls();                    // seed_baseline() calls since display_reset()
const uint8_t* display_seeded_frame();       // copy of fb() taken by the last call (48,000 bytes), null before any call
}  // namespace hal::host
