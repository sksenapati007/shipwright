#include "sys/sleep.h"

#include "hal/display.h"
#include "hal/fs.h"
#include "sys/powerlog.h"

namespace sleepmgr {

Decision idle_decision(const IdleIn& in) {
  if (in.timeout_min == 0) return Decision::Stay;
  if (in.now_ms - in.boot_ms < kBootGuardMs) return Decision::Stay;
  if (in.usb_host && in.stay_awake_usb) return Decision::Stay;
  const uint32_t idle = in.now_ms - in.last_activity_ms;  // wrap-safe
  return idle >= in.timeout_min * 60000u ? Decision::Sleep : Decision::Stay;
}

bool battery_flat(const hal::power::Batt& b) { return b.ok && b.pct < kBatteryFlatPct; }

bool resume_valid(const Resume& r) { return r.magic == kResumeMagic; }
void resume_save(uint32_t screen_id, int32_t arg) { g_resume_slot = {kResumeMagic, screen_id, arg}; }
bool resume_load(uint32_t* screen_id, int32_t* arg) {
  if (!resume_valid(g_resume_slot)) return false;
  *screen_id = g_resume_slot.screen_id;
  *arg = g_resume_slot.arg;
  return true;
}
void resume_clear() { g_resume_slot.magic = 0; }

[[noreturn]] void sleep_now() {
  hal::display::sleep();
  sys::powerlog::flush_hour();
  hal::fs::unmount();
  hal::power::deep_sleep();
}

}  // namespace sleepmgr
