#include "apps/shell.h"

#include <stdio.h>
#include <string.h>
#include <new>

#include "apps/browser.h"
#include "apps/update.h"
#include "apps/companion.h"
#include "apps/connections.h"
#include "apps/drive.h"
#include "apps/gmail.h"
#include "apps/messages.h"
#include "apps/news.h"
#include "apps/pages.h"
#include "apps/calendar.h"
#include "apps/clock.h"
#include "apps/reminders.h"
#include "apps/timer.h"
#include "apps/harbor.h"
#include "apps/lockscreen.h"
#include "apps/dictionary.h"
#include "apps/notes.h"
#include "apps/files.h"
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
#include "hal/input_queue.h"
#include "hal/power.h"
#include "hal/wake.h"
#include "lua/ship_screen.h"
#include "sys/alarm.h"
#include "sys/backup.h"
#include "sys/cardcheck.h"
#include "sys/crash.h"
#include "sys/memlog.h"
#include "sys/quietwake.h"
#include "sys/radio.h"
#include "sys/reminders.h"
#include "sys/reset.h"
#include "sys/safemode.h"
#include "sys/settings.h"
#include "sys/log.h"
#include "sys/perf.h"
#include "sys/sleep.h"
#include "sys/tilt.h"
#include "sys/timeutil.h"
#include "ui/chrome.h"
#include "ui/widgets.h"
#include "version.h"

