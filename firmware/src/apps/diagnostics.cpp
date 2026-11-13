#include "apps/diagnostics.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/input.h"
#include "hal/kv.h"
#include "hal/ota.h"
#include "hal/power.h"
#include "sys/bootcommit.h"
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
  p.display_fault = fault_;
  p.rtc_ok = hal::clock::rtc_ok();
  p.gauge_ok = hal::power::battery().ok;  // BatteryMonitor answers only when the CW2017 at 0x63 responds
  p.stuck_keys = stuck;
  p.heap_internal = hal::power::heap_free();
  p.psram_free = hal::power::psram_free();
  return p;
}

void Diagnostics::log_probes(const sys::selftest::Probes& p) {
  logf("selftest probe panel: %s", p.panel_ok ? "ok" : "FAIL");
  logf("selftest probe refresh: %s", (p.first_refresh_ok && !p.display_fault) ? "ok" : "FAIL");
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
  keys_.set_wake_hold((hal::input::raw() & I::Power) != 0);
  watch_.reset(true);

  // Step 3: display. A first boot of this version gets a Deep refresh, later boots a Clean one.
  // ponytail: always a full begin(false), never the seamless re-begin; seamless needs the deep-sleep wake path
  // from Phase 2, Clean is the closest safe equivalent.
  hal::fs::mount();
  sd_ok_ = hal::fs::mounted();
  display::Config cfg;  // ponytail: defaults; Phase 2 reads disp.fast / disp.clean_every from settings.json
  fault_ = hal::display::fault_latched();
  policy_.boot(cfg);
  panel_ok_ = hal::display::begin(false) && hal::display::info().probe_ok;
  logf("display: %s ver_id=0x%02x probe=%s%s", ctl_name(hal::display::info().ctl), hal::display::info().ver_id,
       panel_ok_ ? "ok" : "FAIL", fault_ ? " fault-latched" : "");

  char shown[16] = "";
  const bool first = !(hal::kv::get("sw", "shown_ver", shown, sizeof shown) && !strcmp(shown, version::VERSION));
  if (panel_ok_) {
    draw();
    const display::Result r = policy_.show(first ? Mode::Deep : Mode::Clean);
    first_refresh_ok_ = r == display::Result::Drawn;
    logf("display: first refresh %s (%s), %lu faults", first_refresh_ok_ ? "ok" : "FAIL", first ? "Deep" : "Clean",
         (unsigned long)policy_.faults());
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
    policy_.on_key();
    policy_.show(Mode::Clean);
  }
  logf(restart ? "selftest: other bank selected, restarting" : "selftest: no valid other bank, staying");
  return restart ? Flow::Restart : Flow::Run;
}

void Diagnostics::run_tiers() {
  logf("tiers: timing the four refresh tiers");
  for (int i = 0; i < 4; i++) {
    draw();
    gfx::Target t(hal::display::fb());
    // A band that flips each frame so even Fast has something to draw.
    if (i % 2 == 0) t.fill(16, 744, 448, 36, gfx::Ink::Black);
    else t.frame(16, 744, 448, 36, 3);
    uint32_t ms = 0;
    policy_.on_key();
    policy_.show(kTiers[i], &ms);
    tier_ms_[i] = ms;
    logf("tiers: %s %lu ms", mode_name(i), (unsigned long)ms);
  }
  tiers_done_ = true;
}

Flow Diagnostics::loop_once() {
  const uint32_t now = hal::clock::millis();
  const uint8_t raw = hal::input::raw();
  const input::Event e = keys_.poll(raw, now);
  bool dirty = raw != shown_mask_;
  if (raw) policy_.on_key();
  if (e.key != input::Key::None) {
    last_event_ = e;
    have_event_ = true;
    dirty = true;
    fail_screen_ = false;
    logf("key: %s%s", key_name(e.key), e.held ? " held" : "");
  }

  if (st_ == SelfTest::Pending) {
    const sys::selftest::Verdict v = sys::selftest::evaluate(probes(watch_.feed(raw, now)));
    if (!v.pass) return fail(v);
    if (now - boot_ms_ >= sys::selftest::KEY_STUCK_MS) {
      verdict_ = v;
      st_ = SelfTest::Passed;
      logf("selftest probe keys: ok");
      logf("selftest result: PASS");
      sys::bootcommit::confirm();
      dirty = true;
    }
  }

  if (e.key == input::Key::Ok && e.held) {
    run_tiers();
    dirty = true;
  }
  if (e.key == input::Key::Power && e.held) {
    // 2.6 / S6 sleep sequence: controller sleep, SD shutdown, then MCU deep sleep.
    policy_.sleep_now();
    hal::fs::unmount();
    hal::power::deep_sleep();
  }

  if (dirty) {
    shown_mask_ = raw;
    draw();
    policy_.show(Mode::Fast);
  }
  policy_.tick(board::PANEL_IDLE_SLEEP_MS);
  return Flow::Run;
}

