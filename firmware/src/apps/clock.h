// Clock app (plan Phase 7A): three faces (digital, analog, agenda) on the Shipwright chrome, one refresh per minute.
//  - The minute tick redraws in Fast and idles (hal::power::idle only) to the next minute boundary; the first tick of a
//    new hour requests Clean. Light sleep follows the same rules as everywhere (idle() refuses it with USB power, a
//    charger or a radio); with those present the screen just lets the main loop poll keys.
//  - Left / Right switch the face (settings key clock.face, persisted); any other key leaves.
//  - Unset RTC: one "clock not set" page, no minute ticks.
//  - The agenda face lists today's events from /data/calendar.jsonl (streamed, written by Harbor) and the next pending
//    reminders from the reminder source hook below.
// Portable: hal/*, sys/*, ui/*, gfx/*.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace clock {

constexpr const char* kFaceKey = "clock.face";
constexpr const char* kCalendarPath = "/data/calendar.jsonl";
constexpr int kMaxEvents = 4;     // agenda rows for today's events
constexpr int kMaxReminders = 3;  // agenda rows for pending reminders

enum class Face : uint8_t { Digital = 0, Analog = 1, Agenda = 2 };
constexpr int kFaceCount = 3;

// Reminder hook (Phase 7F wires sys/reminders here): fills up to `max` pending reminders due at or after `now_utc`,
// soonest first, returns how many. Null source = no reminders section content.
struct Reminder {
  int64_t at;      // UTC unix seconds
  char text[48];
};
using ReminderSource = int (*)(int64_t now_utc, Reminder* out, int max);
void set_reminder_source(ReminderSource fn);

Face face();
// True while the clock screen is open: the shell must not idle-sleep it (clock mode stays on until Power).
bool keeps_awake();
void reset();  // forget state (shell::reset, tests)

namespace shell_screens {
extern const ui::Screen clock_screen;
}  // namespace shell_screens

}  // namespace clock
}  // namespace apps
