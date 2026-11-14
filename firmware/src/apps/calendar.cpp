// Calendar app (Phase 7B): see apps/calendar.h. Month view is a calendar grid (weekday header, one cell per day with
// the day number on top and up to three event dots under it, today as an inverted number, the selected day boxed),
// "MON 7 Sep" on the status line. The day view lists the day's events as two-line rows; the event view shows the title,
// the time span, the place and the note. Drawn on the Shipwright chrome (layout grid, top bar, hint bar).
#include "apps/calendar.h"

#include <stdio.h>
#include <string.h>

#include "apps/settings.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "sys/calstore.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "ui/chrome.h"
#include "ui/layout.h"

namespace apps {
namespace calendar {

namespace cs = sys::calstore;
namespace L = ui::layout;
using ui::chrome::Font;

namespace {

// Month grid geometry, from the layout grid: seven columns centred on the screen, a weekday header, tall cells.
constexpr int COLS = 7;
constexpr int CELL_W = 64;
constexpr int CELL_H = 100;
constexpr int GRID_W = COLS * CELL_W;
constexpr int GRID_X = L::center_x(GRID_W);
constexpr int HEAD_H = 34;
constexpr int GRID_PAD = 6;       // content top to the weekday header
constexpr int NUM_TOP = 8;        // cell top to the number box
constexpr int NUM_PADX = 6, NUM_PADY = 2;
constexpr int DOT = 8, DOT_GAP = 5, DOT_MAX = 3;
constexpr int DOT_FROM_BOTTOM = 22;
constexpr int NOTE_GAP = 10;

const char* const kMonths[12] = {"January", "February", "March",     "April",   "May",      "June",
                                 "July",    "August",   "September", "October", "November", "December"};
const char* const kMon3[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
const char* const kDay3[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* const kDayCaps[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};

View g_view = View::Month;
int32_t g_day = 0;            // selected local day
int32_t g_today = 0;
bool g_today_valid = false;   // the RTC holds a real time
int g_ws = 0;                 // week start, 0 = Sunday
timeutil::Tz g_tz;
bool g_ready = false;

int g_list[cs::DAY_LIST_MAX];
int g_list_n = 0;
int g_sel = 0, g_top = 0;     // day list selection and first visible row

int32_t g_counts_first = INT32_MIN;  // first day of the cached 42-day count window
uint8_t g_counts[42];

void refresh_today() {
  g_today_valid = hal::clock::rtc_ok();
  g_today = cs::local_day(g_tz, hal::clock::now());
}

void load_day_list() {
  g_list_n = cs::events_on(g_day, g_list, cs::DAY_LIST_MAX);
  if (g_sel >= g_list_n) g_sel = g_list_n ? g_list_n - 1 : 0;
  if (g_sel < 0) g_sel = 0;
}

void set_day(int32_t d) {
  g_day = d;
  g_sel = g_top = 0;
  load_day_list();
}

int rows_per_page() {
  const int n = ui::chrome::Painter::content_rect(true).h / L::ROW2_H;
  return n < 1 ? 1 : n;
}
void clamp_window() {
  const int rows = rows_per_page();
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + rows) g_top = g_sel - rows + 1;
  if (g_top > g_list_n - rows) g_top = g_list_n - rows;
  if (g_top < 0) g_top = 0;
}

// Same day number in the month `delta` months away (clamped to that month's length).
int32_t add_months(int32_t day, int delta) {
  int y, m, d;
  cs::civil_from_days(day, &y, &m, &d);
  int mi = y * 12 + (m - 1) + delta;
  y = mi / 12;
  m = mi % 12 + 1;
  const int dim = cs::days_in_month(y, m);
  return cs::days_from_civil(y, m, d > dim ? dim : d);
}

void enter() {
  g_tz = shell::load_tz();
  g_ws = sys::settings::get_int("cal.week_start") % 7;
  if (g_ws < 0) g_ws += 7;
  cs::load(g_tz);
  refresh_today();
  g_view = View::Month;
  g_counts_first = INT32_MIN;
  int32_t d = g_today;
  if (!g_today_valid && cs::count() > 0) d = cs::info(0).day0;  // no clock: open where the events are
  set_day(d);
  g_ready = true;
  shell::mark_dirty();
}

void leave() {
  g_ready = false;
  cs::unload();
  g_counts_first = INT32_MIN;
}

void key(input::Key k, bool held) {
  using input::Key;
  switch (g_view) {
    case View::Month:
      switch (k) {
        case Key::Back:
          if (!held) shell::pop();
          return;
        case Key::Ok:
          if (held) {
            refresh_today();
            set_day(g_today);
          } else {
            g_view = View::Day;
            g_sel = g_top = 0;
            load_day_list();
          }
          break;
        // The arrow keys give their short press on key-down, so a hold first moved the day (or week): undo that
        // step, then jump a month from the day the press started on.
        case Key::Left: set_day(held ? add_months(g_day + 1, -1) : g_day - 1); break;
        case Key::Right: set_day(held ? add_months(g_day - 1, 1) : g_day + 1); break;
        case Key::Prev: set_day(held ? add_months(g_day + 7, -1) : g_day - 7); break;
        case Key::Next: set_day(held ? add_months(g_day - 7, 1) : g_day + 7); break;
        default: return;
      }
      break;
    case View::Day:
      switch (k) {
        case Key::Back:
          if (!held) g_view = View::Month;
          break;
        case Key::Ok:
          if (g_list_n && !held) g_view = View::Event;
          break;
        case Key::Left:
        case Key::Prev:
          if (held) {
            set_day(g_day - 1);
          } else if (g_list_n) {
            g_sel = (g_sel + g_list_n - 1) % g_list_n;
          }
          break;
        case Key::Right:
        case Key::Next:
          if (held) {
            set_day(g_day + 1);
          } else if (g_list_n) {
            g_sel = (g_sel + 1) % g_list_n;
          }
          break;
        default: return;
      }
      clamp_window();
      break;
    case View::Event:
      if (held) return;
      switch (k) {
        case Key::Back: g_view = View::Day; break;
        case Key::Left:
        case Key::Prev:
          if (g_list_n) g_sel = (g_sel + g_list_n - 1) % g_list_n;
          break;
        case Key::Right:
        case Key::Next:
          if (g_list_n) g_sel = (g_sel + 1) % g_list_n;
          break;
        default: return;
      }
      clamp_window();
      break;
  }
  shell::mark_dirty();
}

// ---- text helpers ----
void civil_local(int64_t utc, timeutil::Civil* c) { *c = timeutil::civil_from_unix(timeutil::local_time(g_tz, utc)); }

void hhmm(const timeutil::Civil& c, char* out, size_t cap) {
  ui::chrome::format_clock(out, cap, c.hour, c.minute, sys::settings::get_bool("clock.24h"));
}

// "MON 7 Sep"
void day_caps(int32_t day, char* out, size_t cap) {
  int y, m, d;
  cs::civil_from_days(day, &y, &m, &d);
  snprintf(out, cap, "%s %d %s", kDayCaps[cs::weekday_of_days(day)], d, kMon3[m - 1]);
}
// "Mon 7 Sep"
void day_mixed(int32_t day, char* out, size_t cap) {
  int y, m, d;
  cs::civil_from_days(day, &y, &m, &d);
  snprintf(out, cap, "%s %d %s", kDay3[cs::weekday_of_days(day)], d, kMon3[m - 1]);
}

// The line under an event's title in the day list: what the event does on `day`.
void time_in_day(const cs::Info& ev, int32_t day, char* out, size_t cap) {
  const int span = ev.day1 - ev.day0 + 1;
  if (ev.all) {
    if (span > 1) snprintf(out, cap, "All day  (day %d of %d)", (int)(day - ev.day0 + 1), span);
    else snprintf(out, cap, "All day");
    return;
  }
  timeutil::Civil a, b;
  civil_local(ev.s, &a);
  civil_local(ev.e, &b);
  char ta[12], tb[12];
  hhmm(a, ta, sizeof ta);
  hhmm(b, tb, sizeof tb);
  if (span == 1) {
    if (ev.e == ev.s) snprintf(out, cap, "%s", ta);
    else snprintf(out, cap, "%s - %s", ta, tb);
  } else if (day == ev.day0) {
    snprintf(out, cap, "from %s  (day 1 of %d)", ta, span);
  } else if (day == ev.day1) {
    snprintf(out, cap, "until %s  (day %d of %d)", tb, span, span);
  } else {
    snprintf(out, cap, "All day  (day %d of %d)", (int)(day - ev.day0 + 1), span);
  }
}

// Full span for the event view: "Mon 7 Sep, 09:00 - 10:00", "Mon 7 Sep - Wed 9 Sep" (all-day), ...
void time_full(const cs::Info& ev, char* out, size_t cap) {
  char da[24], db[24];
  day_mixed(ev.day0, da, sizeof da);
  day_mixed(ev.day1, db, sizeof db);
  if (ev.all) {
    if (ev.day1 > ev.day0) snprintf(out, cap, "%s - %s", da, db);
    else snprintf(out, cap, "%s, all day", da);
    return;
  }
  timeutil::Civil a, b;
  civil_local(ev.s, &a);
  civil_local(ev.e, &b);
  char ta[12], tb[12];
  hhmm(a, ta, sizeof ta);
  hhmm(b, tb, sizeof tb);
  if (ev.e == ev.s) snprintf(out, cap, "%s, %s", da, ta);
  else if (ev.day1 == ev.day0) snprintf(out, cap, "%s, %s - %s", da, ta, tb);
  else snprintf(out, cap, "%s %s - %s %s", da, ta, db, tb);
}

// ---- drawing ----
void dot(gfx::Target& t, int x, int y) {  // an 8 px filled circle
  static const uint8_t inset[DOT] = {2, 1, 0, 0, 0, 0, 1, 2};
  for (int r = 0; r < DOT; r++) t.fill(x + inset[r], y + r, DOT - 2 * inset[r], 1, gfx::Ink::Black);
}

void note_line(ui::chrome::Painter& pt, int y, const char* text) {
  pt.text(L::MARGIN, y, text, Font::Small);
}

void draw_month(ui::chrome::Painter& pt) {
  int y, m, d;
  cs::civil_from_days(g_day, &y, &m, &d);
  char title[32];
  snprintf(title, sizeof title, "%s %d", kMonths[m - 1], y);
  sysui::top_bar(pt, title);

  const ui::chrome::Rect r = ui::chrome::Painter::content_rect(true);
  const int32_t first = cs::days_from_civil(y, m, 1);
  const int dim = cs::days_in_month(y, m);
  const int lead = (cs::weekday_of_days(first) - g_ws + 7) % 7;
  const int rows = (lead + dim + COLS - 1) / COLS;
  const int32_t win = first - lead;  // the day in the grid's first cell
  if (g_counts_first != win) {
    cs::day_counts(win, 42, g_counts);
    g_counts_first = win;
  }

  gfx::Target& tg = pt.target();
  const int top = r.y + GRID_PAD;
  for (int c = 0; c < COLS; c++) {  // weekday header
    const char* nm = kDay3[(g_ws + c) % 7];
    pt.text_centered(GRID_X + c * CELL_W + CELL_W / 2, top + L::center(HEAD_H, pt.line_h(Font::SmallBold)), nm,
                     Font::SmallBold);
  }
  const int gy = top + HEAD_H;
  tg.hline(GRID_X, gy, GRID_W, 1);
  for (int row = 0; row < rows; row++) tg.hline(GRID_X, gy + (row + 1) * CELL_H - 1, GRID_W, 1);
  for (int cell = 0; cell < rows * COLS; cell++) {
    const int dn = cell - lead + 1;
    if (dn < 1 || dn > dim) continue;
    const int cx = GRID_X + (cell % COLS) * CELL_W, cy = gy + (cell / COLS) * CELL_H;
    const int32_t day = first + dn - 1;
    char num[4];
    snprintf(num, sizeof num, "%d", dn);
    const bool today = g_today_valid && day == g_today;
    const int tw = pt.text_width(num, today ? Font::BodyBold : Font::Body);
    const int lh = pt.line_h(Font::Body);
    const int bw = tw + 2 * NUM_PADX, bh = lh + 2 * NUM_PADY;
    const int bx = cx + L::center(CELL_W, bw), by = cy + NUM_TOP;
    if (today) {
      tg.fill(bx, by, bw, bh, gfx::Ink::Black);
      pt.text_centered(cx + CELL_W / 2, by + NUM_PADY, num, Font::BodyBold, gfx::Ink::White);
    } else {
      pt.text_centered(cx + CELL_W / 2, by + NUM_PADY, num, Font::Body);
    }
    const int n = g_counts[cell];
    const int nd = n < DOT_MAX ? n : DOT_MAX;
    if (nd) {
      const int dw = nd * DOT + (nd - 1) * DOT_GAP;
      int dx = cx + L::center(CELL_W, dw);
      for (int i = 0; i < nd; i++, dx += DOT + DOT_GAP) dot(tg, dx, cy + CELL_H - DOT_FROM_BOTTOM);
    }
    if (day == g_day) tg.frame(cx + 1, cy + 1, CELL_W - 2, CELL_H - 3, 3);  // the selected day, boxed
  }

  const int ny = gy + rows * CELL_H + NOTE_GAP;
  if (!hal::fs::mounted()) note_line(pt, ny, "No SD card");
  else if (cs::state() == cs::State::NoFile) note_line(pt, ny, "No calendar yet. Sync it from Harbor.");
  else if (cs::state() == cs::State::Unreadable) note_line(pt, ny, "Calendar file unreadable.");
  else if (cs::truncated()) note_line(pt, ny, "Showing the first 2000 events.");

  char st[32];
  day_caps(g_day, st, sizeof st);
  pt.status_line(st);
  sysui::hint_bar(pt, "home", "open", "prev", "next");
}

void draw_day(ui::chrome::Painter& pt) {
  char t[24], st[40];
  day_mixed(g_day, t, sizeof t);
  sysui::top_bar(pt, t);
  const ui::chrome::Rect r = ui::chrome::Painter::content_rect(true);
  if (!g_list_n) {
    sysui::draw_note(pt, r, "calendar", "No events", "Nothing on this day.");
  } else {
    clamp_window();
    const int rows = rows_per_page();
    for (int i = g_top; i < g_list_n && i < g_top + rows; i++) {
      char title[cs::TITLE_CAP], when[48];
      if (!cs::title(g_list[i], title, sizeof title) || !title[0]) snprintf(title, sizeof title, "(no title)");
      time_in_day(cs::info(g_list[i]), g_day, when, sizeof when);
      sysui::Row row;
      row.icon = "calendar";
      row.label = title;
      row.sub = when;
      row.two_line = true;
      row.selected = i == g_sel;
      row.chevron = false;
      row.rule = true;
      sysui::draw_row(pt, r.y + (i - g_top) * L::ROW2_H, row);
    }
    snprintf(st, sizeof st, "%d of %d", g_sel + 1, g_list_n);
    pt.status_line(st);
  }
  if (!g_list_n) {
    day_caps(g_day, st, sizeof st);
    pt.status_line(st);
  }
  sysui::hint_bar(pt, "month", g_list_n ? "open" : "", "prev", "next");
}

void draw_event(ui::chrome::Painter& pt) {
  sysui::top_bar(pt, "Event");
  const ui::chrome::Rect r = ui::chrome::Painter::content_rect(true);
  cs::Detail dt;
  const int idx = g_sel < g_list_n ? g_list[g_sel] : -1;
  int y = r.y + L::DETAIL_TOP;
  if (idx < 0 || !cs::detail(idx, &dt)) {
    sysui::draw_note(pt, r, "calendar", "Event unavailable", "The calendar file changed. Go back and reopen.");
  } else {
    if (!dt.title[0]) snprintf(dt.title, sizeof dt.title, "(no title)");
    y = sysui::draw_para(pt, L::MARGIN, y, L::CONTENT_W, dt.title, Font::LargeBold) + L::NOTE_HEAD_GAP;
    char when[96];
    time_full(cs::info(idx), when, sizeof when);
    y = sysui::draw_para(pt, L::MARGIN, y, L::CONTENT_W, when, Font::BodyBold) + L::NOTE_LINE_GAP;
    if (dt.loc[0]) {
      sysui::draw_icon_ink(pt.target(), L::MARGIN, y + L::center(pt.line_h(Font::Body), L::ICON_PX), "pin", false);
      y = sysui::draw_para(pt, L::TEXT_X, y, L::SCREEN_W - L::MARGIN - L::TEXT_X, dt.loc, Font::Body) + L::NOTE_LINE_GAP;
    }
    if (dt.desc[0]) {
      pt.target().hline(L::MARGIN, y, L::CONTENT_W, 1);
      y += L::DETAIL_AFTER_RULE;
      sysui::draw_para(pt, L::MARGIN, y, L::CONTENT_W, dt.desc, Font::Body);
    }
  }
  char st[40];
  if (g_list_n > 1) snprintf(st, sizeof st, "%d of %d on this day", g_sel + 1, g_list_n);
  else day_caps(g_day, st, sizeof st);
  pt.status_line(st);  // paints over any overflowing note text, then the hint bar below it
  sysui::hint_bar(pt, "back", "", g_list_n > 1 ? "prev" : "", g_list_n > 1 ? "next" : "");
}

void draw() {
  if (!g_ready) return;
  ui::chrome::Painter pt(hal::display::fb());
  pt.target().clear();
  switch (g_view) {
    case View::Month: draw_month(pt); break;
    case View::Day: draw_day(pt); break;
    case View::Event: draw_event(pt); break;
  }
}

}  // namespace

const ui::Screen calendar_screen = {enter, key, nullptr, draw, leave};

View view() { return g_view; }
int32_t selected_day() { return g_day; }
int day_event_count() { return g_list_n; }
int selected_row() { return g_sel; }
void select_day(int32_t day) { set_day(day); }
void reset() {
  cs::unload();
  g_ready = false;
  g_view = View::Month;
  g_list_n = g_sel = g_top = 0;
  g_counts_first = INT32_MIN;
}

}  // namespace calendar
}  // namespace apps