namespace apps {
namespace shell {
namespace {

constexpr int kMaxKeyEvents = 16;
const char* mode_label(hal::display::Mode m) {
  switch (m) {
    case hal::display::Mode::Deep: return "Deep";
    case hal::display::Mode::Clean: return "Clean";
    case hal::display::Mode::FastSafe: return "FastSafe";
    default: return "Fast";
  }
}  // key events handled in one loop pass (samples from a refresh + the live one)
constexpr uint32_t kBatteryRedrawMs = 300000;  // 5 min: while charging the percent changes often, and each redraw is a panel refresh  // rate limit for the battery-percent redraw (see the comment at its use)

ui::ScreenStack g_stack;
display::Policy g_policy;
alignas(Diagnostics) unsigned char g_diag_mem[sizeof(Diagnostics)];
Diagnostics* g_diag = nullptr;
Calibration g_cal;
input::Keys g_keys;
static bool g_clean_hint = false;  // the next draw is Clean (request_clean, lock-screen and flat-screen exits)
uint32_t g_boot_ms = 0, g_last_activity = 0, g_tilt_seq = 0;
const ui::Screen* g_last_top = nullptr;
bool g_flat = false, g_flat_drawn = false, g_sleep_req = false;
Diagnostics::LogFn g_log = nullptr;
// Battery notices (Phase 5.5b): the one-time "Battery low" dialog and its poll timer.
ui::Dialog g_batt_dlg;
bool g_batt_dlg_open = false, g_batt_dlg_shown = false;
uint32_t g_batt_next_ms = 0;
// Quiet wake (8L): a timer wake that refreshes the lock screen and sleeps again, with no launcher UI (sys/quietwake.h).
bool g_quiet = false;
sys::quietwake::Mode g_qmode = sys::quietwake::Mode::Ship;
sys::quietwake::Result g_qres;

Diagnostics& dg() {
  if (!g_diag) g_diag = new (g_diag_mem) Diagnostics();
  return *g_diag;
}

constexpr int kChargeGap = 18;  // charging line to the status line on the sleep screen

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
  // Charging (or full on USB): a bolt and the percent on a line of their own above the status line; at 100 % "Charged".
  const bool full = b.ok && b.pct >= 100;
  const bool show_charge = b.ok && (b.charging || (full && hal::power::usb_host()));
  if (b.ok && !show_charge) snprintf(pct, sizeof pct, "%u%%", b.pct);
  if (show_charge) {
    char txt[24];
    if (full) snprintf(txt, sizeof txt, "Charged");
    else snprintf(txt, sizeof txt, "%u%%  Charging", b.pct);
    const int bw = (full ? 0 : L::BATT_BOLT_W) + L::BATT_W + L::BATT_NUB_W;
    const int tw = p.text_width(txt, Font::Body), gap = L::BATT_TEXT_GAP + 4;
    const int ly = L::SCREEN_H - L::SLEEP_BOTTOM - p.line_h(Font::Small) - kChargeGap - p.line_h(Font::Body);
    const int x0 = L::center_x(bw + gap + tw);
    p.battery_icon(x0, ly + L::center(p.line_h(Font::Body), L::BATT_H), b.pct, !full);
    p.text(x0 + bw + gap, ly, txt, Font::Body);
  }
  char line[80];
  // "\xC2\xB7" is U+00B7 MIDDLE DOT
  snprintf(line, sizeof line, "%s \xC2\xB7 %s%s%s", hhmm, pct, pct[0] ? " \xC2\xB7 " : "",
           kind == SleepKind::Idle ? "Idle. Press Power to wake" : "Press Power to wake");
  centred(L::SCREEN_H - L::SLEEP_BOTTOM - p.line_h(Font::Small), line, Font::Small);
}

// Status line and modal dialog drawn over the top screen after it painted (the reader, ships and the calibration
// pattern own their whole frame and get neither).
void draw_overlays() {
  const ui::Screen* top = g_stack.top();
  const char* st = sys::safemode::status_line();
  if (st[0] && top != &book_reader::reader_screen && top != &lua::ship_screen::screen && top != &calibration_screen) {
    ui::chrome::Painter p(hal::display::fb());
    p.status_line(st);
  }
  if (g_batt_dlg_open) {
    ui::Canvas c(hal::display::fb());
    g_batt_dlg.draw(c);
  }
  if (apps::alarmui::active()) apps::alarmui::draw(hal::display::fb());
}

// Clock agenda source: the soonest pending (not done) reminders at or after `now`.
int reminder_source(int64_t now, apps::clock::Reminder* out, int max) {
  if (!sys::reminders::ensure_loaded()) return 0;
  int n = 0;
  for (int i = 0; i < sys::reminders::count() && n < max; i++) {
    const sys::reminders::Item* it = sys::reminders::at(i);
    if (!it || it->done) continue;
    const int64_t due = sys::reminders::effective_due(*it);
    if (due < now) continue;
    out[n].at = due;
    snprintf(out[n].text, sizeof out[n].text, "%s", it->title);
    n++;
  }
  return n;
}

void boot_draw() {
  if (g_flat) {
    draw_sleep_screen(SleepKind::Flat);
    g_flat_drawn = true;
  } else {
    g_stack.draw();
    draw_overlays();
  }
}

// ---- quiet wake (8L) ----
bool quiet_cancel_hook() { return (hal::input::raw() & hal::input::Power) != 0; }
int quiet_local_date(int64_t utc) {
  const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(load_tz(), utc));
  return c.year * 10000 + c.month * 100 + c.day;
}
int quiet_local_hour(int64_t utc) { return timeutil::civil_from_unix(timeutil::local_time(load_tz(), utc)).hour; }
bool quiet_autojoin(uint32_t ms) { return apps::wifi::autojoin(ms); }
int64_t utc_now() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }

// A USB host or a charger is attached: someone is at the device, so the unattended sleeps (flat battery right after the
// self-test, the end of a quiet timer wake) are skipped; the idle timeout still applies. Recovery stays possible this way.
bool external_power() {
  const hal::power::Batt b = hal::power::battery();
  return hal::power::usb_host() || (b.ok && b.charging);
}

// Power during a quiet wake: the normal UI starts (Home), and the press that did it does not also count as "sleep".
void quiet_cancel() {
  g_quiet = false;
  uint8_t sr;
  uint32_t sms;
  while (hal::input::take_sample(&sr, &sms)) {  // nothing from before the cancel is replayed as a key
  }
  g_keys.set_wake_hold((hal::input::raw() & hal::input::Power) != 0);
  g_last_top = nullptr;  // the frame on the panel is the lock screen: the next draw is a screen change
  g_clean_hint = true;   // and a Clean one, so the lock picture leaves no ghost under Home
  g_stack.mark_dirty();
  g_last_activity = g_boot_ms = hal::clock::millis();
}

