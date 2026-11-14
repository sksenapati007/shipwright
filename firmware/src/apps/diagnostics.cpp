#include "apps/diagnostics.h"

#include "apps/sysui.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "gfx/target.h"
#include "display/limits.h"
#include "hal/clock.h"
#include "hal/clock_probe.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/input.h"
#include "hal/kv.h"
#include "hal/ota.h"
#include "hal/power.h"
#include "hal/display_seed.h"
#include "sys/bootcommit.h"
#include "sys/perf.h"
#include "sys/powerlog.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "sys/tilt.h"
#include "sys/watchdog.h"
#include "version.h"

namespace apps {
namespace {

using hal::display::Mode;
namespace I = hal::input;

const char* ctl_name(hal::display::Ctl c) {
  switch (c) {
    case hal::display::Ctl::SSD1677: return "SSD1677";
    case hal::display::Ctl::UC8179: return "UC8179";
    case hal::display::Ctl::UC8279: return "UC8279";
    default: return "unknown";
  }
}
const char* mode_name(int i) {
  static const char* n[4] = {"Deep", "Clean", "FastSafe", "Fast"};
  return n[i & 3];
}
const Mode kTiers[4] = {Mode::Deep, Mode::Clean, Mode::FastSafe, Mode::Fast};

struct KeyBox {
  uint8_t bit;
  const char* label;
};
const KeyBox kKeys[7] = {{I::Back, "Back"},   {I::Ok, "Ok"},       {I::Left, "Left"}, {I::Right, "Right"},
                         {I::Prev, "Prev"},   {I::Next, "Next"},   {I::Power, "Power"}};

const char* key_name(input::Key k) {
  switch (k) {
    case input::Key::Back: return "Back";
    case input::Key::Ok: return "Ok";
    case input::Key::Left: return "Left";
    case input::Key::Right: return "Right";
    case input::Key::Prev: return "Prev";
    case input::Key::Next: return "Next";
    case input::Key::Power: return "Power";
    default: return "none";
  }
}

const char* running_bank() {
  static char label[8];
  hal::ota::Bank b[2];
  const int n = hal::ota::banks(b);
  for (int i = 0; i < n && i < 2; i++)
    if (b[i].running) {
      snprintf(label, sizeof label, "%s", b[i].label);
      return label;
    }
  return "?";
}

constexpr uint32_t KB = 1024;

// Diagnostics page: 0 = the system page, 1 = Power. Hold Right opens Power, hold Left returns (a short press stays a
// key-tester press).
// ponytail: file-static (diagnostics.h is not part of the power task); upgrade path: a page_ member next to tiers_done_.
int g_page = 0;

void hms(char* out, size_t cap, uint32_t ms) {
  const uint32_t s = ms / 1000;
  snprintf(out, cap, "%lu:%02lu:%02lu", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
}

}  // namespace

void Diagnostics::logf(const char* fmt, ...) {
  if (!log_) return;
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  log_(buf);
}

sys::selftest::Probes Diagnostics::probes(uint8_t stuck) const {
  sys::selftest::Probes p{};
  p.panel_ok = panel_ok_;
  p.first_refresh_ok = first_refresh_ok_;
  // A single latched deadline fault from the previous boot is not a self-test failure (it would switch a confirmed image to
  // the other firmware); only repeated ones count (plan 2.5: three in a row = "panel unresponsive").
  p.display_fault = fault_ && pol_->faults() >= display::limits::FAULTS_UNRESPONSIVE;
  p.rtc_ok = hal::clock::rtc_present();  // the chip ACKs; a lost time (VL flag) is "Clock not set", not a failure
  p.gauge_ok = hal::power::battery().ok;  // BatteryMonitor answers only when the CW2017 at 0x63 responds
  p.stuck_keys = stuck;
  p.heap_internal = hal::power::heap_free();
  p.psram_free = hal::power::psram_free();
  return p;
}

void Diagnostics::log_probes(const sys::selftest::Probes& p) {
  logf("selftest probe panel: %s", p.panel_ok ? "ok" : "FAIL");
  logf("selftest probe refresh: %s", (p.first_refresh_ok && !p.display_fault) ? "ok" : "FAIL");
  if (fault_ && !p.display_fault) logf("selftest probe refresh: latched fault from the previous boot ignored (%d of %d)", pol_->faults(), display::limits::FAULTS_UNRESPONSIVE);
  logf("selftest probe rtc: %s", p.rtc_ok ? "ok" : "FAIL");
  logf("selftest probe gauge: %s", p.gauge_ok ? "ok" : "FAIL");
  logf("selftest probe keys: pending (%lu ms window)", (unsigned long)sys::selftest::KEY_STUCK_MS);
  logf("selftest probe heap: %lu bytes free", (unsigned long)p.heap_internal);
  logf("selftest probe psram: %lu bytes free", (unsigned long)p.psram_free);
}

Flow Diagnostics::boot() {
  boot_ms_ = hal::clock::millis();
  logf("boot: Shipwright %s %s bank %s", version::VERSION, version::BOARD_TAG, running_bank());

  // Step 2: Back held or three unconfirmed boots selects the other bank.
  if (sys::bootcommit::on_boot() == sys::bootcommit::Action::Restart) {
    logf("boot: other bank selected, restarting");
    return Flow::Restart;
  }
  if (sys::bootcommit::boot_try_write_failed()) logf("boot: sw.boot_try write FAILED (NVS full?); rollback relies on the bootloader and Back at boot");
  g_page = 0;
  keys_.set_wake_hold((hal::input::raw() & I::Power) != 0);
  watch_.reset(true);

  // Step 3: display. A first boot of this version gets a Deep refresh, later boots a Clean one.
  // ponytail: always a full begin(false), never the seamless re-begin; seamless needs the deep-sleep wake path
  // from Phase 2, Clean is the closest safe equivalent.
  if (!hal::fs::mounted()) hal::fs::mount();
  sd_ok_ = hal::fs::mounted();
  const display::Config cfg = cfg_fn_ ? cfg_fn_() : display::Config();
  fault_ = hal::display::fault_latched();
  pol_->boot(cfg);
  panel_ok_ = hal::display::begin(false) && hal::display::info().probe_ok;
  logf("display: %s ver_id=0x%02x probe=%s%s", ctl_name(hal::display::info().ctl), hal::display::info().ver_id,
       panel_ok_ ? "ok" : "FAIL", fault_ ? " fault-latched" : "");

  char shown[16] = "";
  const bool first = !(hal::kv::get("sw", "shown_ver", shown, sizeof shown) && !strcmp(shown, version::VERSION));
  if (panel_ok_) {
    // Phase 9.5 C1: a caller that knows the frame on the glass seeds the display with it and gets a Fast first frame.
    bool seeded = false;
    if (ff_.baseline && !first && !pol_->config().invert && !pol_->unresponsive() && ff_.baseline())
      seeded = hal::display::seed_baseline();
    if (boot_draw_) boot_draw_();
    else draw();
    const Mode want = seeded ? Mode::Fast : first ? Mode::Deep : Mode::Clean;
    const display::Result r = pol_->show(want);
    // NoChange (Fast with a frame equal to the one on the glass): nothing was driven, nothing can have hung.
    first_refresh_ok_ = r == display::Result::Drawn || (seeded && r == display::Result::NoChange);
    if (ff_.done) ff_.done(pol_->last_mode(), r == display::Result::Drawn);
    logf("display: first refresh %s (%s), %lu faults", first_refresh_ok_ ? "ok" : "FAIL",
         seeded ? "Fast" : first ? "Deep" : "Clean", (unsigned long)pol_->faults());
    if (first_refresh_ok_ && first) hal::kv::set("sw", "shown_ver", version::VERSION);
  }

  // Step 4: self-test. The key-stuck probe needs KEY_STUCK_MS of observation, so it completes in loop_once().
  const sys::selftest::Probes p = probes(0);
  log_probes(p);
  const sys::selftest::Verdict v = sys::selftest::evaluate(p);
  if (!v.pass) return fail(v);
  return Flow::Run;
}

Flow Diagnostics::fail(const sys::selftest::Verdict& v) {
  verdict_ = v;
  st_ = SelfTest::Failed;
  logf("selftest result: FAIL (%s)", v.text);
  fail_screen_ = true;
  // Select the other bank first, so the screen can say what happens next; the caller restarts afterwards.
  const bool restart = sys::bootcommit::on_selftest_fail(v.text) == sys::bootcommit::Action::Restart;
  fail_switching_ = restart;
  if (panel_ok_) {  // 6: show the reason when the panel works
    draw();
    pol_->on_key();
    pol_->show(Mode::Clean);
  }
  logf(restart ? "selftest: other bank selected, restarting" : "selftest: no valid other bank, staying");
  return restart ? Flow::Restart : Flow::Run;
}

void Diagnostics::run_tiers() {
  logf("tiers: timing the four refresh tiers");
  for (int i = 0; i < 4; i++) {
    sys::watchdog::feed();  // each tier can take up to its 15 s deadline; the task watchdog is 30 s
    draw();
    gfx::Target t(hal::display::fb());
    // A band that flips each frame so even Fast has something to draw.
    if (i % 2 == 0) t.fill(ui::layout::MARGIN, ui::layout::DIAG_BAND_Y, ui::layout::CONTENT_W, ui::layout::DIAG_BAND_H, gfx::Ink::Black);
    else t.frame(ui::layout::MARGIN, ui::layout::DIAG_BAND_Y, ui::layout::CONTENT_W, ui::layout::DIAG_BAND_H, 3);
    uint32_t ms = 0;
    pol_->on_key();
    pol_->show(kTiers[i], &ms);
    tier_ms_[i] = ms;
    logf("tiers: %s %lu ms", mode_name(i), (unsigned long)ms);
  }
  tiers_done_ = true;
}

Flow Diagnostics::selftest_step(uint8_t raw, uint32_t now) {
  if (st_ != SelfTest::Pending) return Flow::Run;
  const sys::selftest::Verdict v = sys::selftest::evaluate(probes(watch_.feed(raw, now)));
  if (!v.pass) return fail(v);
  if (now - boot_ms_ >= sys::selftest::KEY_STUCK_MS) {
    verdict_ = v;
    st_ = SelfTest::Passed;
    logf("selftest probe keys: ok");
    logf("selftest result: PASS");
    sys::bootcommit::confirm();
  }
  return Flow::Run;
}

bool Diagnostics::track(uint8_t raw) {
  if (raw == shown_mask_) return false;
  shown_mask_ = raw;
  return true;
}

int Diagnostics::page() { return g_page; }

bool Diagnostics::on_event(const input::Event& e) {
  if (e.key == input::Key::None) return false;
  last_event_ = e;
  have_event_ = true;
  fail_screen_ = false;
  if (e.held && e.key == input::Key::Right && g_page < 2) g_page++;   // 0 Diagnostics, 1 Power, 2 Tilt test
  else if (e.held && e.key == input::Key::Left && g_page > 0) g_page--;
  logf("key: %s%s", key_name(e.key), e.held ? " held" : "");
  if (e.key == input::Key::Ok && e.held) run_tiers();
  return true;
}

Flow Diagnostics::loop_once() {
  const uint32_t now = hal::clock::millis();
  const uint8_t raw = hal::input::raw();
  const input::Event e = keys_.poll(raw, now);
  bool dirty = raw != shown_mask_;
  if (raw) pol_->on_key();
  if (e.key != input::Key::None) dirty |= on_event(e);

  if (st_ == SelfTest::Pending) {
    const Flow f = selftest_step(raw, now);
    if (st_ == SelfTest::Failed) return f;
    if (st_ == SelfTest::Passed) dirty = true;
  }

  if (e.key == input::Key::Power && e.held) {
    // 2.6 / S6 sleep sequence: controller sleep, SD shutdown, then MCU deep sleep.
    pol_->sleep_now();
    hal::fs::unmount();
    hal::power::deep_sleep();
  }

  if (dirty) {
    shown_mask_ = raw;
    draw();
    pol_->show(Mode::Fast);
  }
  pol_->tick(board::PANEL_IDLE_SLEEP_MS);
  return Flow::Run;
}

// Power page: same direct-draw rationale as draw() below (Diagnostics must not depend on the display-list arena).
namespace {
// Diagnostics > Tilt test (session 1): the numbers to tune tilt-to-turn, readable on the device without a cable.
void draw_tilt() {
  using gfx::Font;
  namespace L = ui::layout;
  namespace S = sys::tilt::service;
  const int M = L::MARGIN;
  gfx::Target t(hal::display::fb());
  t.clear();
  ui::chrome::Painter chrome(hal::display::fb());
  sysui::top_bar(chrome, "Tilt test");
  sysui::hint_bar(chrome, "back", "", "power", "");
  const S::Stats st = S::stats();
  const sys::tilt::Config c = S::detector().config();
  char buf[96];
  int y = L::TOP_H + L::DIAG_TOP;
  const int step = L::DIAG_STEP + 10, vx = L::DIAG_VALUE_X + 40;  // Body labels are wider than the Small ones
  auto row = [&](const char* label, const char* value) {
    t.text(M, y, label, Font::Body);
    t.text(vx, y, value, Font::Body);
    y += step;
  };
  row("Sensor", st.state == 1 ? "QMI8658 on" : st.state == -1 ? "not found" : st.state == -2 ? "wake failed" : "starting");
  snprintf(buf, sizeof buf, "%+.0f deg", st.lateral);
  row("Sideways", buf);
  snprintf(buf, sizeof buf, "%+.0f deg", st.from_rest);
  row("From rest", buf);
  snprintf(buf, sizeof buf, "%+.0f deg", st.last_peak);
  row("Last peak", buf);
  snprintf(buf, sizeof buf, "next %lu   back %lu", (unsigned long)st.next, (unsigned long)st.prev);
  row("Gestures", buf);
  snprintf(buf, sizeof buf, "%.0f deg in %lu ms", c.threshold_deg, (unsigned long)c.max_gesture_ms);
  row("Needs", buf);
  y += 12;
  t.text(M, y, "Hold the device as for reading.", Font::Small);
  y += 28;
  t.text(M, y, "Tilt the right edge down, then the left.", Font::Small);
  y += 28;
  t.text(M, y, "Tell us the peaks and the gesture counts.", Font::Small);
}

void draw_power() {
  using gfx::Font;
  namespace L = ui::layout;
  const int M = L::MARGIN;
  gfx::Target t(hal::display::fb());
  t.clear();
  sys::powerlog::poll();
  char buf[96], a[16], b[16], c[16];
  ui::chrome::Painter chrome(hal::display::fb());
  sysui::top_bar(chrome, "Power");
  sysui::hint_bar(chrome, "back", "", "diag", "hold: tilt");

  int y = L::TOP_H + L::DIAG_TOP;
  const int step = L::DIAG_STEP, vx = L::DIAG_VALUE_X;
  auto row = [&](const char* label, const char* value) {
    t.text(M, y, label, Font::Small);
    t.text(vx, y, value, Font::Small);
    y += step;
  };
  const hal::power::Batt bt = hal::power::battery();
  if (bt.ok) snprintf(buf, sizeof buf, "%u%%   %u mV   %s", bt.pct, bt.mv, bt.charging ? "charging" : "not charging");
  else snprintf(buf, sizeof buf, "gauge not answering");
  row("Battery", buf);
  const int drop = sys::powerlog::drop_per_hour_x10();
  if (drop < 0) snprintf(buf, sizeof buf, "collecting (%d samples)", sys::powerlog::sample_count());
  else snprintf(buf, sizeof buf, "%d.%d %% per hour", drop / 10, drop % 10);
  row("Drop", buf);
  if (drop > 0 && bt.ok && !bt.charging) snprintf(buf, sizeof buf, "about %d h left", bt.pct * 10 / drop);
  else snprintf(buf, sizeof buf, "unknown");
  row("Estimate", buf);

  const sys::powerlog::Totals& tt = sys::powerlog::totals();
  hms(a, sizeof a, tt.active_ms);
  hms(b, sizeof b, tt.light_ms);
  hms(c, sizeof c, tt.deep_ms);
  snprintf(buf, sizeof buf, "%s", a);
  row("Active", buf);
  snprintf(buf, sizeof buf, "%s", b);
  row("Light", buf);
  snprintf(buf, sizeof buf, "%s", c);
  row("Deep", buf);
  hms(a, sizeof a, tt.wifi_ms);
  hms(b, sizeof b, tt.ble_ms);
  snprintf(buf, sizeof buf, "Wi-Fi %s   BLE %s", a, b);
  row("Radios", buf);
  snprintf(buf, sizeof buf, "Deep %lu  Clean %lu  Safe %lu  Fast %lu", (unsigned long)tt.refresh[0],
           (unsigned long)tt.refresh[1], (unsigned long)tt.refresh[2], (unsigned long)tt.refresh[3]);
  row("Refreshes", buf);
  snprintf(buf, sizeof buf, "%d MHz   boosts %lu", sys::perf::mhz(), (unsigned long)sys::perf::boosts_started());
  row("CPU", buf);
  if (sys::powerlog::light_sleep_allowed_now()) snprintf(buf, sizeof buf, "allowed");
  else snprintf(buf, sizeof buf, "off: %s", hal::power::usb_host() ? "USB host" : "radio on");
  row("Idle sleep", buf);
}
}  // namespace

// ponytail: draws straight into the framebuffer (not ui::DisplayList), because Diagnostics and its self-test failure
// screen run during boot and rollback decisions and must not depend on a PSRAM display-list arena; upgrade path: build
// the page through ui::DisplayList once the boot path guarantees PSRAM, keeping this direct path for the failure screen.
void Diagnostics::draw() {
  using gfx::Font;
  using gfx::Ink;
  namespace L = ui::layout;
  const int M = L::MARGIN;
  gfx::Target t(hal::display::fb());
  t.clear();

  if (fail_screen_) {
    t.text(M, L::DIAG_FAIL_TOP, "Self-test failed", Font::Bold);
    t.hline(M, L::DIAG_FAIL_TOP + 34, L::CONTENT_W, 2);
    t.text(M, L::DIAG_FAIL_TOP + 56, verdict_.text, Font::Body);
    t.text(M, L::DIAG_FAIL_TOP + 106, fail_switching_ ? "Switching to the other firmware." : "No other bootable firmware.", Font::Small);
    t.text(M, L::DIAG_FAIL_TOP + 132, fail_switching_ ? "The device restarts now." : "Staying on this screen. Press a key.", Font::Small);
    return;
  }

  if (g_page == 1) {
    draw_power();
    return;
  }
  if (g_page == 2) {
    draw_tilt();
    return;
  }

  char buf[96];
  // Chrome: top bar and key-hint bar (direct draw kept, see the ponytail above); content sits between them.
  ui::chrome::Painter chrome(hal::display::fb());
  sysui::top_bar(chrome, "Diagnostics");
  sysui::hint_bar(chrome, "back", "", "", "hold: power");  // hold Right: the Power page (Q27). No arrow: the hint font has no U+2192, and "hold > power" does not fit the slot

  int y = L::TOP_H + L::DIAG_TOP;
  const int step = L::DIAG_STEP, vx = L::DIAG_VALUE_X;
  auto row = [&](const char* label, const char* value) {
    t.text(M, y, label, Font::Small);
    t.text(vx, y, value, Font::Small);
    y += step;
  };

  snprintf(buf, sizeof buf, "%s   board %s", version::VERSION, SHIPWRIGHT_BOARD_ID);
  row("Firmware", buf);
  snprintf(buf, sizeof buf, "%s (running)", running_bank());
  row("Bank", buf);
  const hal::display::Info di = hal::display::info();
  snprintf(buf, sizeof buf, "%s   VER id 0x%02x   %s", ctl_name(di.ctl), di.ver_id, di.probe_ok ? "ok" : "probe FAIL");
  row("Panel", buf);
  const hal::power::Batt b = hal::power::battery();
  if (b.ok) snprintf(buf, sizeof buf, "%u%%   %u mV   %s", b.pct, b.mv, b.charging ? "charging" : "not charging");
  else snprintf(buf, sizeof buf, "gauge not answering");
  row("Battery", buf);
  const time_t ts = (time_t)hal::clock::now();
  struct tm tmv;
  gmtime_r(&ts, &tmv);
  snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d UTC   %s", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
           tmv.tm_hour, tmv.tm_min, tmv.tm_sec, hal::clock::rtc_ok() ? "ok" : hal::clock::rtc_present() ? "not set" : "RTC FAIL");
  row("RTC", buf);
  if (sd_ok_) snprintf(buf, sizeof buf, "mounted, %lu MB free", (unsigned long)(hal::fs::free_bytes() >> 20));
  else snprintf(buf, sizeof buf, "none");
  row("SD", buf);
  snprintf(buf, sizeof buf, "free %lu KB   largest %lu KB", (unsigned long)(hal::power::heap_free() / KB),
           (unsigned long)(hal::power::heap_largest() / KB));
  row("Heap", buf);
  snprintf(buf, sizeof buf, "free %lu KB   largest %lu KB", (unsigned long)(hal::power::psram_free() / KB),
           (unsigned long)(hal::power::psram_largest() / KB));
  row("PSRAM", buf);
  snprintf(buf, sizeof buf, "%d free entries%s", hal::kv::free_entries(),
           sys::bootcommit::boot_try_write_failed() ? "   boot count NOT saved" : "");
  row("NVS", buf);
  switch (st_) {
    case SelfTest::Pending: snprintf(buf, sizeof buf, "pending"); break;
    case SelfTest::Passed: snprintf(buf, sizeof buf, "PASS"); break;
    default: snprintf(buf, sizeof buf, "FAIL: %s", verdict_.text); break;
  }
  row("Self-test", buf);

