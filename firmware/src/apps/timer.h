// Timer + stopwatch app and the alarm dialog (Phase 7F). The X4 Classic has no buzzer or vibration motor, so an alarm
// is a modal DIALOG that stays on the e-ink until answered (the panel keeps the image across deep sleep).
//  - alarmui: the shell's side of sys/alarm. boot() registers the Timer and Reminder handlers and loads the saved alarms;
//    tick() opens the dialog for the earliest due alarm; key()/draw() drive it. Back counts as the first answer. The
//    dialog never sleeps the device itself: S5 stays with the shell (no sleep before the boot self-test finished).
//  - Timer app: set mm:ss with keys (or a preset 1/5/10/25 min), big countdown, stopwatch tab. The countdown lives in
//    sys::alarm (Kind::Timer), so it keeps running with the screen closed and across deep sleep.
// Portable: hal/*, sys/*, ui/*, gfx/*.
#pragma once
#include <stdint.h>

#include "input/keys.h"
#include "ui/screen.h"

namespace apps {
namespace alarmui {

// Registers the Timer / Reminder handlers (idempotent) and loads the alarm table. Call at shell boot.
void boot();
// True when this boot was a deep-sleep timer wake (read once in boot()).
bool woke_by_timer();
// Opens the dialog when an alarm is due and none is showing. True when the picture changed (redraw needed).
bool tick(int64_t now);
bool active();
// Dialog key (held presses are ignored). True when it consumed the key and the picture changed.
bool key(input::Key k, bool held);
// Draws the dialog over whatever is already in the framebuffer.
void draw(uint8_t* fb);
// Test / shell reset: close the dialog, forget the cached wake flag. Does not touch the alarm table.
void reset();
const char* dialog_message();  // current body text ("" when closed)

}  // namespace alarmui

namespace timer {
enum class Mode : uint8_t { Timer, Stopwatch };
Mode mode();
bool running();            // countdown armed
bool paused();
int set_seconds();         // the value shown while setting
int focus();               // 0 min, 1 sec, 2..5 presets, 6 stopwatch tab
bool stopwatch_running();
uint32_t stopwatch_ms();
void reset();              // forget app state (tests); the alarm slot is cleared by the caller
}  // namespace timer

namespace shell {
extern const ui::Screen timer_screen;
}  // namespace shell
}  // namespace apps