// First frame of a quiet wake, drawn in place of the launcher while Diagnostics::boot() runs its usual steps (Back-held
// rollback has already been decided before this point, the self-test completes in loop_once as for any boot).
// S5: NO network work while the boot is unconfirmed (a hung join, TLS panic or brownout would otherwise count toward the
// 3-failed-boots rollback). This frame shows the CACHED page; quiet_refresh() fetches once the self-test has confirmed
// the boot and redraws only when the content changed. The first refresh is Clean, except for the Clock page, which seeds
// the display with the frame saved at sleep and draws Fast (quiet_baseline, Phase 9.5 C1). Smart page too (its
// baseline also checks the weather / news cache stamps). ponytail: live pages stay Clean (a deep-sleep reboot loses the
// differential baseline); upgrade path: save their frame inputs the same way.
bool g_qfetched_done = false;
bool g_qfirst_offline = false;
void quiet_draw() {
  using sys::quietwake::Mode;
  const int64_t now = utc_now();
  g_qmode = sys::quietwake::mode();
  g_qres = sys::quietwake::Result();
  g_qres.live = sys::quietwake::is_live(g_qmode);
  g_qfetched_done = false;
  if (g_qmode == Mode::Ship) {  // the setting changed after the wake was armed: show the ordinary sleep screen
    g_qfetched_done = true;
    draw_sleep_screen(SleepKind::Power);
    return;
  }
  if (g_qmode == Mode::Book) apps::lockscreen::prepare_for_sleep();
  g_qfirst_offline = g_qres.live && sys::quietwake::footer_offline_at_wake(g_qmode, now);
  apps::lockscreen::draw({g_qfirst_offline}, now);
}

// Clock page without a flash (Phase 9.5 C1). Diagnostics::boot() calls this before the first frame: when the clock page was
// on the glass at the last sleep (saved inputs in NVS), re-render it into fb() so the display is seeded with it and the new
// minute is a Fast refresh. Clean (false) once per local hour, and whenever the record is missing, invalid or not a clock.
// The record is consumed here and written again by quiet_finish(), so an interrupted wake leaves none (next one is Clean).
bool quiet_baseline() {
  using sys::quietwake::Mode;
  if (!sys::quietwake::is_clock_like(sys::quietwake::mode())) return false;
  const int64_t now = utc_now();
  if (now <= 0) return false;
  const bool clean_due = sys::quietwake::clock_clean_due(sys::quietwake::clock_shown_time(now));
  const bool ok = !clean_due && apps::lockscreen::render_baseline();
  apps::lockscreen::clear_baseline();
  return ok;
}
void quiet_first_done(hal::display::Mode shown, bool drawn) {
  using sys::quietwake::Mode;
  if (!drawn || !sys::quietwake::is_clock_like(sys::quietwake::mode())) return;
  if (shown != hal::display::Mode::Clean && shown != hal::display::Mode::Deep) return;
  const int64_t now = utc_now();
  if (now > 0) sys::quietwake::clock_mark_clean(sys::quietwake::clock_shown_time(now));
}

// After the boot is confirmed: the fetch, then a second refresh only when there is news (or the offline footer changed).
// Returns false when Power cancelled it.
bool quiet_refresh() {
  g_qfetched_done = true;
  const int64_t now = utc_now();
  g_qres = sys::quietwake::refresh(g_qmode, now);
  if (g_qres.cancelled) return false;
  if (g_qres.fetched || (g_qres.live && g_qres.offline != g_qfirst_offline)) {
    apps::lockscreen::draw({g_qres.live && g_qres.offline}, now);
    // Time & weather: the hourly weather change is a partial refresh too (the hourly Clean of the minute schedule removes ghosts).
    // ponytail: the other pages stay Clean (no differential baseline to trust); upgrade path: the same for Smart.
    g_policy.show(g_qmode == sys::quietwake::Mode::TimeWeather ? hal::display::Mode::Fast : hal::display::Mode::Clean);
  }
  return true;
}

