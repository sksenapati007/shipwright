// Diagnostics: the bring-up shell (plan 1F, boot flow 2.8 steps 2-6). The image boots straight into this screen.
// Shows what the board reports (controller, battery, RTC, SD, heap, NVS, version, bank), runs the boot self-test,
// is a key tester (each key lights while pressed) and times the four refresh tiers (hold Ok).
// Portable: all hardware access goes through hal/*, so the same code runs in the host tests and the simulator.
#pragma once
#include <stdint.h>

#include "display/policy.h"
#include "input/keys.h"
#include "sys/selftest.h"
#include "ui/widgets.h"

namespace apps {

enum class Flow : uint8_t {
  Run,      // keep calling loop_once()
  Restart,  // the other bank is now selected (or a restart is wanted): the caller calls hal::power::restart()
};

enum class SelfTest : uint8_t { Pending, Passed, Failed };

class Diagnostics {
 public:
  using LogFn = void (*)(const char* line);  // one call per log line, no trailing newline
  void set_log(LogFn f) { log_ = f; }

  // ---- embedded mode (Phase 2 shell, apps/shell.*): the shell owns the loop, the keys and the display policy ----
  // The shared policy replaces the private one. boot() draws the first frame with `fn` instead of the diagnostics page
  // and reads the display config from `cfg` right after the card is mounted (the shell loads settings there).
  void embed(display::Policy* shared, void (*boot_draw)(), display::Config (*cfg)()) {
    pol_ = shared;
    boot_draw_ = boot_draw;
    cfg_fn_ = cfg;
  }
  // Optional (Phase 9.5 C1, quiet clock wake): the first frame is drawn without a flash. `baseline` draws into fb() the frame
  // that is on the glass and returns true when it is known; boot() then seeds the display with it (hal/display_seed.h)
  // and shows the first frame as Fast. `done` is told which tier was shown. Without a baseline (or a first boot of this
  // version, or an inverted display) the first frame stays Deep/Clean as before. Call after embed().
  struct FirstFrame {
    bool (*baseline)() = nullptr;
    void (*done)(hal::display::Mode shown, bool drawn) = nullptr;
  };
  void set_first_frame(const FirstFrame& f) { ff_ = f; }
  bool selftest_pending() const { return st_ == SelfTest::Pending; }
  // The deferred self-test checks (key-stuck window, confirm). Restart = the other bank was selected.
  Flow selftest_step(uint8_t raw, uint32_t now);
  // True when the raw key mask changed (the key tester lights keys): the caller redraws.
  bool track(uint8_t raw);
  // One debounced key event. Returns true when the page needs a redraw. Hold Ok times the refresh tiers.
  bool on_event(const input::Event& e);
  bool failed_screen() const { return fail_screen_; }
  static int page();  // 0 Diagnostics, 1 Power, 2 Tilt test

  // Boot flow steps 2-6. Step 1 (power rails, USB PHY restore, Serial) is device-only and lives in main.cpp.
  Flow boot();
  // One pass of the main loop: poll keys, run the deferred self-test checks, redraw when something changed.
  Flow loop_once();

  SelfTest self_test() const { return st_; }
  const sys::selftest::Verdict& verdict() const { return verdict_; }
  bool tiers_run() const { return tiers_done_; }
  uint32_t tier_busy_ms(int i) const { return tier_ms_[i & 3]; }
  // Draws the current screen into hal::display::fb() without refreshing (tests, simulator screenshots).
  void draw();
  display::Policy& policy() { return *pol_; }

 private:
  void logf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  sys::selftest::Probes probes(uint8_t stuck) const;
  void log_probes(const sys::selftest::Probes& p);
  Flow fail(const sys::selftest::Verdict& v);
  void run_tiers();

  LogFn log_ = nullptr;
  display::Policy own_policy_;
  display::Policy* pol_ = &own_policy_;
  void (*boot_draw_)() = nullptr;
  display::Config (*cfg_fn_)() = nullptr;
  FirstFrame ff_;
  input::Keys keys_;
  sys::selftest::KeyWatch watch_;
  sys::selftest::Verdict verdict_{false, sys::selftest::Reason::None, "pending"};
  SelfTest st_ = SelfTest::Pending;
  bool panel_ok_ = false, first_refresh_ok_ = false, fault_ = false;
  uint32_t boot_ms_ = 0;
  uint8_t shown_mask_ = 0;
  input::Event last_event_;
  bool have_event_ = false;
  bool tiers_done_ = false;
  uint32_t tier_ms_[4] = {0, 0, 0, 0};
  bool fail_screen_ = false;
  bool fail_switching_ = false;  // the other bank was selected; a restart follows
  bool sd_ok_ = false;
};

// Settings > Display > "Calibrate fast ink" (plan 2.5). Times the four refresh tiers, stores them as the expected busy
// times, then shows a sharpness sample and asks "Sharp?". Yes sets disp.fast=1, No (or Back) leaves disp.fast=0.
// It runs on its own display policy so the shell's tier mapping is untouched; the new disp.* values apply at the next
// boot. SSD1677: only the stock OTP tiers are timed (no LUT blob in this task). UC8179/UC8279: same.
class Calibration {
 public:
  enum class Stage : uint8_t { Intro, Ask, Result, Aborted };
  void begin();
  Stage stage() const { return stage_; }
  // Intro: Ok runs the measurement (blocking), Back leaves. Ask: the Yes/No dialog. Result/Aborted: any key leaves.
  void key(input::Key k, bool held);
  void draw(ui::Canvas& c);
  bool done() const { return done_; }
  bool fast_enabled() const { return fast_on_; }
  const char* message() const { return msg_; }
  uint32_t busy_ms(int tier) const { return ms_[tier & 3]; }

 private:
  void run();
  void abort(const char* why);
  Stage stage_ = Stage::Intro;
  bool done_ = false, fast_on_ = false;
  const char* msg_ = "";
  uint32_t ms_[4] = {0, 0, 0, 0};
  ui::Dialog dlg_;
  display::Policy pol_;
};

}  // namespace apps
