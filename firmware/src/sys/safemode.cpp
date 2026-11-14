#include "sys/safemode.h"

#include "hal/input.h"

namespace sys {
namespace safemode {
namespace {
bool g_active = false, g_very_low = false;
}

bool chord(uint8_t raw) {
  const uint8_t both = hal::input::Left | hal::input::Right;
  return (raw & both) == both && !(raw & hal::input::Back);
}

bool active() { return g_active; }
void set_active(bool on) { g_active = on; }

Level battery_level(const hal::power::Batt& b) {
  if (!b.ok || b.charging) return Level::Normal;
  if (b.pct <= kVeryLowPct) return Level::VeryLow;
  if (b.pct <= kLowPct) return Level::Low;
  return Level::Normal;
}
bool very_low_next(bool current, const hal::power::Batt& b) {
  if (!b.ok) return current;
  if (b.charging) return false;
  if (current) return b.pct < kVeryLowPct + 3;
  return b.pct <= kVeryLowPct;
}
bool low_rearm(const hal::power::Batt& b) { return b.ok && (b.charging || b.pct >= kLowPct + 5); }
void set_very_low(bool on) { g_very_low = on; }
bool very_low() { return g_very_low; }

bool ships_enabled() { return !g_active; }
bool radios_blocked() { return g_active || g_very_low; }

const char* status_line() {
  if (g_active) return "Safe mode: ships and radios off";
  if (g_very_low) return "Battery very low: radios off";
  return "";
}

void reset() { g_active = g_very_low = false; }

}  // namespace safemode
}  // namespace sys