  y += 8;
  t.hline(M, y, L::CONTENT_W, 1);
  y += L::DIAG_RULE_GAP;
  t.text(M, y, "Key tester", Font::Bold);
  y += L::DIAG_HEAD_STEP;
  // Two rows of boxes: the four front keys, then the two side keys and Power.
  const uint8_t down = shown_mask_;
  const int bw = L::DIAG_KEY_W, bh = L::DIAG_KEY_H, gap = L::DIAG_KEY_GAP;
  for (int i = 0; i < 7; i++) {
    const int col = i < 4 ? i : i - 4;
    const int bx = M + col * (bw + gap), by = y + (i < 4 ? 0 : bh + gap);
    const bool on = (down & kKeys[i].bit) != 0;
    if (on) t.fill(bx, by, bw, bh, Ink::Black);
    else t.frame(bx, by, bw, bh, 2);
    const int tw = t.text_width(kKeys[i].label, Font::Body);
    t.text(bx + L::center(bw, tw), by + L::center(bh, t.line_h(Font::Body)), kKeys[i].label, Font::Body,
           on ? Ink::White : Ink::Black);
  }
  y += 2 * (bh + gap) + L::DIAG_KEY_AFTER;
  if (have_event_) snprintf(buf, sizeof buf, "Last: %s%s", key_name(last_event_.key), last_event_.held ? " (held)" : "");
  else snprintf(buf, sizeof buf, "Last: none");
  t.text(M, y, buf, Font::Small);
  y += L::DIAG_LAST_STEP;

