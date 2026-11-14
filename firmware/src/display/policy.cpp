#include "display/policy.h"

#include <stdio.h>
#include <stdlib.h>

#include "budget.h"
#include "display/dirty.h"
#include "display/limits.h"
#include "display/lut_check.h"
#include "hal/clock.h"
#include "hal/kv.h"
#include "sys/powerlog.h"

namespace display {
namespace L = limits;
using hal::display::Mode;

namespace {
constexpr const char* kNs = "sw_disp";

void exp_key(hal::display::Ctl c, Mode m, char* out) { snprintf(out, 16, "e%u_%u", (unsigned)c, (unsigned)m); }

int clamp_clean(int v) { return v < L::CLEAN_EVERY_MIN ? L::CLEAN_EVERY_MIN : v > L::CLEAN_EVERY_MAX ? L::CLEAN_EVERY_MAX : v; }
}  // namespace

void Policy::set_config(const Config& cfg) {
  cfg_ = cfg;
  cfg_.clean_every = clamp_clean(cfg_.clean_every);
}

void Policy::boot(const Config& cfg) {
  cfg_ = cfg;
  cfg_.clean_every = clamp_clean(cfg_.clean_every);
  for (int c = 0; c < 4; c++)
    for (int m = 0; m < 4; m++) {
      char key[16], val[16];
      exp_key((hal::display::Ctl)c, (Mode)m, key);
      exp_[c][m] = hal::kv::get(kNs, key, val, sizeof(val)) ? (uint32_t)strtoul(val, nullptr, 10) : 0;
    }
  char v[16];
  faults_ = hal::kv::get(kNs, "faults", v, sizeof(v)) ? atoi(v) : 0;
  fast_since_clean_ = 0;
  unresponsive_ = false;
  asleep_ = true;  // the host HAL starts with the panel asleep; show() re-inits seamlessly
  if (hal::display::fault_latched()) {
    faults_++;
    save_faults();
    disable_tuning("previous boot ended in a display deadline");
    if (faults_ >= L::FAULTS_UNRESPONSIVE) {
      unresponsive_ = true;
      reason_ = "panel unresponsive: repeated display deadlines";
    }
  } else if (faults_ != 0) {
    faults_ = 0;
    save_faults();
  }
}

void Policy::save_faults() {
  char v[16];
  snprintf(v, sizeof(v), "%d", faults_);
  hal::kv::set(kNs, "faults", v);
}

void Policy::disable_tuning(const char* why) {
  reason_ = why;
  if (cfg_.fast) tuning_off_pending_ = true;
  cfg_.fast = false;
}

uint32_t Policy::expected(hal::display::Ctl c, Mode m) const { return exp_[(unsigned)c & 3][(unsigned)m & 3]; }

void Policy::set_expected(hal::display::Ctl c, Mode m, uint32_t ms) {
  exp_[(unsigned)c & 3][(unsigned)m & 3] = ms;
  char key[16], val[16];
  exp_key(c, m, key);
  snprintf(val, sizeof(val), "%lu", (unsigned long)ms);
  hal::kv::set(kNs, key, val);
}

void Policy::on_key() { unresponsive_ = false; }

bool Policy::apply_tuning(const uint8_t* blob, size_t n) {
  LutVerdict v = lut_check(hal::display::info().ctl, blob, n);
  if (v != LutVerdict::Ok) {
    reason_ = lut_verdict_name(v);
    return false;
  }
  return hal::display::apply_tuning(blob, n);
}

bool Policy::do_show(Mode m, uint32_t* busy) {
  last_mode_ = m;
  last_window_ = false;
  bool ok = hal::display::show(m, busy);
  asleep_ = false;
  last_show_ms_ = hal::clock::millis();
  if (ok) sys::powerlog::note_refresh((int)m);
  return ok;
}

void Policy::check_busy(Mode m, uint32_t busy) {
  uint32_t e = expected(hal::display::info().ctl, m);
  if (e == 0) return;
  if (busy < e / L::BUSY_LOW_DIV || busy > e * L::BUSY_HIGH_MUL) disable_tuning("refresh busy time outside the expected window");
}

static void invert_fb() {
  uint8_t* f = hal::display::fb();
  for (size_t i = 0; i < budget::FB_BYTES; i++) f[i] = (uint8_t)~f[i];
}

// Invert colours happens here and nowhere else: the app's buffer stays in logical colours, the panel (and the HAL's
// prev(), which dirty_box compares against) holds the inverted frame. A change of the setting forces one Clean.
Result Policy::show(Mode requested, uint32_t* busy_ms) {
  const bool inv = cfg_.invert;
  if (inv != inverted_on_panel_ && (requested == Mode::Fast || requested == Mode::FastSafe)) requested = Mode::Clean;
  if (inv) invert_fb();
  Result r = show_inner(requested, busy_ms);
  if (inv) invert_fb();
  if (r == Result::Drawn) inverted_on_panel_ = inv;
  return r;
}

Result Policy::show_inner(Mode requested, uint32_t* busy_ms) {
  uint32_t busy = 0;
  if (busy_ms) *busy_ms = 0;
  if (unresponsive_) return Result::Unresponsive;

  Mode m = requested;
  if (m == Mode::Fast && !cfg_.fast) m = Mode::FastSafe;
  const bool fastish = (m == Mode::Fast || m == Mode::FastSafe);
  if (fastish && fast_since_clean_ >= cfg_.clean_every) m = Mode::Clean;

  bool ok;
  if (m == Mode::Fast) {
    Box b = dirty_box(hal::display::fb(), hal::display::prev());
    if (b.empty()) return Result::NoChange;
    if (use_window(b)) {
      last_mode_ = Mode::Fast;
      ok = hal::display::show_window(b.x, b.y, b.w, b.h, &busy);
      last_window_ = true;
      asleep_ = false;
      last_show_ms_ = hal::clock::millis();
      if (ok) sys::powerlog::note_refresh((int)Mode::Fast);
    } else {
      m = Mode::FastSafe;
      ok = do_show(m, &busy);
    }
  } else {
    ok = do_show(m, &busy);
  }

  if (!ok) {
    // One retry: controller sleep, re-init, Deep.
    hal::display::sleep();
    bool began = hal::display::begin(false);
    ok = began && do_show(Mode::Deep, &busy);
    if (!ok) {
      unresponsive_ = true;
      reason_ = "panel unresponsive: refresh failed twice";
      if (busy_ms) *busy_ms = busy;
      return Result::Failed;
    }
    fast_since_clean_ = 0;
    if (busy_ms) *busy_ms = busy;
    return Result::Drawn;
  }

  if (m == Mode::Clean || m == Mode::Deep) fast_since_clean_ = 0;
  else fast_since_clean_++;

  if (busy_ms) *busy_ms = busy;
  const bool was_fast = cfg_.fast;
  check_busy(m, busy);
  if (was_fast && !cfg_.fast && requested == Mode::Fast && (m == Mode::Fast || m == Mode::FastSafe)) {
    // Redraw in FastSafe: the tuned frame may be bad.
    // ponytail: redraw only for Fast-tier frames, a slow Deep/Clean needs no redraw; widen if on-device data says otherwise.
    uint32_t b2 = 0;
    if (do_show(Mode::FastSafe, &b2)) {
      fast_since_clean_++;
      if (busy_ms) *busy_ms = busy + b2;
    }
  }
  return Result::Drawn;
}

void Policy::tick(uint32_t idle_sleep_ms) {
  if (idle_sleep_ms == 0 || asleep_) return;
  if (hal::clock::millis() - last_show_ms_ >= idle_sleep_ms) {
    hal::display::sleep();
    asleep_ = true;
  }
}

void Policy::sleep_now() {
  if (asleep_) return;
  hal::display::sleep();
  asleep_ = true;
}

}  // namespace display
