#include "apps/timer.h"

#include <stdio.h>
#include <string.h>

#include "apps/focus.h"
#include "apps/reminders.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "gfx/digits.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/wake.h"
#include "sys/alarm.h"
#include "sys/reminders.h"
#include "ui/widgets.h"

namespace apps {
using sys::alarm::Alarm;
using sys::alarm::Kind;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

// ============================================================================================================
// alarmui: the alarm dialog
// ============================================================================================================
namespace alarmui {
namespace {
ui::Dialog g_dlg;
bool g_open = false, g_woke = false, g_booted = false;
Kind g_kind = Kind::Timer;
Alarm g_alarm;
char g_msg[96] = "";
const char* g_opts[2] = {"OK", "OK"};

void fmt_dur(char* out, size_t cap, uint32_t s) { snprintf(out, cap, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)); }

void timer_message(const Alarm& a, char* out, size_t cap) {
  char d[16];
  fmt_dur(d, cap < sizeof d ? cap : sizeof d, a.dur_s);
  snprintf(out, cap, "Time's up \xC2\xB7 %s", d);
}
void timer_answer(const Alarm& a, int choice) {
  if (choice == 1 && a.dur_s > 0) {  // Restart: the same length again from now
    Alarm n = a;
    n.due = hal::clock::now() + a.dur_s;
    sys::alarm::set(Kind::Timer, n);
  } else {
    sys::alarm::clear(Kind::Timer);
  }
}
const sys::alarm::Handler kTimerHandler = {"Timer", {"OK", "Restart"}, timer_message, timer_answer};

void open_for(Kind k, const Alarm& a) {
  const sys::alarm::Handler* h = sys::alarm::handler(k);
  g_kind = k;
  g_alarm = a;
  if (h) {
    g_opts[0] = h->opt[0];
    g_opts[1] = h->opt[1];
    h->message(a, g_msg, sizeof g_msg);
    g_dlg.open(h->title, g_msg, g_opts, h->opt[1] ? 2 : 1, 0);
  } else {  // no owner registered: a plain notice that clears the alarm
    g_opts[0] = "OK";
    snprintf(g_msg, sizeof g_msg, "%s", a.text);
    g_dlg.open("Alarm", g_msg, g_opts, 1, 0);
  }
  g_open = true;
}
}  // namespace

void boot() {
  if (!g_booted) {
    g_booted = true;
    g_woke = hal::wake::timer_wake();  // before anything light-sleeps and overwrites the cause
  }
  sys::alarm::set_handler(Kind::Timer, &kTimerHandler);
  reminders_app::register_handler();
  apps::focus::register_handler();
  sys::alarm::load();
  // The card may hold reminders Harbor pushed or the USB drive changed: re-arm from the file (no card: slot untouched).
  sys::reminders::sync_alarm();
}
bool woke_by_timer() { return g_woke; }
bool active() { return g_open; }
const char* dialog_message() { return g_open ? g_msg : ""; }

void reset() {
  g_open = false;
  g_woke = g_booted = false;
  g_msg[0] = 0;
  g_dlg = ui::Dialog();
}

bool tick(int64_t now) {
  if (g_open) return false;
  Kind k;
  Alarm a;
  if (!sys::alarm::next_due(now, &k, &a)) return false;
  open_for(k, a);
  return true;
}

bool key(input::Key k, bool held) {
  if (!g_open || held) return false;
  const ui::Dialog::Result r = g_dlg.key(k);
  if (r.kind == ui::Dialog::Kind::None) return k == input::Key::Left || k == input::Key::Right || k == input::Key::Prev ||
                                               k == input::Key::Next;  // selection moved: redraw
  const int choice = r.kind == ui::Dialog::Kind::Chosen ? r.index : 0;  // Back = the first answer
  g_open = false;
  const sys::alarm::Handler* h = sys::alarm::handler(g_kind);
  if (h && h->answer) h->answer(g_alarm, choice);
  else sys::alarm::clear(g_kind);
  return true;
}

void draw(uint8_t* fb) {
  if (!g_open) return;
  ui::Canvas c(fb);
  g_dlg.draw(c);
}
}  // namespace alarmui

