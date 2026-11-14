// Focus app (Phase 7G): a small todo list plus a Pomodoro timer, and a Today / This week summary of productive minutes.
//  - Todo (/data/focus_todo.jsonl): add with the on-screen keyboard, check off, delete, two-line rows. Ok on a task opens
//    a menu: start 25/5 or 50/10 (focus minutes / break minutes), check off, delete.
//  - Pomodoro: one sys::alarm slot (Kind::Pomodoro) holds the running phase, so it keeps counting with the screen closed
//    and across deep sleep. When a phase ends the alarm dialog (apps/timer.h alarmui) asks: "Focus done: <task> -
//    25 min. Take a 5 min break?" or "Break over. Start the next 25 min focus?" with Confirm / Cancel (Back counts as
//    Confirm, the alarm convention). A finished focus phase appends {task, start, minutes} to /data/focus.jsonl.
//  - Alarm arg packs the phase: bits 0-7 phase (0 focus, 1 break), 8-15 focus minutes, 16-23 break minutes.
// Portable: hal/*, sys/*, ui/*, gfx/*.
#pragma once
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace focus {

enum class Phase : uint8_t { List, Menu, Title, Running, Summary };
Phase phase();
int selected();             // list position: 0 = Add task, 1 = Summary, 2.. = tasks
const char* message();      // transient note
bool running();             // a Pomodoro phase is armed
bool in_break();            // the armed phase is a break
int minutes_left();         // whole minutes left in the armed phase, rounded up
bool summary_week();        // the summary shows This week
void reset();               // forget app state (tests); the alarm slot and files are the caller's
// Registers the Pomodoro handler on sys::alarm (the shell's alarmui::boot should call this; enter() does too).
void register_handler();

}  // namespace focus

namespace shell {
extern const ui::Screen focus_screen;
}  // namespace shell
}  // namespace apps
