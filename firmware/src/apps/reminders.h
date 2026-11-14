// Reminders app (Phase 7F): list, add (on-screen keyboard for the title, then a date / time / repeat picker), done,
// snooze 10 min, delete; stored in /data/reminders.jsonl (sys/reminders). Due reminders reach the user as the alarm
// dialog (apps/timer.h alarmui) through sys/alarm.
// Portable: hal/*, sys/*, ui/*, gfx/*.
#pragma once
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace reminders_app {

enum class Phase : uint8_t { List, Menu, Title, Picker };
Phase phase();
int selected();            // list position (0 = the "Add reminder" row)
const char* message();     // transient note ("List full", ...)
// Picker state (tests)
struct Pick {
  int year, month, day, hour, minute;
  int rep;    // 0 none, 1 daily, 2 weekly
  int field;  // 0 year, 1 month, 2 day, 3 hour, 4 minute, 5 repeat
};
Pick pick();
void reset();
// Registers the Reminder handler on sys::alarm (alarmui::boot calls this).
void register_handler();

}  // namespace reminders_app

namespace shell {
extern const ui::Screen reminders_screen;
}  // namespace shell
}  // namespace apps
