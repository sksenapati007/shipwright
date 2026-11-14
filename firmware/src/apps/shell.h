// The Phase 2 shell (plan 2.4 "Loop", 2.6): boots through the bring-up flow, owns the screen stack, the debounced
// keys, the display policy, the idle timeout and the sleep sequence. main.cpp and the host tests both drive it through
// boot() / loop_once(), so the device and `drydock os` run the same code. Portable: only hal/* and portable modules.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "apps/diagnostics.h"
#include "display/policy.h"
#include "ui/screen.h"

namespace apps {
namespace shell {

enum ScreenId : uint32_t { kHome = 0, kSettings = 1, kDiagnostics = 2, kCalibration = 3, kReader = 4 };

// Boot flow 2.8 steps 2-6, then Home (or the screen a deep-sleep resume asks for). Restart = the other bank was
// selected, the caller restarts the chip.
Flow boot();
// One pass: keys, self-test, idle timeout, redraw when something changed.
Flow loop_once();
// Forget everything (tests, simulator). The next boot() starts clean.
void reset();
void set_log(Diagnostics::LogFn f);

// ---- services for the screens ----
ui::ScreenStack& stack();
Diagnostics& diag();
Calibration& calibration();
display::Policy& policy();
void push(const ui::Screen* s);
void pop();
void mark_dirty();
// The next shell draw uses Clean (a screen asking for a full refresh, e.g. the Clock on the hour); consumed by that draw.
void request_clean();
bool has_card();
// "Shipwright  12:34  87%": status line text (clock "--:--" when the RTC is not set, "?" when the gauge is silent).
void status_text(char* out, size_t cap);
// The screens, defined in home.cpp, settings.cpp and shell.cpp.
extern const ui::Screen home_screen;
extern const ui::Screen settings_screen;
extern const ui::Screen diagnostics_screen;
extern const ui::Screen calibration_screen;
extern const ui::Screen transfer_screen;
extern const ui::Screen usbdrive_screen;
extern const ui::Screen library_screen;
extern const ui::Screen now_reading_screen;  // library.cpp: Library opened on Now Reading
extern const ui::Screen dock_screen;
extern const ui::Screen weather_screen;  // weather.cpp
void weather_reset();                    // shell::reset
void library_set_open_handler(bool (*fn)(const char* path));  // Ok on a book; shell::boot wires the reader
void library_reset();
// True while USB Drive is exporting the card: the shell must not sleep then (the drive exits through its own paths).
bool usb_drive_active();
// True while the Wi-Fi transfer screen is serving: no idle sleep then (transfer_screens.cpp).
bool wifi_transfer_active();
void dock_reset();  // forget the Dock state (shell::reset)
void home_refresh();    // rescan /ships (and install the built-ins) once the card is mounted: shell::boot calls it after the mount
void home_reset();      // selection back to the first row (shell::reset)
void settings_reset();
void settings_open_reading();  // pushes Settings with the Reading group selected (Now Reading's 'settings' key)
void transfer_reset();  // releases the Transfer / USB Drive frame arena (shell::reset)
uint32_t screen_id(const ui::Screen* s);

// Settings helpers used by several screens.
void apply_layout();                  // settings keys.layout -> input::set_layout
display::Config display_config();   // from settings disp.fast / disp.clean_every
uint32_t idle_timeout_min();        // from settings sleep.idle_s (0 = never)

// Sleep sequence (2.6): draw the sleep screen in Clean, save the resume state, controller sleep, SD unmount, deep sleep.
[[noreturn]] void sleep_now(bool battery_flat = false);

}  // namespace shell
}  // namespace apps
