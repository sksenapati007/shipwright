#include "apps/reminders.h"

#include <stdio.h>
#include <string.h>

#include "apps/settings.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "gfx/digits.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "sys/alarm.h"
#include "sys/reminders.h"
#include "sys/settings.h"
#include "ui/widgets.h"

namespace apps {
namespace reminders_app {
namespace {
namespace R = sys::reminders;
using sys::alarm::Alarm;
using sys::alarm::Kind;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

const char* const kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
const char* const kDays[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* const kRepName[3] = {"none", "daily", "weekly"};

Phase g_phase = Phase::List;
int g_sel = 0, g_top = 0;
char g_msg[48] = "";
ui::Keyboard& g_kb_ref() { return ui::shared_keyboard(); }  // shared heap keyboard (8M DRAM move)
char g_title[R::kTitleCap] = "";
Pick g_pick = {2026, 1, 1, 9, 0, 0, 0};
// Menu (Done / Snooze / Delete / Cancel) for the selected reminder
ui::Dialog g_menu;
char g_menu_title[R::kTitleCap] = "";
char g_menu_msg[48] = "";
uint32_t g_menu_id = 0;
const char* g_menu_opts[4] = {};
int g_menu_n = 0;
bool g_menu_done = false;  // the menu is for a finished reminder (Delete / Cancel only)

bool h24() { return sys::settings::get_bool("clock.24h"); }

void fmt_time(char* out, size_t cap, int64_t utc) {
  const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(shell::load_tz(), utc));
  ui::chrome::format_clock(out, cap, c.hour, c.minute, h24());
}

// "Sat 14 Nov 3:00p" (the year is added when it is not the current one)
void fmt_when(char* out, size_t cap, int64_t utc) {
  const int64_t now = hal::clock::now();
  const timeutil::Tz tz = shell::load_tz();
  const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(tz, utc));
  const timeutil::Civil n = timeutil::civil_from_unix(timeutil::local_time(tz, now));
  char tm[12];
  ui::chrome::format_clock(tm, sizeof tm, c.hour, c.minute, h24());
  if (c.year != n.year) snprintf(out, cap, "%s %d %s %d %s", kDays[c.weekday], c.day, kMonths[c.month - 1], c.year, tm);
  else snprintf(out, cap, "%s %d %s %s", kDays[c.weekday], c.day, kMonths[c.month - 1], tm);
}

void row_sub(char* out, size_t cap, const R::Item& it) {
  char when[40];
  const int64_t eff = R::effective_due(it);
  fmt_when(when, sizeof when, it.done ? it.due : eff);
  const char* rep = it.rep == R::Repeat::Daily ? " \xC2\xB7 daily" : it.rep == R::Repeat::Weekly ? " \xC2\xB7 weekly" : "";
  const char* pre = it.done ? "Done \xC2\xB7 " : it.snooze > it.due ? "Snoozed \xC2\xB7 " : eff < hal::clock::now() ? "Overdue \xC2\xB7 " : "";
  snprintf(out, cap, "%s%s%s", pre, when, rep);
}

void say(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m); }

// ---- alarm handler ----
void alarm_message(const Alarm& a, char* out, size_t cap) {
  char tm[12];
  fmt_time(tm, sizeof tm, a.at ? a.at : a.due);
  snprintf(out, cap, "%s \xC2\xB7 %s", a.text, tm);
}
void alarm_answer(const Alarm& a, int choice) {
  const int64_t now = hal::clock::now();
  bool ok = false;
  if (R::ensure_loaded() && R::find(a.arg))
    ok = choice == 1 ? R::snooze(a.arg, now) : R::mark_done(a.arg, now, shell::load_tz());
  if (ok) {
    R::sync_alarm();
    return;
  }
  if (choice == 1) {  // no card (or the reminder is gone): the alarm itself carries the snooze
    Alarm n = a;
    n.due = now + R::kSnoozeMin * 60;
    sys::alarm::set(Kind::Reminder, n);
  } else {
    sys::alarm::clear(Kind::Reminder);
  }
}
const sys::alarm::Handler kHandler = {"Reminder", {"OK", "Snooze 10 min"}, alarm_message, alarm_answer};

// ---- picker ----
void pick_init() {
  const int64_t now = hal::clock::now();
  const int64_t local = timeutil::local_time(shell::load_tz(), now);
  const timeutil::Civil c = timeutil::civil_from_unix((local / 3600 + 1) * 3600);  // the next full hour
  g_pick = {c.year, c.month, c.day, c.hour, c.minute, 0, 3};
}
int wrap(int v, int lo, int hi) {
  const int n = hi - lo + 1;
  return lo + (((v - lo) % n) + n) % n;
}
// A held arrow key adds the big step minus the 1 that its key-down press already added.
void pick_change(int dir, bool held) {
  Pick& p = g_pick;
  // The key-down press may have clamped the day in a short month (Jan 31 -> Feb 28): the hold starts again from the
  // day before that press, so the result is the same as one big step.
  static int s_day_before = 0;
  if (!held) s_day_before = p.day;
  else if (p.field == 1 && s_day_before > 0) p.day = s_day_before;
  switch (p.field) {
    case 0: p.year = wrap(p.year + dir * (held ? 4 : 1), 2000, 2099); break;
    case 1: p.month = wrap(p.month + dir * (held ? 2 : 1), 1, 12); break;
    case 2: p.day = wrap(p.day + dir * (held ? 6 : 1), 1, R::days_in_month(p.year, p.month)); break;
    case 3: p.hour = wrap(p.hour + dir * (held ? 5 : 1), 0, 23); break;
    case 4: p.minute = wrap(p.minute + dir * (held ? 14 : 1), 0, 59); break;
    default:
      if (!held) p.rep = wrap(p.rep + dir, 0, 2);  // the key-down press already moved it
      break;
  }
  const int dim = R::days_in_month(p.year, p.month);
  if (p.day > dim) p.day = dim;
}
int64_t pick_unix() {
  timeutil::Civil c = {};
  c.year = g_pick.year;
  c.month = g_pick.month;
  c.day = g_pick.day;
  c.hour = g_pick.hour;
  c.minute = g_pick.minute;
  return R::unix_from_local(shell::load_tz(), c);
}

// ---- list ----
int n_rows() { return 1 + R::count(); }  // row 0 = "Add reminder"
int row_height(int i) { return i == 0 ? sysui::ROW1_H : sysui::ROW2_H; }

void open_menu(const R::Item& it) {
  g_menu_id = it.id;
  snprintf(g_menu_title, sizeof g_menu_title, "%s", it.title);
  row_sub(g_menu_msg, sizeof g_menu_msg, it);
  g_menu_done = it.done;
  if (it.done) {
    g_menu_opts[0] = "Delete";
    g_menu_opts[1] = "Cancel";
    g_menu_n = 2;
  } else {
    g_menu_opts[0] = "Done";
    g_menu_opts[1] = "Snooze 10 min";
    g_menu_opts[2] = "Delete";
    g_menu_opts[3] = "Cancel";
    g_menu_n = 4;
  }
  g_menu.open(g_menu_title, g_menu_msg, g_menu_opts, g_menu_n, 0);
  g_phase = Phase::Menu;
}

void menu_choose(int idx) {
  const int64_t now = hal::clock::now();
  const char* what = g_menu_opts[idx];
  bool ok = true;
  if (!strcmp(what, "Done")) ok = R::mark_done(g_menu_id, now, shell::load_tz());
  else if (!strcmp(what, "Snooze 10 min")) ok = R::snooze(g_menu_id, now);
  else if (!strcmp(what, "Delete")) ok = R::remove(g_menu_id);
  if (!ok) say("Could not save");
  else if (!strcmp(what, "Done")) say("Marked done");
  else if (!strcmp(what, "Snooze 10 min")) say("Snoozed 10 min");
  else if (!strcmp(what, "Delete")) say("Deleted");
  R::sync_alarm();
  if (g_sel >= n_rows()) g_sel = n_rows() - 1;
  g_phase = Phase::List;
}

void enter() {
  g_phase = Phase::List;
  g_msg[0] = 0;
  R::load();  // the card may have changed (Harbor push, USB drive)
  R::sync_alarm();
  if (g_sel >= n_rows()) g_sel = n_rows() - 1;
  shell::mark_dirty();
}

void key_list(input::Key k, bool held) {
  if (held) return;
  g_msg[0] = 0;
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Prev:
    case input::Key::Left: g_sel = g_sel == 0 ? n_rows() - 1 : g_sel - 1; break;
    case input::Key::Next:
    case input::Key::Right: g_sel = g_sel + 1 >= n_rows() ? 0 : g_sel + 1; break;
    case input::Key::Ok:
      if (!hal::fs::mounted()) {
        say("No SD card");
      } else if (g_sel == 0) {
        if (R::count() >= R::kMax) {
          say("List full");
        } else {
          g_kb_ref().open("Reminder title", "", R::kTitleCap - 1, true);
          g_title[0] = 0;
          g_phase = Phase::Title;
        }
      } else if (const R::Item* it = R::at(g_sel - 1)) {
        open_menu(*it);
      }
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key_title(input::Key k, bool held) {
  const ui::Keyboard::Result r = g_kb_ref().key(k, held);
  if (r == ui::Keyboard::Result::Cancel) {
    g_phase = Phase::List;
  } else if (r == ui::Keyboard::Result::Submit) {
    if (!g_kb_ref().text()[0]) {
      say("Type a title first");
    } else {
      snprintf(g_title, sizeof g_title, "%s", g_kb_ref().text());
      pick_init();
      g_msg[0] = 0;
      g_phase = Phase::Picker;
    }
  } else if (r == ui::Keyboard::Result::Changed) {
    g_msg[0] = 0;
  }
  shell::mark_dirty();
}

void key_picker(input::Key k, bool held) {
  g_msg[0] = 0;
  switch (k) {
    case input::Key::Back:
      if (held) return;
      g_kb_ref().open("Reminder title", g_title, R::kTitleCap - 1, true);
      g_phase = Phase::Title;
      break;
    case input::Key::Prev:
      if (held) return;  // the field already moved on key-down
      g_pick.field = g_pick.field == 0 ? 5 : g_pick.field - 1;
      break;
    case input::Key::Next:
      if (held) return;
      g_pick.field = g_pick.field == 5 ? 0 : g_pick.field + 1;
      break;
    case input::Key::Left: pick_change(-1, held); break;
    case input::Key::Right: pick_change(+1, held); break;
    case input::Key::Ok: {
      if (held) return;
      const int64_t due = pick_unix();
      if (due <= hal::clock::now()) {
        say("Pick a future time");
        break;
      }
      const uint32_t id = R::add(g_title, due, (R::Repeat)g_pick.rep);
      if (!id) {
        say(R::count() >= R::kMax ? "List full" : "Could not save");
        break;
      }
      R::sync_alarm();
      for (int i = 0; i < R::count(); i++)
        if (R::at(i)->id == id) g_sel = i + 1;
      say("Reminder added");
      g_phase = Phase::List;
      break;
    }
    default: return;
  }
  shell::mark_dirty();
}

void key(input::Key k, bool held) {
  switch (g_phase) {
    case Phase::List: key_list(k, held); return;
    case Phase::Title: key_title(k, held); return;
    case Phase::Picker: key_picker(k, held); return;
    case Phase::Menu: {
      if (held) return;
      const ui::Dialog::Result r = g_menu.key(k);
      if (r.kind == ui::Dialog::Kind::Cancel) g_phase = Phase::List;
      else if (r.kind == ui::Dialog::Kind::Chosen) {
        if (!strcmp(g_menu_opts[r.index], "Cancel")) g_phase = Phase::List;
        else menu_choose(r.index);
      }
      shell::mark_dirty();
      return;
    }
  }
}

// ---- drawing ----
void draw_list(Painter& p) {
  sysui::top_bar(p, "Reminders");
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int n = n_rows();
  if (g_sel < g_top) g_top = g_sel;
  // scroll the minimum that keeps the selection fully visible (rows have two heights)
  for (;;) {
    int y = 0, i = g_top;
    for (; i <= g_sel; i++) y += row_height(i);
    if (y <= r.h || g_top >= g_sel) break;
    g_top++;
  }
  int y = r.y;
  int i = g_top;
  for (; i < n && y + row_height(i) <= r.y + r.h; i++) {
    sysui::Row row;
    char sub[64];
    row.selected = i == g_sel;
    row.rule = true;
    row.chevron = i == 0;
    if (i == 0) {
      row.icon = "bell";
      row.label = "Add reminder";
    } else {
      const R::Item* it = R::at(i - 1);
      row_sub(sub, sizeof sub, *it);
      row.icon = it->done ? "flag" : "bell";
      row.label = it->title;
      row.sub = sub;
      row.two_line = true;
    }
    y += sysui::draw_row(p, y, row);
  }
  if (R::count() == 0)
    sysui::draw_para(p, L::MARGIN, y + 20, L::CONTENT_W,
                     hal::fs::mounted() ? "No reminders yet. Choose Add reminder to make one."
                                        : "Reminders are stored on the SD card. Insert one first.");
  char hint[64];
  if (g_msg[0]) snprintf(hint, sizeof hint, "%s", g_msg);
  else snprintf(hint, sizeof hint, "%d reminder%s", R::count(), R::count() == 1 ? "" : "s");
  p.status_line(hint);
  sysui::hint_bar(p, "back", g_sel == 0 ? "add" : "actions", "up", "down");
}

void draw_title() {
  ui::Canvas c(hal::display::fb());
  g_kb_ref().draw(c, ui::chrome::TOP_H, false);
  Painter p(hal::display::fb());
  sysui::top_bar(p, "New reminder");
  sysui::hint_bar(p, "cancel", "type", "", "");
  // the keyboard draws its own prompt ("Reminder title") and the input box; a refusal goes under the box
  if (g_msg[0]) p.text(L::MARGIN, L::TOP_H + L::PROMPT_MSG_TOP + 64, g_msg, Font::SmallBold);
}

void draw_picker(Painter& p) {
  sysui::top_bar(p, "New reminder");
  char t[R::kTitleCap + 4];
  p.fit(g_title, Font::SmallBold, L::CONTENT_W - L::ICON_X, t, sizeof t);
  int y = L::TOP_H + sysui::draw_section(p, L::TOP_H, t);
  const Pick& k = g_pick;
  // weekday of the picked date: a zero-offset conversion gives the civil fields of the wall clock
  timeutil::Civil c = {};
  c.year = k.year;
  c.month = k.month;
  c.day = k.day;
  const timeutil::Civil w = timeutil::civil_from_unix(R::unix_from_local(timeutil::Tz{}, c));
  char v[6][24];
  snprintf(v[0], sizeof v[0], "%d", k.year);
  snprintf(v[1], sizeof v[1], "%s", kMonths[k.month - 1]);
  snprintf(v[2], sizeof v[2], "%d (%s)", k.day, kDays[w.weekday]);
  if (h24()) snprintf(v[3], sizeof v[3], "%02d", k.hour);
  else snprintf(v[3], sizeof v[3], "%d %s", k.hour % 12 == 0 ? 12 : k.hour % 12, k.hour < 12 ? "am" : "pm");
  snprintf(v[4], sizeof v[4], "%02d", k.minute);
  snprintf(v[5], sizeof v[5], "%s", kRepName[k.rep]);
  static const char* const kLabels[6] = {"Year", "Month", "Day", "Hour", "Minute", "Repeat"};
  for (int i = 0; i < 6; i++) {
    sysui::Row row;
    row.label = kLabels[i];
    row.trail = v[i];
    row.chevron = false;
    row.rule = true;
    row.selected = k.field == i;
    y += sysui::draw_row(p, y, row);
  }
  char big[12];
  ui::chrome::format_clock(big, sizeof big, k.hour, k.minute, h24());
  int sc = 14;
  while (sc > 1 && gfx::digits::width(big, sc) > L::CONTENT_W) sc--;
  gfx::digits::draw(p.target(), L::center_x(gfx::digits::width(big, sc)), y + 36, sc, big);
  p.status_line(g_msg[0] ? g_msg : "Up / Down: field   Left / Right: value");
  sysui::hint_bar(p, "back", "save", "less", "more");
}

void draw() {
  if (g_phase == Phase::Title) {
    draw_title();
    return;
  }
  Painter p(hal::display::fb());
  p.target().clear();
  if (g_phase == Phase::Picker) {
    draw_picker(p);
    return;
  }
  draw_list(p);
  if (g_phase == Phase::Menu) {
    ui::Canvas c(hal::display::fb());
    g_menu.draw(c);
  }
}

}  // namespace

Phase phase() { return g_phase; }
int selected() { return g_sel; }
const char* message() { return g_msg; }
Pick pick() { return g_pick; }
void register_handler() { sys::alarm::set_handler(Kind::Reminder, &kHandler); }
void reset() {
  g_phase = Phase::List;
  g_sel = g_top = 0;
  g_msg[0] = 0;
  g_title[0] = 0;
  g_menu = ui::Dialog();
  g_menu_id = 0;
  g_kb_ref() = ui::Keyboard();
}

}  // namespace reminders_app

namespace shell {
const ui::Screen reminders_screen = {reminders_app::enter, reminders_app::key, nullptr, reminders_app::draw, nullptr};
}  // namespace shell
}  // namespace apps
