// Idle / sleep policy (plan 2.6). Decisions are pure functions; sleep_now() runs the device sequence through the HAL.
#pragma once
#include <stdint.h>

#include "board.h"
#include "hal/power.h"

namespace sleepmgr {

constexpr uint32_t kBootGuardMs = board::NO_SLEEP_AFTER_BOOT_MS;
constexpr uint8_t kBatteryFlatPct = 3;

enum class Decision { Stay, Sleep };

struct IdleIn {
  uint32_t now_ms;
  uint32_t boot_ms;           // millis() at boot (usually 0)
  uint32_t last_activity_ms;  // last key / user event
  uint32_t timeout_min;       // setting: 2, 5, 10, 30; 0 = never
  bool usb_host;              // hal::power::usb_host()
  bool stay_awake_usb;        // setting "Stay awake on USB"
};
Decision idle_decision(const IdleIn& in);

// At wake: gauge answered and below 3 %. When the gauge does not answer this is false.
bool battery_flat(const hal::power::Batt& b);

// Resume state, kept in RTC_NOINIT memory on the device with a magic value.
constexpr uint32_t kResumeMagic = 0x53575231;  // "SWR1"
struct Resume {
  uint32_t magic;
  uint32_t screen_id;
  int32_t arg;
};
// Storage for the resume slot: RTC_NOINIT on the device (hal/esp32/resume_esp32.cpp), a plain global on the host.
extern Resume g_resume_slot;
bool resume_valid(const Resume& r);
void resume_save(uint32_t screen_id, int32_t arg);
bool resume_load(uint32_t* screen_id, int32_t* arg);  // true only when the magic matches
void resume_clear();

// Run before deep sleep: display::sleep(), fs::unmount(), then hal::power::deep_sleep(). The caller has already
// drawn the sleep screen. Device side follows CrossPoint's S3 sequence inside hal::power::deep_sleep().
[[noreturn]] void sleep_now();

}  // namespace sleepmgr