// ============================================================================================================
// Timer app
// ============================================================================================================
namespace timer {
namespace {
constexpr int kPresets[4] = {1, 5, 10, 25};  // minutes
constexpr int kFocusMin = 0, kFocusSec = 1, kFocusPreset0 = 2, kFocusStopwatch = 6, kFocusN = 7;
constexpr int kMaxSet = 99 * 60 + 59;

Mode g_mode = Mode::Timer;
int g_set = 10 * 60;
int g_focus = kFocusMin;
bool g_paused = false;
int g_paused_left = 0;
// Stopwatch (monotonic millis; ponytail: not kept across deep sleep, upgrade path: store the start unix in RTC).
bool g_sw_run = false;
uint32_t g_sw_start = 0, g_sw_acc = 0;
int64_t g_shown = -1;  // what the last frame drew: remaining seconds / stopwatch seconds

int remaining_s() {
  Alarm a;
  if (!sys::alarm::get(Kind::Timer, &a)) return 0;
  const int64_t left = a.due - hal::clock::now();
  return left < 0 ? 0 : (int)left;
}
int total_s() {
  Alarm a;
  return sys::alarm::get(Kind::Timer, &a) ? (int)a.dur_s : g_set;
}
uint32_t sw_ms() { return g_sw_acc + (g_sw_run ? hal::clock::millis() - g_sw_start : 0); }

void start_timer(int secs) {
  if (secs < 1) return;
  Alarm a;
  a.due = hal::clock::now() + secs;
  a.dur_s = (uint32_t)secs;
  snprintf(a.text, sizeof a.text, "Timer");
  sys::alarm::set(Kind::Timer, a);
  g_paused = false;
}

// A held arrow key adds the big step minus the 1 that its key-down press already added (10 min, 15 s in total).
void adjust(int dir, bool held) {
  if (g_focus == kFocusMin) {
    int m = g_set / 60 + dir * (held ? 9 : 1);
    m = ((m % 100) + 100) % 100;
    g_set = m * 60 + g_set % 60;
  } else if (g_focus == kFocusSec) {
    int s = g_set % 60 + dir * (held ? 14 : 1);
    s = ((s % 60) + 60) % 60;
    g_set = g_set / 60 * 60 + s;
  }
  if (g_set > kMaxSet) g_set = kMaxSet;
}

void enter() {
  g_shown = -1;
  shell::mark_dirty();
}

void key_set(input::Key k, bool held) {
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Left:
      if (held) return;  // the focus already moved on key-down
      g_focus = (g_focus + kFocusN - 1) % kFocusN;
      break;
    case input::Key::Right:
      if (held) return;
      g_focus = (g_focus + 1) % kFocusN;
      break;
    case input::Key::Prev: adjust(+1, held); break;
    case input::Key::Next: adjust(-1, held); break;
    case input::Key::Ok:
      if (held) return;
      if (g_focus >= kFocusPreset0 && g_focus < kFocusStopwatch) {
        g_set = kPresets[g_focus - kFocusPreset0] * 60;
        start_timer(g_set);
      } else if (g_focus == kFocusStopwatch) {
        g_mode = Mode::Stopwatch;
      } else {
        start_timer(g_set);
      }
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key_run(input::Key k, bool held) {
  if (held) return;
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Ok:
      if (g_paused) {
        start_timer(g_paused_left);  // resume: the same total is lost (dur = what is left), fine for a countdown
        Alarm a;
        if (sys::alarm::get(Kind::Timer, &a)) {
          a.dur_s = (uint32_t)g_set;  // keep the original length for the progress bar and "Restart"
          sys::alarm::set(Kind::Timer, a);
        }
      } else {
        g_paused_left = remaining_s();
        sys::alarm::clear(Kind::Timer);
        g_paused = true;
      }
      break;
    case input::Key::Left:  // cancel
      sys::alarm::clear(Kind::Timer);
      g_paused = false;
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key_sw(input::Key k, bool held) {
  switch (k) {
    case input::Key::Back:
      if (!held) shell::pop();
      return;
    case input::Key::Ok:
      if (held) {  // reset
        g_sw_run = false;
        g_sw_acc = 0;
      } else if (g_sw_run) {
        g_sw_acc = sw_ms();
        g_sw_run = false;
      } else {
        g_sw_start = hal::clock::millis();
        g_sw_run = true;
      }
      break;
    case input::Key::Left:
    case input::Key::Right:
      if (held) return;
      g_mode = Mode::Timer;
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key(input::Key k, bool held) {
  if (g_mode == Mode::Stopwatch) key_sw(k, held);
  else if (sys::alarm::get(Kind::Timer, nullptr) || g_paused) key_run(k, held);
  else key_set(k, held);
}

void tick() {
  int64_t v = -1;
  if (g_mode == Mode::Stopwatch) v = g_sw_run ? (int64_t)(sw_ms() / 1000) : g_shown;
  else if (sys::alarm::get(Kind::Timer, nullptr)) v = remaining_s();
  if (v != g_shown) {
    g_shown = v;
    shell::mark_dirty();
  }
}

// ---- drawing ----
int fit_scale(const char* s, int max_w) {
  int sc = 17;
  while (sc > 1 && gfx::digits::width(s, sc) > max_w) sc--;
  return sc;
}

void fmt_clock(char* out, size_t cap, int s) { snprintf(out, cap, "%02d:%02d", s / 60, s % 60); }
void fmt_hms(char* out, size_t cap, uint32_t s) {
  if (s >= 3600) snprintf(out, cap, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s % 3600 / 60), (unsigned)(s % 60));
  else snprintf(out, cap, "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

// Digits centred on the axis with the top at y; returns the scale.
int big(Painter& p, int y, const char* s) {
  const int sc = fit_scale(s, L::CONTENT_W);
  gfx::digits::draw(p.target(), L::center_x(gfx::digits::width(s, sc)), y, sc, s);
  return sc;
}

void draw_set(Painter& p) {
  sysui::top_bar(p, "Timer");
  gfx::Target& t = p.target();
  const int sc = 17;
  const char* z = "00";
  const int wf = gfx::digits::width(z, sc), wc = gfx::digits::width(":", sc);
  constexpr int kColonGap = 26;  // clear of the focus box (12 px padding)
  const int total_w = wf + kColonGap + wc + kColonGap + wf;
  const int x0 = L::center_x(total_w), y = 150, pad = 12, h = gfx::digits::height(sc);
  char mm[4], ss[4];
  snprintf(mm, sizeof mm, "%02d", g_set / 60);
  snprintf(ss, sizeof ss, "%02d", g_set % 60);
  const int xc = x0 + wf + kColonGap, xs = xc + wc + kColonGap;
  auto field = [&](int x, const char* v, bool sel) {
    if (sel) t.fill(x - pad, y - pad, wf + 2 * pad, h + 2 * pad, gfx::Ink::Black);
    gfx::digits::draw(t, x, y, sc, v, sel ? gfx::Ink::White : gfx::Ink::Black);
  };
  field(x0, mm, g_focus == kFocusMin);
  gfx::digits::draw(t, xc, y, sc, ":");
  field(xs, ss, g_focus == kFocusSec);
  p.text_centered(x0 + wf / 2, y + h + pad + 8, "min", Font::Small);
  p.text_centered(xs + wf / 2, y + h + pad + 8, "sec", Font::Small);
  // presets
  const int py = 400, ph = 72, gap = 10;
  const int pw = (L::CONTENT_W - 3 * gap) / 4;
  for (int i = 0; i < 4; i++) {
    const int px = L::MARGIN + i * (pw + gap);
    const bool sel = g_focus == kFocusPreset0 + i;
    char lab[8];
    snprintf(lab, sizeof lab, "%d", kPresets[i]);
    if (sel) t.fill(px, py, pw, ph, gfx::Ink::Black);
    else t.frame(px, py, pw, ph, 2);
    const gfx::Ink ink = sel ? gfx::Ink::White : gfx::Ink::Black;
    p.text_centered(px + pw / 2, py + 10, lab, Font::LargeBold, ink);
    p.text_centered(px + pw / 2, py + ph - p.line_h(Font::Small) - 8, "min", Font::Small, ink);
  }
  const int sy = py + ph + 36, sh = L::BUTTON_H;
  const bool ssel = g_focus == kFocusStopwatch;
  if (ssel) t.fill(L::MARGIN, sy, L::CONTENT_W, sh, gfx::Ink::Black);
  else t.frame(L::MARGIN, sy, L::CONTENT_W, sh, 2);
  p.text_centered(L::SCREEN_W / 2, sy + L::center(sh, p.line_h(Font::BodyBold)), "Stopwatch", Font::BodyBold,
                  ssel ? gfx::Ink::White : gfx::Ink::Black);
  p.status_line(hal::clock::rtc_ok() ? "Up / Down: change   Left / Right: pick" : "Clock not set: timer will not wake");
  const char* ok = g_focus == kFocusStopwatch ? "open" : "start";
  sysui::hint_bar(p, "back", ok, "prev", "next");
}

void draw_run(Painter& p) {
  sysui::top_bar(p, "Timer");
  gfx::Target& t = p.target();
  const int left = g_paused ? g_paused_left : remaining_s();
  char s[12];
  fmt_clock(s, sizeof s, left);
  big(p, 170, s);
  // progress: elapsed share of the set length
  const int total = g_paused ? g_set : total_s();
  const int bx = L::MARGIN, bw = L::CONTENT_W, by = 360, bh = 16;
  t.frame(bx, by, bw, bh, 2);
  const int done = total > 0 ? (int)((int64_t)(total - left) * (bw - 4) / total) : 0;
  if (done > 0) t.fill(bx + 2, by + 2, done > bw - 4 ? bw - 4 : done, bh - 4, gfx::Ink::Black);
  char of[32];
  fmt_clock(s, sizeof s, total);
  snprintf(of, sizeof of, g_paused ? "Paused \xC2\xB7 of %s" : "of %s", s);
  p.text_centered(L::SCREEN_W / 2, by + bh + 16, of, Font::Body);
  p.status_line(g_paused ? "Paused: Ok resumes, Left cancels" : "Back keeps it running");
  sysui::hint_bar(p, "close", g_paused ? "resume" : "pause", "cancel", "");
}

void draw_sw(Painter& p) {
  sysui::top_bar(p, "Stopwatch");
  char s[16];
  fmt_hms(s, sizeof s, sw_ms() / 1000);
  big(p, 170, s);
  p.text_centered(L::SCREEN_W / 2, 330, g_sw_run ? "Running" : (sw_ms() ? "Stopped" : "Ready"), Font::Body);
  p.status_line("Hold Ok: reset");
  sysui::hint_bar(p, "close", g_sw_run ? "stop" : "start", "timer", "");
}

void draw() {
  Painter p(hal::display::fb());
  p.target().clear();
  if (g_mode == Mode::Stopwatch) draw_sw(p);
  else if (sys::alarm::get(Kind::Timer, nullptr) || g_paused) draw_run(p);
  else draw_set(p);
}
}  // namespace

Mode mode() { return g_mode; }
bool running() { return sys::alarm::get(Kind::Timer, nullptr); }
bool paused() { return g_paused; }
int set_seconds() { return g_set; }
int focus() { return g_focus; }
bool stopwatch_running() { return g_sw_run; }
uint32_t stopwatch_ms() { return sw_ms(); }
void reset() {
  g_mode = Mode::Timer;
  g_set = 10 * 60;
  g_focus = kFocusMin;
  g_paused = false;
  g_paused_left = 0;
  g_sw_run = false;
  g_sw_start = g_sw_acc = 0;
  g_shown = -1;
}
}  // namespace timer

namespace shell {
const ui::Screen timer_screen = {timer::enter, timer::key, timer::tick, timer::draw, nullptr};
}  // namespace shell
}  // namespace apps