// Quiet wake over: the self-test passed, so the boot is confirmed. Record it, arm the next wake and sleep. The resume slot
// is left alone, so the next Power wake still returns to the screen the user slept on.
[[noreturn]] void quiet_finish() {
  const int64_t now = utc_now();
  sys::quietwake::record_wake(g_qmode, g_qres, now);
  if (sys::quietwake::is_clock_like(g_qmode)) {
    // The battery may have fallen under the limit during the wake: no further wake will come, so say so (partial refresh).
    if (apps::lockscreen::redraw_if_paused(now)) g_policy.show(hal::display::Mode::Fast);
    if (!g_policy.unresponsive()) apps::lockscreen::save_baseline();  // what the glass shows now
  }
  sys::radio::force_all_off();
  sys::alarm::arm_for_sleep(hal::clock::now());
  sys::quietwake::arm_next(now);
  sleepmgr::sleep_now();
}

// One pass of a quiet wake. Returns true while the quiet wake owns the loop.
bool quiet_step(uint8_t raw, uint32_t now, Flow* flow) {
  *flow = Flow::Run;
  if (raw & hal::input::Power) {
    quiet_cancel();
    return false;
  }
  if (dg().selftest_pending() && dg().selftest_step(raw, now) == Flow::Restart) {
    *flow = Flow::Restart;
    return true;
  }
  if (dg().self_test() == SelfTest::Failed) {  // no other bank: stay on the reason, with the normal UI
    quiet_cancel();
    push(&diagnostics_screen);
    return false;
  }
  if (dg().self_test() == SelfTest::Passed) {
    sys::alarm::Kind k;
    sys::alarm::Alarm a;
    if (sys::alarm::next_due(utc_now(), &k, &a)) {  // an alarm came due meanwhile: it needs the UI, not a sleep
      quiet_cancel();
      return false;
    }
    if (!g_qfetched_done && !quiet_refresh()) {
      quiet_cancel();
      g_stack.draw();
      draw_overlays();
      return false;
    }
    if (external_power()) {  // USB host or charger: stay awake and show the launcher instead of sleeping within seconds
      quiet_cancel();
      g_stack.draw();
      draw_overlays();
      return false;
    }
    quiet_finish();
  }
  g_policy.tick(board::PANEL_IDLE_SLEEP_MS);
  return true;
}

// Battery notices, polled every 2 s: the one-time "Battery low" dialog at 15 %, and at 5 % the radios are forced off
// (sys::safemode::radios_blocked) with a "Battery very low" status line. The 3 % flat sleep is handled separately.
void battery_policy(uint32_t now) {
  if (g_batt_next_ms && (int32_t)(now - g_batt_next_ms) < 0) return;
  g_batt_next_ms = now + 2000 ? now + 2000 : 1;
  const hal::power::Batt b = hal::power::battery();
  const bool vl = sys::safemode::very_low_next(sys::safemode::very_low(), b);
  if (vl != sys::safemode::very_low()) {
    sys::safemode::set_very_low(vl);
    if (vl) sys::radio::force_all_off();
    mark_dirty();
  }
  if (sys::safemode::low_rearm(b)) g_batt_dlg_shown = false;
  if (sys::safemode::battery_level(b) != sys::safemode::Level::Normal && !g_batt_dlg_shown) {
    static const char* const kOk[1] = {"OK"};
    g_batt_dlg_shown = true;
    g_batt_dlg.open("Battery low", "Charge the device soon.", kOk, 1, 0);
    g_batt_dlg_open = true;
    mark_dirty();
  }
}

// ---- diagnostics and calibration screens (the pages live in apps/diagnostics.cpp) ----
void diag_enter() { g_stack.mark_dirty(); }
void diag_key(input::Key k, bool held) {
  // Back (short or held) always leaves, also on the self-test failure page (session 1: Back was only shown in the
  // key tester there, and with the screen restored after a wake there was no way out).
  if (k == input::Key::Back) {
    if (!g_stack.pop()) g_stack.replace(&home_screen);  // Diagnostics as the only screen: Home takes its place
    mark_dirty();
    return;
  }
  if (dg().on_event({k, held})) mark_dirty();
}
void diag_draw() { dg().draw(); }
// The Tilt test page holds the IMU while it shows and redraws once a second; any other page releases it.
void diag_tick() {
  namespace S = sys::tilt::service;
  if (Diagnostics::page() != 2) {
    if (S::held(S::Holder::Diag)) S::release(S::Holder::Diag);
    return;
  }
  if (!S::held(S::Holder::Diag)) S::hold(S::Holder::Diag);
  static uint32_t s_ms = 0;
  const uint32_t now = hal::clock::millis();
  if (now - s_ms >= 1000) {
    s_ms = now;
    mark_dirty();
  }
}
void diag_leave() { sys::tilt::service::release(sys::tilt::service::Holder::Diag); }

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

