// Restricted run states (Phase 5.5b reliability): safe mode and the battery levels.
//  - Safe mode: Left+Right held (and not Back) while the device boots. Ships disabled, default display settings,
//    radios off, "Safe mode" status line. It lasts until the next boot; the Settings row restarts the device normally.
//    Back held at boot still means "boot the other bank" (S5): the chord never matches while Back is down.
//  - Battery: Low (15 %) shows one dialog; VeryLow (5 %, not charging) forces the radios off and skips fetches. The 3 %
//    flat sleep stays in sys/sleep.
// radios_blocked() is the one question the radio callers ask. Portable: HAL headers only.
#pragma once
#include <stdint.h>

#include "hal/power.h"

namespace sys {
namespace safemode {

constexpr uint8_t kLowPct = 15;
constexpr uint8_t kVeryLowPct = 5;

// True when the pressed mask is Left+Right with Back up (power may be down or up: it is the wake key).
bool chord(uint8_t raw);

bool active();
void set_active(bool on);

enum class Level : uint8_t { Normal, Low, VeryLow };
// Gauge silent or charging: Normal. 6..15 % Low, 0..5 % VeryLow.
Level battery_level(const hal::power::Batt& b);
// Hysteresis so a jittery gauge does not flap: VeryLow turns on at <= 5 % (not charging) and off at >= 8 % or when
// charging; the Low dialog is re-armed at >= 20 % or when charging.
bool very_low_next(bool current, const hal::power::Batt& b);
bool low_rearm(const hal::power::Batt& b);
void set_very_low(bool on);
bool very_low();

bool ships_enabled();    // false in safe mode
bool radios_blocked();   // safe mode or very low battery
// Status line text for the two states ("Safe mode: ships and radios off", "Battery very low: radios off"), else "".
const char* status_line();

void reset();  // tests, shell::reset

}  // namespace safemode
}  // namespace sys
