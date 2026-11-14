// Alarm service (Phase 7F). Keeps the due times of the timer, the next reminder and the Pomodoro phase across deep
// sleep, arms the deep-sleep timer wake when the device sleeps, and tells the shell what is due. One slot per Kind.
//  - State lives in an RTC_NOINIT slot (survives deep sleep, magic + crc checked) and in NVS (survives power loss;
//    used when the RTC slot is invalid). Times are UTC unix seconds from hal::clock.
//  - An alarm stays armed until its handler's answer clears or moves it, so an unanswered dialog comes back after the
//    next wake (the dialog itself is apps/timer.cpp, alarmui).
//  - arm_for_sleep() is the only sleep-side call: it arms hal::wake and never sleeps itself. A timer wake is a
//    reboot, so the boot self-test (S5) runs as for any wake; nothing here confirms or counts a boot.
// Pomodoro (7G) plugs in through set_handler(Kind::Pomodoro, ...) and set()/clear(); no other change is needed.
// Portable: hal/* only.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace sys::alarm {

enum class Kind : uint8_t { Timer = 0, Reminder = 1, Pomodoro = 2 };
constexpr int kKinds = 3;
constexpr size_t kTextCap = 40;

struct Alarm {
  int64_t due = 0;     // UTC unix seconds
  int64_t at = 0;      // wall time the dialog names (a snoozed reminder keeps its original time); 0 = none
  uint32_t arg = 0;    // owner's id (reminder id, pomodoro phase)
  uint32_t dur_s = 0;  // timer / phase length
  char text[kTextCap] = "";
};

// RTC slot (device: RTC_NOINIT in hal/esp32/wake_esp32.cpp, host: a plain global in hal/host/wake_host.cpp).
constexpr uint32_t kRtcMagic = 0x41524D31;  // "ARM1"
struct Entry {
  uint32_t armed;
  Alarm alarm;
};
struct RtcSlot {
  uint32_t magic;
  uint32_t crc;
  Entry e[kKinds];
};
extern RtcSlot g_rtc_slot;

// What the dialog says and what each answer does. Strings are static; answer() may call set()/clear().
struct Handler {
  const char* title;                                     // dialog title
  const char* opt[2];                                    // answers; Back counts as opt[0]
  void (*message)(const Alarm& a, char* out, size_t cap);  // dialog body
  void (*answer)(const Alarm& a, int choice);            // 0 / 1
};
void set_handler(Kind k, const Handler* h);
const Handler* handler(Kind k);

// Boot: take the RTC slot when valid, else rebuild it from NVS. Cheap; call after the card is mounted or not.
void load();
// Forget everything in memory and the RTC slot (tests; NVS is left alone, use clear() to remove an alarm for good).
void reset();

bool get(Kind k, Alarm* out);  // armed?
void set(Kind k, const Alarm& a);  // arms (replaces) and persists to RTC and NVS
void clear(Kind k);

// Earliest armed alarm with due <= now / due > now.
bool next_due(int64_t now, Kind* k, Alarm* a);
bool next_future(int64_t now, Kind* k, Alarm* a);

// Before deep sleep: arms the timer wake for the earliest future alarm. False when nothing is pending or arming failed.
// ponytail: wakes delta/64 (at most 90 s) early to cover the slow RC oscillator's drift; an early wake simply idles
// until the shell's idle timeout and re-arms the rest. Upgrade path: calibrate against the BM8563 at wake.
bool arm_for_sleep(int64_t now);

const char* kind_name(Kind k);  // "timer", "reminder", "pomodoro"

}  // namespace sys::alarm