const ui::Screen diagnostics_screen = {diag_enter, diag_key, diag_tick, diag_draw, diag_leave};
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
void request_clean() {
  g_clean_hint = true;
  g_stack.mark_dirty();
}
bool has_card() { return hal::fs::mounted(); }
void set_log(Diagnostics::LogFn f) {
  g_log = f;
  sys::log_sink() = f;  // SW_LOG lines (also kept in /log.txt) reach the serial log too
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
  g_tilt_seq = sys::tilt::service::activity_seq();
  g_last_top = nullptr;
  g_flat = g_flat_drawn = g_sleep_req = false;
  g_sleep_kind = SleepKind::Power;
  g_batt_dlg = ui::Dialog();
  g_batt_dlg_open = g_batt_dlg_shown = false;
  g_batt_next_ms = 0;
  g_quiet = false;
  g_qmode = sys::quietwake::Mode::Ship;
  g_qres = sys::quietwake::Result();
  sys::quietwake::reset();
  sys::memlog::reset();
  sys::safemode::reset();
  sys::reset::clear_request();
  home_reset();
  files_reset();
  apps::dictionary::reset();
  apps::notes::reset();
  harbor_reset();
  settings_reset();
  transfer_reset();
  dock_reset();
  apps::browser::reset();
  weather_reset();
  apps::news::reset();
  apps::gmail::reset();
  apps::drive::reset();
  apps::messages::reset();
  apps::companion::reset();
  apps::pages::reset();
  apps::connections::reset();
  apps::calendar::reset();
  apps::clock::reset();
  apps::alarmui::reset();
  apps::timer::reset();
  apps::reminders_app::reset();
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
  if (sys::safemode::active()) {  // safe mode: stock display settings, nothing from the card
    c.fast = false;
    c.clean_every = 8;
    c.invert = false;
    return c;
  }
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
  harbor_stop();  // close the Server's .part file and release BLE before the card is unmounted
  lua::ship_screen::dock_for_sleep();  // a deep sleep ends the VM: ship.dock() is the last chance to ship.save
  sys::tilt::service::shutdown();  // IMU to standby on idle timeout and power key
  const uint32_t id = screen_id(g_stack.top());
  sleepmgr::resume_save(id, id == kReader ? book_reader::resume_arg() : 0);
  apps::lockscreen::clear_baseline();  // the clock baseline is only valid for the frame drawn below
  if (!(battery_flat && g_flat_drawn) && !apps::alarmui::active()) {
    if (!battery_flat && apps::lockscreen::custom()) {  // Settings > Lock screen (8L); Ship art is the screen below, unchanged
      apps::lockscreen::prepare_for_sleep();
      apps::lockscreen::draw({sys::quietwake::last_offline()}, hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0);
    } else {
      draw_sleep_screen(battery_flat ? SleepKind::Flat : g_sleep_kind);
    }
    g_policy.on_key();
    const bool clock_page = !battery_flat && apps::lockscreen::custom() && sys::quietwake::is_clock_like(sys::quietwake::mode());
    const display::Result r = g_policy.show(hal::display::Mode::Clean);
    if (clock_page && r == display::Result::Drawn && hal::clock::rtc_ok()) {
      sys::quietwake::clock_mark_clean(sys::quietwake::clock_shown_time((int64_t)hal::clock::now()));  // the hourly Clean is done
      apps::lockscreen::save_baseline();  // inputs of the frame on the glass; the quiet wake re-renders it (Fast, no flash)
    }
  }
  if (!battery_flat) {
    sys::alarm::arm_for_sleep(hal::clock::now());
    sys::quietwake::arm_next(hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0);  // after the alarm: keeps the sooner timer
  }
  sleepmgr::sleep_now();
}

void apply_layout() {
  char b[16];
  if (sys::safemode::active()) {
    input::set_layout(input::Layout::Default);
    return;
  }
  input::set_layout(input::layout_from_string(sys::settings::get_str("keys.layout", b, sizeof b) ? b : nullptr));
}

