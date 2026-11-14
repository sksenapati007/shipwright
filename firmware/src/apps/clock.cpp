#include "apps/clock.h"

#include <climits>
#include <stdio.h>
#include <string.h>

#include "apps/settings.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "gfx/digits.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "sys/powerlog.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "ui/chrome.h"
#include "ui/layout.h"

namespace apps {
namespace clock {
namespace {

namespace L = ui::layout;
using ui::chrome::Font;

constexpr int kDigitScale = 17;       // digital face: about 120 px tall
constexpr int kAgendaDigitScale = 7;
constexpr int kDialR = 180;           // analog face
constexpr int kDialTop = 28;          // under the top bar

const char* const kDays[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
const char* const kMonths[12] = {"January", "February", "March",     "April",   "May",      "June",
                                 "July",    "August",   "September", "October", "November", "December"};

constexpr uint32_t kIdleSliceMs = 1000;  // longest single hal::power::idle() call from the Clock
ReminderSource g_rem = nullptr;
bool g_active = false;
int64_t g_minute = -1;     // local minute index last put on the panel; -1 = nothing drawn / clock unset
int64_t g_clean_hour = -1; // local hour index of the last Clean

// ---- small helpers ----
int64_t local_now() { return timeutil::local_time(apps::shell::load_tz(), hal::clock::now()); }
int64_t floor_div(int64_t a, int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0); }

Face load_face() {
  const int32_t v = sys::settings::get_int(kFaceKey, 0);
  return v >= 0 && v < kFaceCount ? (Face)v : Face::Digital;
}
void store_face(Face f) {
  sys::settings::set_int(kFaceKey, (int32_t)f);
  sys::settings::save();  // no card: stays in memory
}

void hm(char* out, size_t cap, int64_t local_unix) {
  const timeutil::Civil c = timeutil::civil_from_unix(local_unix);
  ui::chrome::format_clock(out, cap, c.hour, c.minute, sys::settings::get_bool("clock.24h"));
}

// "Saturday 14 November"
void date_line(char* out, size_t cap, const timeutil::Civil& c) {
  snprintf(out, cap, "%s %d %s", kDays[c.weekday % 7], c.day, kMonths[(c.month - 1 + 12) % 12]);
}

// ---- today's events (streamed) ----
struct Ev {
  int64_t s, e;
  bool all;
  char title[48];
};

// Finds `"key":` in the line and parses a signed integer after it.
bool json_int(const char* line, const char* key, int64_t* out) {
  char pat[8];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(line, pat);
  if (!p) return false;
  p += strlen(pat);
  while (*p == ' ') p++;
  bool neg = false;
  if (*p == '-') neg = true, p++;
  if (*p < '0' || *p > '9') return false;
  int64_t v = 0;
  while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
  *out = neg ? -v : v;
  return true;
}
bool json_bool(const char* line, const char* key) {
  char pat[10];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(line, pat);
  return p && strncmp(p + strlen(pat), "true", 4) == 0;
}
void json_str(const char* line, const char* key, char* out, size_t cap) {
  out[0] = 0;
  char pat[8];
  snprintf(pat, sizeof pat, "\"%s\":\"", key);
  const char* p = strstr(line, pat);
  if (!p) return;
  p += strlen(pat);
  size_t n = 0;
  while (*p && *p != '"' && n + 1 < cap) {
    char ch = *p;
    if (*p == '\\' && p[1]) {
      p++;
      ch = *p;
      if (*p == 'n' || *p == 't') ch = ' ';
      else if (*p == 'u') {  // ponytail: \uXXXX is shown as '?', upgrade path: decode to UTF-8 for glyphs the font has
        out[n++] = '?';
        for (int i = 0; i < 5 && *p; i++) p++;
        continue;
      }
    }
    out[n++] = ch;
    p++;
  }
  out[n] = 0;
}

// Reads /data/calendar.jsonl in 512 byte chunks, one line at a time (the file is sorted by start; 2000 lines at most),
// keeps the first `max` events that overlap [day_start, day_end) (UTC), stops once a start is past the day.
int load_today(int64_t day_start, int64_t day_end, Ev* out, int max, bool* have_file) {
  *have_file = false;
  if (!hal::fs::mounted()) return 0;
  hal::fs::File* f = hal::fs::open(kCalendarPath, "r");
  if (!f) return 0;
  *have_file = true;
  char line[1024];
  size_t ln = 0;
  int n = 0;
  bool done = false;
  uint8_t chunk[512];
  auto take_line = [&]() {
    line[ln] = 0;
    ln = 0;
    int64_t s, e;
    if (!json_int(line, "s", &s)) return;
    if (!json_int(line, "e", &e) || e <= s) e = s + 1;
    if (s >= day_end) {
      done = true;
      return;
    }
    if (e <= day_start) return;
    if (n >= max) {
      done = true;
      return;
    }
    out[n].s = s;
    out[n].e = e;
    out[n].all = json_bool(line, "all");
    json_str(line, "t", out[n].title, sizeof out[n].title);
    if (!out[n].title[0]) snprintf(out[n].title, sizeof out[n].title, "(no title)");
    n++;
  };
  for (;;) {
    const size_t got = hal::fs::read(f, chunk, sizeof chunk);
    if (got == 0) break;
    for (size_t i = 0; i < got && !done; i++) {
      const char c = (char)chunk[i];
      if (c == '\n') {
        take_line();
      } else if (c != '\r') {
        if (ln + 1 < sizeof line) line[ln++] = c;
        // else: longer than the buffer, the leading fields (s, e, all, t) are enough
      }
    }
    if (done) break;
  }
  if (!done && ln > 0) take_line();
  hal::fs::close(f);
  return n;
}

// ---- drawing pieces ----
int isqrt(int v) {
  int r = 0;
  while ((r + 1) * (r + 1) <= v) r++;
  return r;
}
// sin of k * 6 degrees times 1000, k = 0..15 is 0..90 degrees (exact integers keep the golden stable).
const int kSin6[16] = {0, 105, 208, 309, 407, 500, 588, 669, 743, 809, 866, 914, 951, 978, 995, 1000};
int sin60(int k) {  // k in 0..59, 6 degree steps clockwise from 12
  k = ((k % 60) + 60) % 60;
  int sgn = 1;
  if (k >= 30) k -= 30, sgn = -1;
  const int v = k <= 15 ? kSin6[k] : kSin6[30 - k];
  return sgn * v;
}
int cos60(int k) { return sin60(k + 15); }

void thick_line(gfx::Target& t, int x0, int y0, int x1, int y1, int w) {
  const int dx = x1 - x0, dy = y1 - y0;
  const int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
  const int steps = ax > ay ? ax : ay;
  for (int i = 0; i <= steps; i++) {
    const int x = steps ? x0 + dx * i / steps : x0;
    const int y = steps ? y0 + dy * i / steps : y0;
    t.fill(x - w / 2, y - w / 2, w, w, gfx::Ink::Black);
  }
}
// k-th 6 degree step: end of a spoke from (cx, cy) between radii r0 and r1.
void spoke(gfx::Target& t, int cx, int cy, int k, int r0, int r1, int w) {
  const int sx = sin60(k), cy_ = cos60(k);
  thick_line(t, cx + sx * r0 / 1000, cy - cy_ * r0 / 1000, cx + sx * r1 / 1000, cy - cy_ * r1 / 1000, w);
}
void ring(gfx::Target& t, int cx, int cy, int r, int thick) {
  const int ri = r - thick;
  for (int dy = -r; dy <= r; dy++) {
    const int xo = isqrt(r * r - dy * dy);
    const int xi2 = ri * ri - dy * dy;
    if (xi2 <= 0) {
      t.fill(cx - xo, cy + dy, 2 * xo + 1, 1, gfx::Ink::Black);
    } else {
      const int xi = isqrt(xi2);
      t.fill(cx - xo, cy + dy, xo - xi, 1, gfx::Ink::Black);
      t.fill(cx + xi + 1, cy + dy, xo - xi, 1, gfx::Ink::Black);
    }
  }
}

void hints(ui::chrome::Painter& p) { sysui::hint_bar(p, "Back", "", "< Face", "Face >"); }

void draw_unset(ui::chrome::Painter& p) {
  sysui::top_bar(p, "Clock");
  sysui::draw_note(p, ui::chrome::Painter::content_rect(), "clock", "Clock not set",
                   "The clock has no time yet.", "Set it in Settings > Time, or sync over Wi-Fi.");
  sysui::hint_bar(p, "Back", "", "", "");
}

void draw_digital(ui::chrome::Painter& p, int64_t local) {
  sysui::top_bar(p, "Clock");
  const ui::chrome::Rect c = ui::chrome::Painter::content_rect();
  const timeutil::Civil cv = timeutil::civil_from_unix(local);
  const bool h24 = sys::settings::get_bool("clock.24h");
  int h = cv.hour;
  const bool pm = h >= 12;
  if (!h24) h = h % 12 == 0 ? 12 : h % 12;
  char tm[8];
  if (h24) snprintf(tm, sizeof tm, "%02d:%02d", h, cv.minute);
  else snprintf(tm, sizeof tm, "%d:%02d", h, cv.minute);
  int scale = kDigitScale;
  while (scale > 1 && gfx::digits::width(tm, scale) > L::CONTENT_W) scale--;
  const int dw = gfx::digits::width(tm, scale);
  const int y = c.y + 150;
  gfx::digits::draw(p.target(), L::center_x(dw), y, scale, tm);
  int y2 = y + gfx::digits::height(scale) + 14;
  if (!h24) {
    p.text_right(L::center_x(dw) + dw, y2, pm ? "PM" : "AM", Font::LargeBold);
    y2 += p.line_h(Font::LargeBold) + 4;
  }
  y2 += 26;
  p.target().hline(L::MARGIN, y2, L::CONTENT_W, 1);
  y2 += 22;
  char d[48];
  date_line(d, sizeof d, cv);
  p.text_centered(L::SCREEN_W / 2, y2, d, Font::LargeBold);
  y2 += p.line_h(Font::LargeBold) + 6;
  snprintf(d, sizeof d, "%d", cv.year);
  p.text_centered(L::SCREEN_W / 2, y2, d, Font::Body);
  hints(p);
}

void draw_analog(ui::chrome::Painter& p, int64_t local) {
  sysui::top_bar(p, "Clock");
  const ui::chrome::Rect c = ui::chrome::Painter::content_rect();
  const timeutil::Civil cv = timeutil::civil_from_unix(local);
  const int cx = L::SCREEN_W / 2, cy = c.y + kDialTop + kDialR + 4;
  gfx::Target& t = p.target();
  ring(t, cx, cy, kDialR, 4);
  for (int k = 0; k < 60; k += 5) spoke(t, cx, cy, k, kDialR - (k % 15 == 0 ? 30 : 20), kDialR - 8, k % 15 == 0 ? 6 : 4);
  const int hk = ((cv.hour % 12) * 60 + cv.minute) / 12;  // 6 degree steps: the hour hand moves every 12 minutes
  spoke(t, cx, cy, hk, 0, 100, 8);
  spoke(t, cx, cy, cv.minute, 0, 150, 5);
  t.fill(cx - 8, cy - 8, 17, 17, gfx::Ink::Black);
  t.fill(cx - 3, cy - 3, 7, 7, gfx::Ink::White);
  char d[48];
  date_line(d, sizeof d, cv);
  int y = cy + kDialR + 34;
  p.text_centered(L::SCREEN_W / 2, y, d, Font::LargeBold);
  y += p.line_h(Font::LargeBold) + 6;
  char tm[12];
  hm(tm, sizeof tm, local);
  p.text_centered(L::SCREEN_W / 2, y, tm, Font::Body);
  hints(p);
}

void draw_agenda(ui::chrome::Painter& p, int64_t local) {
  sysui::top_bar(p, "Agenda");
  const ui::chrome::Rect c = ui::chrome::Painter::content_rect();
  const timeutil::Civil cv = timeutil::civil_from_unix(local);
  const bool h24 = sys::settings::get_bool("clock.24h");
  int y = c.y + 12;
  char d[48];
  date_line(d, sizeof d, cv);
  p.text(L::MARGIN, y, d, Font::LargeBold);
  // time, right side of the heading line, in small pixel digits
  char tm[8];
  int h = cv.hour;
  if (!h24) h = h % 12 == 0 ? 12 : h % 12;
  snprintf(tm, sizeof tm, h24 ? "%02d:%02d" : "%d:%02d", h, cv.minute);
  y += p.line_h(Font::LargeBold) + 10;
  gfx::digits::draw(p.target(), L::MARGIN, y, kAgendaDigitScale, tm);
  y += gfx::digits::height(kAgendaDigitScale) + 14;

  const int64_t day0 = floor_div(local, 86400) * 86400;  // local midnight, as a local-clock value
  const int64_t off = local - hal::clock::now();         // local minus UTC
  Ev ev[kMaxEvents];
  bool have = false;
  const int ne = load_today(day0 - off, day0 + 86400 - off, ev, kMaxEvents, &have);
  y += sysui::draw_section(p, y, "Today");
  if (ne == 0) {
    sysui::draw_para(p, L::MARGIN, y + 6, L::CONTENT_W, have ? "No events today." : "No calendar synced yet.",
                     Font::Body);
    y += ui::layout::ROW1_H;
  }
  for (int i = 0; i < ne; i++) {
    sysui::Row r;
    r.icon = "calendar";
    char ttl[48], sub[48], a[12], b[12];
    p.fit(ev[i].title, Font::BodyBold, L::CONTENT_W - L::TEXT_X - L::MARGIN, ttl, sizeof ttl);
    r.label = ttl;
    r.two_line = true;
    r.chevron = false;
    if (ev[i].all) snprintf(sub, sizeof sub, "All day");
    else if (ev[i].s < day0 - off) {
      hm(b, sizeof b, ev[i].e + off);
      snprintf(sub, sizeof sub, "Until %s", b);
    } else {
      hm(a, sizeof a, ev[i].s + off);
      hm(b, sizeof b, ev[i].e + off);
      snprintf(sub, sizeof sub, "%s - %s", a, b);
    }
    r.sub = sub;
    y += sysui::draw_row(p, y, r);
  }
  y += sysui::draw_section(p, y, "Reminders");
  Reminder rem[kMaxReminders];
  const int nr = g_rem ? g_rem(hal::clock::now(), rem, kMaxReminders) : 0;
  if (nr <= 0) sysui::draw_para(p, L::MARGIN, y + 6, L::CONTENT_W, "No reminders.", Font::Body);
  for (int i = 0; i < nr && i < kMaxReminders; i++) {
    sysui::Row r;
    r.icon = "bell";
    char ttl[48], when[24], a[12];
    p.fit(rem[i].text, Font::Body, L::CONTENT_W - L::TEXT_X - L::MARGIN - 110, ttl, sizeof ttl);
    r.label = ttl;
    r.chevron = false;
    const int64_t at = rem[i].at + off;
    const timeutil::Civil rc = timeutil::civil_from_unix(at);
    hm(a, sizeof a, at);
    if (at >= day0 && at < day0 + 86400) snprintf(when, sizeof when, "%s", a);
    else snprintf(when, sizeof when, "%d %.3s %s", rc.day, kMonths[(rc.month - 1 + 12) % 12], a);
    r.trail = when;
    y += sysui::draw_row(p, y, r);
  }
  hints(p);
}

void render() {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  if (!hal::clock::rtc_ok()) {
    draw_unset(p);
    return;
  }
  const int64_t local = local_now();
  switch (load_face()) {
    case Face::Analog: draw_analog(p, local); break;
    case Face::Agenda: draw_agenda(p, local); break;
    default: draw_digital(p, local); break;
  }
}

// ---- screen callbacks ----
void c_enter() {
  g_active = true;
  g_minute = hal::clock::rtc_ok() ? floor_div(local_now(), 60) : -1;
  g_clean_hour = g_minute < 0 ? -1 : floor_div(g_minute, 60);
  apps::shell::request_clean();  // the always-on clock starts from a Clean frame (g_clean_hour counts it)
}
void c_leave() { g_active = false; }

void c_key(input::Key k, bool held) {
  if (k == input::Key::Left || k == input::Key::Right) {
    if (held) return;
    const int n = (int)load_face() + (k == input::Key::Right ? 1 : kFaceCount - 1);
    store_face((Face)(n % kFaceCount));
    apps::shell::mark_dirty();
    return;
  }
  if (k == input::Key::None) return;
  apps::shell::pop();
}

void c_tick() {
  if (!hal::clock::rtc_ok()) {  // unset: one page, no minute ticks; a later set shows the face with a Clean
    if (g_minute >= 0) g_minute = -1;
    return;
  }
  const int64_t local = local_now();
  const int64_t m = floor_div(local, 60);
  if (m != g_minute) {
    const bool was_unset = g_minute < 0;
    const int64_t hour = floor_div(m, 60);
    const bool clean = was_unset || hour != g_clean_hour;
    g_minute = m;
    // The shell draws (stack + overlays, so an open alarm / battery dialog stays on the panel); Fast unless Clean is asked.
    if (clean) apps::shell::request_clean();
    else apps::shell::mark_dirty();
    if (clean) g_clean_hour = hour;
    return;
  }
  // Idle toward the next minute boundary in short slices. Light sleep wakes on a key; when idle() cannot light-sleep
  // (USB host, charger, radio, or the sleep gate's key / detect windows) it only delays, so a slice must stay short:
  // keys, Power and alarm dialogs stay live and the task watchdog is fed between slices.
  if (apps::shell::stack().dirty()) return;  // something (alarm dialog, battery) wants a draw first
  if (sys::powerlog::light_sleep_allowed_now()) {
    const int64_t sec = ((local % 60) + 60) % 60;
    uint32_t ms = (uint32_t)((60 - sec) * 1000);
    if (ms > kIdleSliceMs) ms = kIdleSliceMs;
    hal::power::idle(ms);
  }
}

void c_draw() { render(); }

}  // namespace

void set_reminder_source(ReminderSource fn) { g_rem = fn; }
Face face() { return load_face(); }
bool keeps_awake() { return g_active && hal::clock::rtc_ok(); }  // only while a face is ticking
void reset() {
  g_rem = nullptr;
  g_active = false;
  g_minute = g_clean_hour = -1;
}

namespace shell_screens {
const ui::Screen clock_screen = {c_enter, c_key, c_tick, c_draw, c_leave};
}

}  // namespace clock
}  // namespace apps