  t.hline(M, y, L::CONTENT_W, 1);
  y += L::DIAG_RULE_GAP;
  t.text(M, y, "Refresh tiers", Font::Bold);
  y += L::DIAG_HEAD_STEP;
  if (tiers_done_) {
    for (int i = 0; i < 4; i++) {
      snprintf(buf, sizeof buf, "%lu ms", (unsigned long)tier_ms_[i]);
      t.text(M, y, mode_name(i), Font::Small);
      t.text(vx, y, buf, Font::Small);
      y += step;
    }
  } else {
    t.text(M, y, "Hold Ok to time each refresh tier", Font::Small);
  }
}

// ---------------- fast-ink calibration ----------------
namespace {

const char* const kYesNo[2] = {"Yes", "No"};

// Test frame: text at both sizes, fine lines and a checker band. `variant` changes the band so consecutive frames differ.
// ponytail: a calibration test pattern is a pixel-exact raster (fine lines, checker band) that the display list cannot
// express and must not depend on an arena; upgrade path: a ui::DisplayList "pattern" op if more such screens appear.
void draw_cal_pattern(int variant, const char* title) {
  using gfx::Font;
  using gfx::Ink;
  gfx::Target t(hal::display::fb());
  t.clear();
  t.text(ui::layout::MARGIN, 12, title, Font::Bold);
  t.hline(ui::layout::MARGIN, 46, ui::layout::CONTENT_W, 2);
  t.text(ui::layout::MARGIN, 60, "The quick brown fox jumps over the lazy dog.", Font::Small);
  t.text(ui::layout::MARGIN, 88, "0123456789  ABCDEFGHIJKLM  nopqrstuvwxyz", Font::Body);
  for (int i = 0; i < 10; i++) t.hline(ui::layout::MARGIN, 140 + i * 6, ui::layout::CONTENT_W, 1);
  const int cell = 24;
  for (int r = 0; r < 4; r++)
    for (int col = 0; col < ui::layout::CONTENT_W / cell; col++)
      if (((r + col + variant) & 1) == 0) t.fill(ui::layout::MARGIN + col * cell, 220 + r * cell, cell, cell, Ink::Black);
}

}  // namespace

void Calibration::begin() {
  stage_ = Stage::Intro;
  done_ = false;
  fast_on_ = false;
  msg_ = "";
  for (auto& m : ms_) m = 0;
}

void Calibration::abort(const char* why) {
  stage_ = Stage::Aborted;
  msg_ = why;
  fast_on_ = false;
  sys::settings::set_int("disp.fast", 0);
  sys::settings::save();
}

void Calibration::run() {
  if (hal::display::fault_latched()) {  // boot() of a policy would count this fault a second time
    abort("The last refresh timed out. Fast ink stays off.");
    return;
  }
  display::Config cfg;
  cfg.fast = true;
  cfg.clean_every = 30;
  pol_.boot(cfg);
  static const Mode tiers[4] = {Mode::Deep, Mode::Clean, Mode::FastSafe, Mode::Fast};
  for (int i = 0; i < 4; i++) {
    sys::watchdog::feed();  // each tier can take up to its 15 s deadline; the task watchdog is 30 s
    draw_cal_pattern(i, mode_name(i));
    pol_.on_key();
    uint32_t ms = 0;
    const display::Result r = pol_.show(tiers[i], &ms);
    if (r == display::Result::Failed || r == display::Result::Unresponsive) {
      abort("The panel did not respond. Fast ink stays off.");
      return;
    }
    ms_[i] = ms;
    // Learned timing only when the tier that ran is the one requested (Fast may degrade to FastSafe).
    if (r == display::Result::Drawn && ms > 0 && pol_.last_mode() == tiers[i])
      pol_.set_expected(hal::display::info().ctl, tiers[i], ms);
  }
  sys::watchdog::feed();
  draw_cal_pattern(4, "Fast sample");
  pol_.on_key();
  pol_.show(Mode::Fast);
  dlg_.open("Sharp?", "Is the Fast sample as crisp as the earlier frames?", kYesNo, 2, 1);
  stage_ = Stage::Ask;
}

void Calibration::key(input::Key k, bool) {
  switch (stage_) {
    case Stage::Intro:
      if (k == input::Key::Back) done_ = true;
      else if (k == input::Key::Ok) run();
      break;
    case Stage::Ask: {
      const ui::Dialog::Result r = dlg_.key(k);
      if (r.kind == ui::Dialog::Kind::None) break;
      const bool yes = r.kind == ui::Dialog::Kind::Chosen && r.index == 0;
      fast_on_ = yes;
      sys::settings::set_int("disp.fast", yes ? 1 : 0);
      sys::settings::save();
      msg_ = yes ? "Fast ink is on. It applies after the next wake." : "Fast ink stays off.";
      stage_ = Stage::Result;
      break;
    }
    default:
      if (k == input::Key::Ok || k == input::Key::Back) done_ = true;
      break;
  }
}

// ponytail: the Ask stage shows the raw test pattern with a dialog over it, so the calibration pages draw directly with
// gfx::Target/ui::Canvas; upgrade path: display-list the Intro and Result stages and keep only the pattern direct.
void Calibration::draw(ui::Canvas& c) {
  using gfx::Font;
  gfx::Target t(c.fb());
  if (stage_ == Stage::Ask) {
    draw_cal_pattern(4, "Fast sample");
    dlg_.draw(c);
    return;
  }
  t.clear();
  ui::chrome::Painter chrome(c.fb());
  sysui::top_bar(chrome, "Calibrate fast ink");
  sysui::hint_bar(chrome, stage_ == Stage::Intro ? "cancel" : "back", stage_ == Stage::Intro ? "start" : "done", "", "");
  int y = ui::chrome::TOP_H + 20;
  if (stage_ == Stage::Intro) {
    t.text(ui::layout::MARGIN, y, "This times each refresh tier, then shows a", Font::Small);
    t.text(ui::layout::MARGIN, y + 24, "sample drawn with fast updates.", Font::Small);
    t.text(ui::layout::MARGIN, y + 64, "Answer Sharp? Yes only if the sample is as", Font::Small);
    t.text(ui::layout::MARGIN, y + 88, "crisp as the earlier frames. No keeps the", Font::Small);
    t.text(ui::layout::MARGIN, y + 112, "safe default.", Font::Small);
    t.text(ui::layout::MARGIN, y + 160, "Ok starts (about 20 seconds). Back cancels.", Font::Small);
  } else {
    t.text(ui::layout::MARGIN, y, msg_, Font::Body);
    char buf[48];
    for (int i = 0; i < 4; i++) {
      snprintf(buf, sizeof buf, "%lu ms", (unsigned long)ms_[i]);
      t.text(ui::layout::MARGIN, y + 56 + i * 28, mode_name(i), Font::Small);
      t.text(128, y + 56 + i * 28, buf, Font::Small);
    }
    t.text(ui::layout::MARGIN, y + 200, "Ok or Back to leave.", Font::Small);
  }
}

}  // namespace apps