static display::Config load_config() {
  sys::settings::load();  // after the card is mounted; no card: defaults
  sys::backup::boot_apply();  // /data/backup/restore.json and patch.json (6G)
  apply_layout();
  sys::radio::set_stay_on(sys::settings::get_int("wifi.stay_on", 1) != 0);
  sys::crash::report_if_new();  // a core dump left by the last crash becomes /data/crash/<ts>.txt, once
  // Home was entered before the card was mounted: install the built-in ships and list /ships before the first frame.
  home_refresh();
  return display_config();
}

// Quiet wake: settings and the key layout only (no restore/patch apply, no crash report, no /ships scan).
static display::Config load_config_quiet() {
  sys::settings::load();
  apply_layout();
  return display_config();
}

Flow boot() {
  sys::quietwake::set_hooks({quiet_autojoin, quiet_local_hour, quiet_cancel_hook, quiet_local_date});
  lua::api::set_autojoin([]() { return apps::wifi::autojoin(); });
  book_reader::register_builtin_entries();
  library_set_open_handler([](const char* path) { return book_reader::open(path); });
  g_boot_ms = hal::clock::millis();
  g_last_activity = g_boot_ms;
  g_keys.set_wake_hold((hal::input::raw() & hal::input::Power) != 0);
  g_flat = sleepmgr::battery_flat(hal::power::battery()) && !external_power();
  // Safe mode: Left+Right held at boot (Back down means "boot the other bank" instead and never matches the chord).
  if (sys::safemode::chord(hal::input::raw())) {
    sys::safemode::set_active(true);
    sys::radio::force_all_off();
    if (g_log) g_log("boot: safe mode (ships off, radios off, default display)");
  }
  // A quiet wake: a timer wake the lock screen armed (8L). Not with a flat battery or the safe-mode chord (the normal
  // boot handles both); Back held is still decided by Diagnostics::boot() first (S5).
  g_quiet = !g_flat && !sys::safemode::active() && sys::quietwake::pending(utc_now());
  g_stack.push(&home_screen);
  uint32_t id = 0;
  int32_t arg = 0, reader_arg = 0;
  if (!g_quiet && sleepmgr::resume_load(&id, &arg)) {
    sleepmgr::resume_clear();
    if (id == kSettings) push(&settings_screen);
    // Diagnostics is never restored after a wake: with Back blocked it trapped the user (session 1).
    else if (id == kReader) reader_arg = arg;  // reopened below: the book needs the card, which boot mounts
  }
  if (g_quiet) {
    dg().embed(&g_policy, quiet_draw, load_config_quiet);
    Diagnostics::FirstFrame ff;
    ff.baseline = quiet_baseline;
    ff.done = quiet_first_done;
    dg().set_first_frame(ff);
  } else {
    apps::lockscreen::clear_baseline();  // a normal boot repaints the panel: no clock baseline survives it
    dg().embed(&g_policy, boot_draw, load_config);
  }
  if (dg().boot() == Flow::Restart) return Flow::Restart;
  apps::clock::set_reminder_source(&reminder_source);
  apps::alarmui::boot();
  if (!g_quiet) {
    const char* line = nullptr;
    if (sys::backup::take_notice(&line)) {
      static const char* const kOkB[1] = {"OK"};
      g_batt_dlg.open("Settings", line, kOkB, 1, 0);
      g_batt_dlg_open = true;
    }
  }
  if (dg().self_test() == SelfTest::Failed) {  // "no other bank": stay on the reason
    g_quiet = false;
    push(&diagnostics_screen);
  }
  // Plan 2.6: sleeping in the reader wakes back into that book at its saved page (Back then returns to Home).
  g_last_top = g_stack.top();  // what the boot flow drew; the reader frame that follows is a screen change (Clean)
  if (reader_arg && g_stack.top() == &home_screen) book_reader::resume_open(reader_arg);
  return Flow::Run;
}