void Diagnostics::draw() {
  using gfx::Font;
  using gfx::Ink;
  gfx::Target t(hal::display::fb());
  t.clear();

  if (fail_screen_) {
    t.text(16, 24, "Self-test failed", Font::Bold);
    t.hline(16, 58, gfx::W - 32, 2);
    t.text(16, 80, verdict_.text, Font::Body);
    t.text(16, 130, fail_switching_ ? "Switching to the other firmware." : "No other bootable firmware.", Font::Small);
    t.text(16, 156, fail_switching_ ? "The device restarts now." : "Staying on this screen. Press a key.", Font::Small);
    return;
  }

  char buf[96];
  t.text(16, 12, "Shipwright Diagnostics", Font::Bold);
  t.hline(16, 46, gfx::W - 32, 2);

  int y = 58;
  const int step = 24, vx = 128;
  auto row = [&](const char* label, const char* value) {
    t.text(16, y, label, Font::Small);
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
           tmv.tm_hour, tmv.tm_min, tmv.tm_sec, hal::clock::rtc_ok() ? "ok" : "RTC FAIL");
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
  snprintf(buf, sizeof buf, "%d free entries", hal::kv::free_entries());
  row("NVS", buf);
  switch (st_) {
    case SelfTest::Pending: snprintf(buf, sizeof buf, "pending"); break;
    case SelfTest::Passed: snprintf(buf, sizeof buf, "PASS"); break;
    default: snprintf(buf, sizeof buf, "FAIL: %s", verdict_.text); break;
  }
  row("Self-test", buf);

  y += 8;
  t.hline(16, y, gfx::W - 32, 1);
  y += 12;
  t.text(16, y, "Key tester", Font::Bold);
  y += 34;
  // Two rows of boxes: the four front keys, then the two side keys and Power.
  const uint8_t down = shown_mask_;
  const int bw = 100, bh = 52, gap = 12;
  for (int i = 0; i < 7; i++) {
    const int col = i < 4 ? i : i - 4;
    const int bx = 16 + col * (bw + gap), by = y + (i < 4 ? 0 : bh + gap);
    const bool on = (down & kKeys[i].bit) != 0;
    if (on) t.fill(bx, by, bw, bh, Ink::Black);
    else t.frame(bx, by, bw, bh, 2);
    const int tw = t.text_width(kKeys[i].label, Font::Body);
    t.text(bx + (bw - tw) / 2, by + (bh - t.line_h(Font::Body)) / 2, kKeys[i].label, Font::Body,
           on ? Ink::White : Ink::Black);
  }
  y += 2 * (bh + gap) + 4;
  if (have_event_) snprintf(buf, sizeof buf, "Last: %s%s", key_name(last_event_.key), last_event_.held ? " (held)" : "");
  else snprintf(buf, sizeof buf, "Last: none");
  t.text(16, y, buf, Font::Small);
  y += 36;

  t.hline(16, y, gfx::W - 32, 1);
  y += 12;
  t.text(16, y, "Refresh tiers", Font::Bold);
  y += 34;
  if (tiers_done_) {
    for (int i = 0; i < 4; i++) {
      snprintf(buf, sizeof buf, "%lu ms", (unsigned long)tier_ms_[i]);
      t.text(16, y, mode_name(i), Font::Small);
      t.text(vx, y, buf, Font::Small);
      y += step;
    }
  } else {
    t.text(16, y, "Hold Ok to time each refresh tier", Font::Small);
  }
}

}  // namespace apps
