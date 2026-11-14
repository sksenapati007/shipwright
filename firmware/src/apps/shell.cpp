#include "apps/shell.h"

#include <stdio.h>
#include <string.h>
#include <new>

#include "apps/browser.h"
#include "apps/reader.h"
#include "apps/settings.h"
#include "apps/sysui.h"
#include "input/keys.h"
#include "apps/wifi.h"
#include "lua/api.h"
#include "board.h"
#include "gfx/lock_art.h"
#include "gfx/sbm.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/input.h"
#include "hal/power.h"
#include "lua/ship_screen.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "sys/sleep.h"
#include "sys/timeutil.h"
#include "ui/chrome.h"
#include "version.h"

namespace apps {
namespace shell {
namespace {

ui::ScreenStack g_stack;
display::Policy g_policy;
alignas(Diagnostics) unsigned char g_diag_mem[sizeof(Diagnostics)];
Diagnostics* g_diag = nullptr;
Calibration g_cal;
input::Keys g_keys;
uint32_t g_boot_ms = 0, g_last_activity = 0;
const ui::Screen* g_last_top = nullptr;
bool g_flat = false, g_flat_drawn = false, g_sleep_req = false;
Diagnostics::LogFn g_log = nullptr;

Diagnostics& dg() {
  if (!g_diag) g_diag = new (g_diag_mem) Diagnostics();
  return *g_diag;
}

enum class SleepKind : uint8_t { Power, Idle, Flat };
SleepKind g_sleep_kind = SleepKind::Power;

// Centred word-wrapped text; returns the y below the last line.
int sleep_wrap(ui::chrome::Painter& p, int y, const char* text, ui::chrome::Font f, int max_w, int step) {
  char line[96] = {0};
  size_t ll = 0;
  const char* w = text;
  while (*w) {
    const char* e = strchr(w, ' ');
    const size_t wl = e ? (size_t)(e - w) : strlen(w);
    char cand[96];
    snprintf(cand, sizeof cand, "%s%s%.*s", line, ll ? " " : "", (int)wl, w);
    if (ll && p.text_width(cand, f) > max_w) {
      p.text_centered(ui::layout::SCREEN_W / 2, y, line, f);
      y += step;
      ll = 0;
      line[0] = 0;
      continue;  // retry the word on a fresh line
    }
    snprintf(line, sizeof line, "%s", cand);
    ll = strlen(line);
    w += wl;
    if (*w == ' ') w++;
  }
  if (ll) {
    p.text_centered(ui::layout::SCREEN_W / 2, y, line, f);
    y += step;
  }
  return y;
}

// ponytail: the sleep and battery-flat cover is drawn directly into the framebuffer (not ui::DisplayList) because it
// must render with no PSRAM arena on the way into deep sleep and on a flat battery; upgrade path: a display-list cover
// with a pre-reserved static arena.
// Layout (480x800): ship art, then the quote with its attribution, the tagline, and one small status line. The flat
// battery cover keeps the art and swaps the quote for its own message.
void draw_sleep_screen(SleepKind kind) {
  using ui::chrome::Font;
  ui::chrome::Painter p(hal::display::fb());
  gfx::Target& t = p.target();
  t.clear();
  namespace L = ui::layout;
  const int axis = L::SCREEN_W / 2;
  gfx::Sbm art;
  int art_bottom = L::SLEEP_ART_TOP;
  if (gfx::sbm_parse(gfx::LOCK_ART_SBM, gfx::LOCK_ART_SBM_LEN, &art)) {
    gfx::sbm_draw(t, L::center_x(art.w), L::SLEEP_ART_TOP, art);
    art_bottom = L::SLEEP_ART_TOP + art.h;
  }
  auto centred = [&](int y, const char* s, Font f) { p.text_centered(axis, y, s, f); };
  const int cw = L::SCREEN_W - 2 * L::SLEEP_TEXT_MARGIN;
  if (kind == SleepKind::Flat) {
    centred(art_bottom + L::SLEEP_FLAT_HEAD, "Battery flat", Font::LargeBold);
    t.hline(axis - L::SLEEP_FLAT_RULE_W / 2, art_bottom + L::SLEEP_FLAT_RULE, L::SLEEP_FLAT_RULE_W, 2);
    centred(art_bottom + L::SLEEP_FLAT_L1, "Charge the device,", Font::Body);
    centred(art_bottom + L::SLEEP_FLAT_L2, "then press Power.", Font::Body);
    return;
  }
  int y = art_bottom + L::SLEEP_QUOTE_GAP;
  y = sleep_wrap(p, y, "A ship in harbor is safe, but that is not what ships are built for.", Font::Body, cw,
                 L::SLEEP_QUOTE_STEP);
  // attribution: the em dash is drawn as a rule (the JetBrains subsets stop at U+017F); rule + name are centred together
  const char* who = "John A. Shedd";
  const int ww = p.text_width(who, Font::Small), dash = L::SLEEP_WHO_DASH, gap = L::SLEEP_WHO_GAP;
  const int ax = L::center_x(dash + gap + ww);
  const int wy = y + L::SLEEP_WHO_PAD;
  t.hline(ax, wy + p.line_h(Font::Small) / 2, dash, 2);
  p.text(ax + dash + gap, wy, who, Font::Small);
  ui::chrome::rec::emit_text(ui::chrome::rec::Align::Center, axis,
                             ui::chrome::rec::Box{ax, wy, dash + gap + ww, p.line_h(Font::Small), true}, "-- attribution");
  y += L::SLEEP_WHO_PAD + p.line_h(Font::Small) + L::SLEEP_TAG_GAP;
  centred(y, "just ship it!", Font::LargeBold);
  char hhmm[12] = "--:--";
  if (hal::clock::rtc_ok()) {
    const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(load_tz(), hal::clock::now()));
    ui::chrome::format_clock(hhmm, sizeof hhmm, c.hour, c.minute, sys::settings::get_bool("clock.24h"));
  }
  const hal::power::Batt b = hal::power::battery();
  char pct[8] = "";
  if (b.ok) snprintf(pct, sizeof pct, "%u%%", b.pct);
  char line[80];
  // "\xC2\xB7" is U+00B7 MIDDLE DOT
  snprintf(line, sizeof line, "%s \xC2\xB7 %s%s%s", hhmm, pct, pct[0] ? " \xC2\xB7 " : "",
           kind == SleepKind::Idle ? "Idle. Press Power to wake" : "Press Power to wake");
  centred(L::SCREEN_H - L::SLEEP_BOTTOM - p.line_h(Font::Small), line, Font::Small);
}

void boot_draw() {
  if (g_flat) {
    draw_sleep_screen(SleepKind::Flat);
    g_flat_drawn = true;
  } else {
    g_stack.draw();
  }
}

// ---- diagnostics and calibration screens (the pages live in apps/diagnostics.cpp) ----
void diag_enter() { g_stack.mark_dirty(); }
void diag_key(input::Key k, bool held) {
  if (!dg().failed_screen() && k == input::Key::Back && !held) {
    pop();
    return;
  }
  if (dg().on_event({k, held})) mark_dirty();
}
void diag_draw() { dg().draw(); }

void cal_enter() { g_stack.mark_dirty(); }
void cal_key(input::Key k, bool held) {
  g_cal.key(k, held);
  if (g_cal.done()) pop();
  else mark_dirty();
}
void cal_draw() {
  ui::Canvas c(hal::display::fb());
  g_cal.draw(c);
}

}  // namespace

const ui::Screen diagnostics_screen = {diag_enter, diag_key, nullptr, diag_draw, nullptr};
const ui::Screen calibration_screen = {cal_enter, cal_key, nullptr, cal_draw, nullptr};

uint32_t screen_id(const ui::Screen* s) {
  if (s == &settings_screen || s == &calibration_screen) return kSettings;
  if (s == &diagnostics_screen) return kDiagnostics;
  if (s == &book_reader::reader_screen) return book_reader::resume_arg() ? kReader : kHome;
  return kHome;
}

ui::ScreenStack& stack() { return g_stack; }
Diagnostics& diag() { return dg(); }
Calibration& calibration() { return g_cal; }
display::Policy& policy() { return g_policy; }
void push(const ui::Screen* s) {
  if (g_stack.push(s)) g_stack.mark_dirty();
}
void pop() {
  if (g_stack.pop()) g_stack.mark_dirty();
}
void mark_dirty() { g_stack.mark_dirty(); }
bool has_card() { return hal::fs::mounted(); }
void set_log(Diagnostics::LogFn f) {
  g_log = f;
  dg().set_log(f);
}

void reset() {
  g_stack = ui::ScreenStack();
  g_policy = display::Policy();
  if (g_diag) g_diag->~Diagnostics();
  g_diag = nullptr;
  g_cal = Calibration();
  g_keys = input::Keys();
  g_boot_ms = g_last_activity = 0;
  g_last_top = nullptr;
  g_flat = g_flat_drawn = g_sleep_req = false;
  g_sleep_kind = SleepKind::Power;
  home_reset();
  settings_reset();
  transfer_reset();
  dock_reset();
  apps::browser::reset();
  if (g_log) dg().set_log(g_log);
}

void status_text(char* out, size_t cap) {
  char hhmm[8];
  timeutil::format_hhmm(timeutil::local_time(load_tz(), hal::clock::now()), hal::clock::rtc_ok(), hhmm, sizeof hhmm);
  const hal::power::Batt b = hal::power::battery();
  char batt[8];
  if (b.ok) snprintf(batt, sizeof batt, "%u%%", b.pct);
  else snprintf(batt, sizeof batt, "?");
  snprintf(out, cap, "Shipwright   %s   %s", hhmm, batt);
}

display::Config display_config() {
  display::Config c;
  c.fast = sys::settings::get_bool("disp.fast");
  c.clean_every = sys::settings::get_int("disp.clean_every");
  c.invert = sys::settings::get_bool("display.invert");
  return c;
}

uint32_t idle_timeout_min() {
  const int32_t s = sys::settings::get_int("sleep.idle_s");
  return s <= 0 ? 0 : (uint32_t)((s + 59) / 60);
}

[[noreturn]] void sleep_now(bool battery_flat) {
  lua::ship_screen::dock_for_sleep();  // a deep sleep ends the VM: ship.dock() is the last chance to ship.save
  const uint32_t id = screen_id(g_stack.top());
  sleepmgr::resume_save(id, id == kReader ? book_reader::resume_arg() : 0);
  if (!(battery_flat && g_flat_drawn)) {
    draw_sleep_screen(battery_flat ? SleepKind::Flat : g_sleep_kind);
    g_policy.on_key();
    g_policy.show(hal::display::Mode::Clean);
  }
  sleepmgr::sleep_now();
}

void apply_layout() {
  char b[16];
  input::set_layout(input::layout_from_string(sys::settings::get_str("keys.layout", b, sizeof b) ? b : nullptr));
}

static display::Config load_config() {
  sys::settings::load();  // after the card is mounted; no card: defaults
  apply_layout();
  // Home was entered before the card was mounted: install the built-in ships and list /ships before the first frame.
  home_refresh();
  return display_config();
}

Flow boot() {
  lua::api::set_autojoin([]() { return apps::wifi::autojoin(); });
  library_set_open_handler([](const char* path) { return book_reader::open(path); });
  g_boot_ms = hal::clock::millis();
  g_last_activity = g_boot_ms;
  g_keys.set_wake_hold((hal::input::raw() & hal::input::Power) != 0);
  g_flat = sleepmgr::battery_flat(hal::power::battery());
  g_stack.push(&home_screen);
  uint32_t id = 0;
  int32_t arg = 0, reader_arg = 0;
  if (sleepmgr::resume_load(&id, &arg)) {
    sleepmgr::resume_clear();
    if (id == kSettings) push(&settings_screen);
    else if (id == kDiagnostics) push(&diagnostics_screen);
    else if (id == kReader) reader_arg = arg;  // reopened below: the book needs the card, which boot mounts
  }
  dg().embed(&g_policy, boot_draw, load_config);
  if (dg().boot() == Flow::Restart) return Flow::Restart;
  if (dg().self_test() == SelfTest::Failed) push(&diagnostics_screen);  // "no other bank": stay on the reason
  // Plan 2.6: sleeping in the reader wakes back into that book at its saved page (Back then returns to Home).
  g_last_top = g_stack.top();  // what the boot flow drew; the reader frame that follows is a screen change (Clean)
  if (reader_arg && g_stack.top() == &home_screen) book_reader::resume_open(reader_arg);
  return Flow::Run;
}

Flow loop_once() {
  const uint32_t now = hal::clock::millis();
  sys::radio::tick();  // idle Wi-Fi is released 60 s after its last holder (plan 1.7)
  const uint8_t raw = hal::input::raw();
  const input::Event e = g_keys.poll(raw, now);
  if (raw) {
    g_policy.on_key();
    g_last_activity = now;
  }

  if (dg().selftest_pending() && dg().selftest_step(raw, now) == Flow::Restart) return Flow::Restart;
  // Battery flat at wake: sleep again, but only after the self-test confirmed this image (3 unconfirmed boots would
  // otherwise roll the bank back on a flat battery).
  if (g_flat && dg().self_test() == SelfTest::Passed) sleep_now(true);
  if (g_flat) {  // the flat screen stays on the panel until sleep: never draw the stack over it
    g_policy.tick(board::PANEL_IDLE_SLEEP_MS);
    return Flow::Run;
  }

  if (g_stack.top() == &diagnostics_screen && dg().track(raw)) mark_dirty();

  if (e.key != input::Key::None) {
    g_last_activity = now;
    if (e.key == input::Key::Power) g_sleep_req = true;  // 2.6: short press (and hold) sleeps; never reaches a screen
    else g_stack.key(e.key, e.held);
  }
  // S5: an unconfirmed boot must not sleep (each wake counts as a boot try); sleep once the self-test has finished.
  if (usb_drive_active() || wifi_transfer_active()) g_sleep_req = false;  // the drive is exporting the card: it ends only through its own exits
  if (g_sleep_req && dg().self_test() != SelfTest::Pending) sleep_now();
  g_stack.tick();

  sleepmgr::IdleIn in;
  in.now_ms = now;
  in.boot_ms = g_boot_ms;
  in.last_activity_ms = g_last_activity;
  in.timeout_min = idle_timeout_min();
  in.usb_host = hal::power::usb_host();
  in.stay_awake_usb = sys::settings::get_int("sleep.usb_awake", 1) != 0;
  if (sleepmgr::idle_decision(in) == sleepmgr::Decision::Sleep && !usb_drive_active() &&
      !wifi_transfer_active()) {
    g_sleep_kind = SleepKind::Idle;
    sleep_now();
  }

  // System screens redraw when the battery percent changes; the reader and ships are never redrawn for it.
  // ponytail: rate-limited to once per 30 s so a screen that never draws the sysui top bar cannot redraw every tick.
  static uint32_t s_batt_redraw_ms = 0;
  if (sysui::battery_changed() && g_stack.top() != &book_reader::reader_screen &&
      g_stack.top() != &lua::ship_screen::screen && g_stack.top() != &calibration_screen &&
      (s_batt_redraw_ms == 0 || now - s_batt_redraw_ms >= 30000)) {
    s_batt_redraw_ms = now ? now : 1;
    mark_dirty();
  }
  if (g_stack.dirty()) {
    const bool changed = g_stack.top() != g_last_top;
    g_last_top = g_stack.top();
    g_stack.draw();
    hal::display::Mode mode = changed ? hal::display::Mode::Clean : hal::display::Mode::Fast;
    // ship.refresh('clean') hint (plan 4B): only while a ship screen is on top.
    if (g_stack.top() == &lua::ship_screen::screen && lua::ship_screen::take_refresh() == lua::api::Refresh::Clean)
      mode = hal::display::Mode::Clean;
    g_policy.show(mode);
  }
  g_policy.tick(board::PANEL_IDLE_SLEEP_MS);
  return Flow::Run;
}

}  // namespace shell
}  // namespace apps