Flow loop_once() {
  const uint32_t now = hal::clock::millis();
  sys::radio::tick();  // idle Wi-Fi is released 60 s after its last holder (plan 1.7)
  sys::memlog::tick();  // one "mem:" line in /log.txt per awake hour, and at a wake after an hour (Phase 11)
  const uint8_t raw = hal::input::raw();
  if (g_quiet) {
    Flow qf;
    if (quiet_step(raw, now, &qf)) return qf;
  }
  // Keys first from the samples taken during the last refresh (in order, with their own times), then the live mask.
  // A press made while the panel refreshed is no longer lost; several presses are handled before one redraw.
  input::Event evs[kMaxKeyEvents];
  int ne = 0;
  uint32_t first_key_ms = 0, last_sample_ms = 0;
  {
    uint8_t sr = 0;
    uint32_t sms = 0;
    while (hal::input::take_sample(&sr, &sms)) {
      last_sample_ms = sms;
      const input::Event q = g_keys.poll(sr, sms);
      if (sr) {
        g_policy.on_key();
        g_last_activity = now;
      }
      if (q.key != input::Key::None && ne < kMaxKeyEvents) {
        if (!ne) first_key_ms = sms;
        evs[ne++] = q;
      }
    }
  }
  // The live mask is read before the samples were drained; its time must not be older than the last sample.
  const uint32_t live_ms = (ne || last_sample_ms) && (int32_t)(last_sample_ms - now) > 0 ? last_sample_ms : now;
  const input::Event e = g_keys.poll(raw, live_ms);
  if (e.key != input::Key::None && ne < kMaxKeyEvents) {
    if (!ne) first_key_ms = live_ms;
    evs[ne++] = e;
  }
  if (raw) {
    g_policy.on_key();
    g_last_activity = now;
  }

  if (dg().selftest_pending() && dg().selftest_step(raw, now) == Flow::Restart) return Flow::Restart;
  // Battery flat at wake: sleep again, but only after the self-test confirmed this image (3 unconfirmed boots would
  // otherwise roll the bank back on a flat battery).
  if (g_flat && dg().self_test() == SelfTest::Passed) {
    if (!external_power()) sleep_now(true);
    // A USB host or charger showed up (the SOF is not seen at the very first poll): do not sleep, run the normal UI.
    g_flat = g_flat_drawn = false;
    g_last_top = nullptr;
    g_clean_hint = true;  // the flat-battery screen leaves the panel: Clean, no ghost
    g_stack.mark_dirty();
  }
  if (g_flat) {  // the flat screen stays on the panel until sleep: never draw the stack over it
    g_policy.tick(board::PANEL_IDLE_SLEEP_MS);
    return Flow::Run;
  }

  if (g_stack.top() == &diagnostics_screen && dg().track(raw)) mark_dirty();

  // Reset and "leave safe mode" end in a restart; never while the image is still unconfirmed (S5: every boot counts).
  if (sys::reset::restart_requested() && dg().self_test() != SelfTest::Pending) {
    sys::reset::clear_request();
    return Flow::Restart;
  }
  battery_policy(now);
  if (apps::alarmui::tick(hal::clock::now())) mark_dirty();
  if (sys::safemode::radios_blocked() && (sys::radio::wifi_up() || sys::radio::ble_up())) sys::radio::force_all_off();

  for (int i = 0; i < ne && !g_sleep_req; i++) {
    const input::Event& ev = evs[i];
    g_last_activity = now;
    if (ev.key == input::Key::Power) g_sleep_req = true;  // 2.6: short press (and hold) sleeps; never reaches a screen
    else if (apps::alarmui::active()) {
      if (apps::alarmui::key(ev.key, ev.held)) mark_dirty();
    } else if (g_batt_dlg_open) {  // the "Battery low" dialog is modal: any dialog answer closes it
      if (!ev.held && g_batt_dlg.key(ev.key).kind != ui::Dialog::Kind::None) {
        g_batt_dlg_open = false;
        mark_dirty();
      }
    } else g_stack.key(ev.key, ev.held);
  }
  // S5: an unconfirmed boot must not sleep (each wake counts as a boot try); sleep once the self-test has finished.
  if (usb_drive_active() || wifi_transfer_active() || update_busy()) g_sleep_req = false;  // the drive is exporting the card: it ends only through its own exits
  if (g_sleep_req && dg().self_test() != SelfTest::Pending) sleep_now();
  g_stack.tick();
  harbor_background_tick();
  sys::tilt::service::tick();  // no-op unless the reader option or a ship holds the IMU
  {  // a tilt gesture (or a steered game's tilt) is user activity: it keeps the idle sleep away
    const uint32_t q = sys::tilt::service::activity_seq();
    if (q != g_tilt_seq) {
      g_tilt_seq = q;
      g_last_activity = now;
    }
  }
  if (!usb_drive_active() && !wifi_transfer_active()) apps::pages::background_tick();

  sleepmgr::IdleIn in;
  in.now_ms = now;
  in.boot_ms = g_boot_ms;
  in.last_activity_ms = g_last_activity;
  in.timeout_min = idle_timeout_min();
  in.usb_host = hal::power::usb_host();
  in.stay_awake_usb = sys::settings::get_int("sleep.usb_awake", 1) != 0;
  if (sleepmgr::idle_decision(in) == sleepmgr::Decision::Sleep && !usb_drive_active() && !apps::clock::keeps_awake() &&
      !wifi_transfer_active() && !harbor_busy() && !update_busy()) {
    g_sleep_kind = SleepKind::Idle;
    sleep_now();
  }

  // System screens redraw when the battery percent changes; the reader and ships are never redrawn for it.
  // ponytail: rate-limited to once per 30 s so a screen that never draws the sysui top bar cannot redraw every tick.
  static uint32_t s_batt_redraw_ms = 0;
  if (sysui::battery_changed() && g_stack.top() != &book_reader::reader_screen &&
      g_stack.top() != &lua::ship_screen::screen && g_stack.top() != &calibration_screen &&
      (s_batt_redraw_ms == 0 || now - s_batt_redraw_ms >= kBatteryRedrawMs)) {
    s_batt_redraw_ms = now ? now : 1;
    mark_dirty();
  }
  if (g_stack.dirty()) {
    sys::perf::Boost boost;  // draw at the boost clock: the frame reaches the panel sooner
    const uint32_t t_draw = hal::clock::millis();
    const bool woke = g_policy.asleep();
    const bool changed = g_stack.top() != g_last_top;
    g_last_top = g_stack.top();
    g_stack.draw();
    draw_overlays();
    const uint32_t t_drawn = hal::clock::millis();
    // A new screen gets a Fast (whole-panel partial, about 0.5 s) refresh, not a Clean one (about 1.3 s): the policy
    // still inserts a Clean refresh every disp.clean_every fast ones to clear ghosting. The reader and ships keep a
    // Clean refresh on open, because a page or a ship picture shows ghosting the most.
    const bool clean_open = changed && (g_stack.top() == &book_reader::reader_screen ||
                                        g_stack.top() == &lua::ship_screen::screen);
    hal::display::Mode mode = clean_open ? hal::display::Mode::Clean : hal::display::Mode::Fast;
    // ship.refresh('clean') hint (plan 4B): only while a ship screen is on top.
    if (g_stack.top() == &lua::ship_screen::screen && lua::ship_screen::take_refresh() == lua::api::Refresh::Clean)
      mode = hal::display::Mode::Clean;
    if (g_clean_hint) mode = hal::display::Mode::Clean;
    g_clean_hint = false;
    uint32_t busy = 0;
    hal::input::sample_start();  // keys pressed during this refresh are kept (hal/input_queue.h)
    g_policy.show(mode, &busy);
    hal::input::sample_stop();
    // Timing log (on-device tuning): only for redraws that a key started. The serial log never blocks (main.cpp).
    if (g_log && ne) {
      const uint32_t t_end = hal::clock::millis();
      char line[112];
      snprintf(line, sizeof line, "ui: keys %d, key->shown %lu ms (draw %lu, show %lu, panel %lu, %s%s)", ne,
               (unsigned long)(t_end - first_key_ms), (unsigned long)(t_drawn - t_draw),
               (unsigned long)(t_end - t_drawn), (unsigned long)busy, mode_label(g_policy.last_mode()),
               woke ? ", woke" : "");
      g_log(line);
    }
  }
  g_policy.tick(board::PANEL_IDLE_SLEEP_MS);
  return Flow::Run;
}

}  // namespace shell
}  // namespace apps
