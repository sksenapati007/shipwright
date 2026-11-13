// Diagnostics: the bring-up shell (plan 1F, boot flow 2.8 steps 2-6). The image boots straight into this screen.
// Shows what the board reports (controller, battery, RTC, SD, heap, NVS, version, bank), runs the boot self-test,
// is a key tester (each key lights while pressed) and times the four refresh tiers (hold Ok).
// Portable: all hardware access goes through hal/*, so the same code runs in the host tests and the simulator.
#pragma once
#include <stdint.h>

#include "display/policy.h"
#include "input/keys.h"
#include "sys/selftest.h"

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
  display::Policy& policy() { return policy_; }

 private:
  void logf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  sys::selftest::Probes probes(uint8_t stuck) const;
  void log_probes(const sys::selftest::Probes& p);
  Flow fail(const sys::selftest::Verdict& v);
  void run_tiers();

  LogFn log_ = nullptr;
  display::Policy policy_;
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

}  // namespace apps
