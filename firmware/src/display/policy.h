// Display refresh policy (plan 2.5, S6). Pure logic over the hal::display interface; tested against the host HAL.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "hal/display.h"

namespace display {

struct Config {
  bool fast = true;                 // settings disp.fast; false = Fast is served as FastSafe, tuning off
  int clean_every = 8;              // settings disp.clean_every, 1..30
  bool invert = false;              // settings display.invert: the whole frame is inverted at present time (this class is the single choke point)
};

enum class Result : uint8_t {
  Drawn,         // a refresh reached the panel (possibly after a retry or a FastSafe redraw)
  NoChange,      // Fast requested, nothing differs from the previous frame: no panel call
  Unresponsive,  // refresh skipped because the panel is unresponsive; a key press retries
  Failed,        // the refresh and its single retry both failed; the panel is now unresponsive
};

class Policy {
 public:
  // Loads learned timings and the fault counter from NVS ns "sw_disp". Handles hal::display::fault_latched():
  // tuning disabled, faults++, three in a row -> unresponsive. A clean boot resets the counter.
  void boot(const Config& cfg);
  // Applies new settings (disp.fast, disp.clean_every) at runtime; clamps clean_every, leaves faults and learned timings alone.
  void set_config(const Config& cfg);

  const Config& config() const { return cfg_; }
  // True once the policy itself switched tuning off (busy window or latched fault); the caller persists
  // disp.fast=0 and calls ack_tuning_off().
  bool tuning_off_pending() const { return tuning_off_pending_; }
  void ack_tuning_off() { tuning_off_pending_ = false; }
  const char* last_reason() const { return reason_; }

  // Refresh. `requested` is what the screen asks for; the effective tier is in last_mode().
  Result show(hal::display::Mode requested, uint32_t* busy_ms = nullptr);
  hal::display::Mode last_mode() const { return last_mode_; }
  bool asleep() const { return asleep_; }  // the controller sleeps: the next show() re-inits it first
  bool last_was_window() const { return last_window_; }

  // A key press: clears "panel unresponsive" so the next show() tries again.
  void on_key();
  bool unresponsive() const { return unresponsive_; }
  int faults() const { return faults_; }

  // Controller deep sleep after board::PANEL_IDLE_SLEEP_MS without a refresh (0 disables). Call from the main loop.
  void tick(uint32_t idle_sleep_ms);
  // Sleep the controller now (before MCU deep sleep); keeps asleep_ consistent. A later show() wakes it.
  void sleep_now();

  // Expected busy ms per (controller, tier): 0 = not learned (no check). Persisted in NVS.
  uint32_t expected(hal::display::Ctl c, hal::display::Mode m) const;
  void set_expected(hal::display::Ctl c, hal::display::Mode m, uint32_t ms);

  // S6: lut_check, then hal::display::apply_tuning. False (and no HAL call) when the check fails.
  bool apply_tuning(const uint8_t* blob, size_t n);

 private:
  Result show_inner(hal::display::Mode requested, uint32_t* busy_ms);
  bool do_show(hal::display::Mode m, uint32_t* busy);
  void check_busy(hal::display::Mode m, uint32_t busy);
  void disable_tuning(const char* why);
  void save_faults();

  Config cfg_;
  uint32_t exp_[4][4] = {};  // [Ctl][Mode]
  int fast_since_clean_ = 0;
  int faults_ = 0;
  bool unresponsive_ = false;
  bool tuning_off_pending_ = false;
  bool asleep_ = false;
  uint32_t last_show_ms_ = 0;
  const char* reason_ = "";
  hal::display::Mode last_mode_ = hal::display::Mode::Deep;
  bool last_window_ = false;
  bool inverted_on_panel_ = false;  // the frame the panel (and hal prev()) holds is inverted
};

}  // namespace display
