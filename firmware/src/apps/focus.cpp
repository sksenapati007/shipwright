#include "apps/focus.h"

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
#include "sys/focuslog.h"
#include "ui/widgets.h"

namespace apps {
namespace focus {
namespace {
namespace F = sys::focuslog;
using sys::alarm::Alarm;
using sys::alarm::Kind;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

constexpr uint32_t kFocus = 0, kBreak = 1;

Phase g_phase = Phase::List;
int g_sel = 0, g_top = 0;
char g_msg[48] = "";
ui::Keyboard& g_kb_ref() { return ui::shared_keyboard(); }  // shared heap keyboard (8M DRAM move)
ui::Dialog g_menu;
char g_menu_title[F::kLabelCap] = "";
char g_menu_msg[48] = "";
uint32_t g_menu_id = 0;
const char* g_menu_opts[4] = {"Start 25 / 5", "Start 50 / 10", "Check off", "Delete"};
bool g_week = false;
int g_sum_n = 0, g_sum_total = 0;
F::Total g_sum[F::kMaxLabels];
int g_today_n = 0, g_today_total = 0;
F::Total g_today[F::kMaxLabels];
int64_t g_shown = -1;

uint32_t pack(uint32_t phase, int fmin, int bmin) { return phase | ((uint32_t)fmin << 8) | ((uint32_t)bmin << 16); }
uint32_t arg_phase(const Alarm& a) { return a.arg & 0xFF; }
int arg_focus(const Alarm& a) { return (int)((a.arg >> 8) & 0xFF); }
int arg_break(const Alarm& a) { return (int)((a.arg >> 16) & 0xFF); }

void say(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m); }

void arm(const char* label, uint32_t phase, int fmin, int bmin) {
  const int len = phase == kFocus ? fmin : bmin;
  Alarm a;
  a.due = hal::clock::now() + (int64_t)len * 60;
  a.dur_s = (uint32_t)len * 60;
  a.arg = pack(phase, fmin, bmin);
  snprintf(a.text, sizeof a.text, "%s", label);
  sys::alarm::set(Kind::Pomodoro, a);
}

// ---- alarm handler ----
void alarm_message(const Alarm& a, char* out, size_t cap) {
  if (arg_phase(a) == kFocus)
    snprintf(out, cap, "Focus done: %s \xC2\xB7 %d min. Take a %d min break?", a.text, arg_focus(a), arg_break(a));
  else snprintf(out, cap, "Break over. Start the next %d min focus?", arg_focus(a));
}
void alarm_answer(const Alarm& a, int choice) {
  const bool was_focus = arg_phase(a) == kFocus;
  if (was_focus) F::append(a.text, a.due - (int64_t)a.dur_s, (int)(a.dur_s / 60));  // logged on either answer
  if (choice == 0) arm(a.text, was_focus ? kBreak : kFocus, arg_focus(a), arg_break(a));
  else sys::alarm::clear(Kind::Pomodoro);
}
const sys::alarm::Handler kHandler = {"Pomodoro", {"Confirm", "Cancel"}, alarm_message, alarm_answer};

// ---- state helpers ----
bool armed(Alarm* a = nullptr) { return sys::alarm::get(Kind::Pomodoro, a); }

int left_minutes() {
  Alarm a;
  if (!armed(&a)) return 0;
  const int64_t left = a.due - hal::clock::now();
  return left <= 0 ? 0 : (int)((left + 59) / 60);
}

void refresh_cache() {
  g_today_n = F::summarize(F::Range::Today, hal::clock::now(), shell::load_tz(), g_today, F::kMaxLabels, &g_today_total);
}
void refresh_summary() {
  g_sum_n = F::summarize(g_week ? F::Range::Week : F::Range::Today, hal::clock::now(), shell::load_tz(), g_sum,
                         F::kMaxLabels, &g_sum_total);
}

int today_minutes(const char* label) {
  for (int i = 0; i < g_today_n; i++)
    if (!strcmp(g_today[i].label, label)) return g_today[i].minutes;
  return 0;
}

int n_rows() { return 2 + F::todo_count(); }
int row_height(int i) { return i < 2 ? sysui::ROW1_H : sysui::ROW2_H; }

void fmt_min(char* out, size_t cap, int m) {
  if (m >= 60) snprintf(out, cap, "%dh %02dm", m / 60, m % 60);
  else snprintf(out, cap, "%d min", m);
}

void enter() {
  register_handler();
  F::todo_load();
  refresh_cache();
  g_menu_id = 0;
  g_msg[0] = 0;
  g_shown = -1;
  g_phase = armed() ? Phase::Running : Phase::List;
  if (g_sel >= n_rows()) g_sel = n_rows() - 1;
  shell::mark_dirty();
}

void start(const F::Task& t, int fmin, int bmin) {
  if (!hal::clock::rtc_ok()) {
    say("Set the clock first");
    g_phase = Phase::List;
    return;
  }
  arm(t.title, kFocus, fmin, bmin);
  g_shown = -1;
  g_phase = Phase::Running;
}

void open_menu(const F::Task& t) {
  g_menu_id = t.id;
  snprintf(g_menu_title, sizeof g_menu_title, "%s", t.title);
  const int m = today_minutes(t.title);
  if (m) snprintf(g_menu_msg, sizeof g_menu_msg, "%d min focused today", m);
  else snprintf(g_menu_msg, sizeof g_menu_msg, "%s", t.done ? "Done" : "Not started today");
  g_menu_opts[2] = t.done ? "Uncheck" : "Check off";
  g_menu.open(g_menu_title, g_menu_msg, g_menu_opts, 4, 0);
  g_phase = Phase::Menu;
}

void menu_choose(int idx) {
  const F::Task* t = F::todo_find(g_menu_id);
  g_phase = Phase::List;
  if (!t) return;
  switch (idx) {
    case 0: start(*t, 25, 5); break;
    case 1: start(*t, 50, 10); break;
    case 2:
      say(F::todo_toggle(g_menu_id) ? "Updated" : "Could not save");
      break;
    default: say(F::todo_remove(g_menu_id) ? "Deleted" : "Could not save"); break;
  }
  if (g_sel >= n_rows()) g_sel = n_rows() - 1;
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
      if (g_sel == 1) {
        refresh_summary();
        g_phase = Phase::Summary;
      } else if (!hal::fs::mounted()) {
        say("No SD card");
      } else if (g_sel == 0) {
        if (F::todo_count() >= F::kMaxTasks) {
          say("List full");
        } else {
          g_kb_ref().open("New task", "", F::kLabelCap - 1, true);
          g_phase = Phase::Title;
        }
      } else if (const F::Task* t = F::todo_at(g_sel - 2)) {
        open_menu(*t);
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
      say("Type a task first");
    } else {
      const uint32_t id = F::todo_add(g_kb_ref().text());
      if (id) {
        for (int i = 0; i < F::todo_count(); i++)
          if (F::todo_at(i)->id == id) g_sel = i + 2;
        say("Task added");
      } else {
        say("Could not save");
      }
      g_phase = Phase::List;
    }
  } else if (r == ui::Keyboard::Result::Changed) {
    g_msg[0] = 0;
  }
  shell::mark_dirty();
}

void key_running(input::Key k, bool held) {
  if (held) return;
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Left:  // cancel the session: nothing is logged
      sys::alarm::clear(Kind::Pomodoro);
      g_phase = Phase::List;
      refresh_cache();
      say("Session cancelled");
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key_summary(input::Key k, bool held) {
  if (held) return;
  switch (k) {
    case input::Key::Back: g_phase = Phase::List; break;
    case input::Key::Left:
    case input::Key::Right:
    case input::Key::Prev:
    case input::Key::Next:
      g_week = !g_week;
      refresh_summary();
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key(input::Key k, bool held) {
  switch (g_phase) {
    case Phase::List: key_list(k, held); return;
    case Phase::Title: key_title(k, held); return;
    case Phase::Running: key_running(k, held); return;
    case Phase::Summary: key_summary(k, held); return;
    case Phase::Menu: {
      if (held) return;
      const ui::Dialog::Result r = g_menu.key(k);
      if (r.kind == ui::Dialog::Kind::Cancel) g_phase = Phase::List;
      else if (r.kind == ui::Dialog::Kind::Chosen) menu_choose(r.index);
      shell::mark_dirty();
      return;
    }
  }
}

void tick() {
  const bool on = armed();
  if (on && (g_phase == Phase::List || g_phase == Phase::Menu)) {  // a Confirm started the next phase
    g_phase = Phase::Running;
    shell::mark_dirty();
  } else if (!on && g_phase == Phase::Running) {  // Cancel on the dialog ended the cycle
    g_phase = Phase::List;
    refresh_cache();
    shell::mark_dirty();
  }
  if (g_phase != Phase::Running) return;
  Alarm a;
  armed(&a);
  const int64_t v = (int64_t)left_minutes() * 2 + (arg_phase(a) == kBreak ? 1 : 0);
  if (v != g_shown) {
    g_shown = v;
    shell::mark_dirty();
  }
}

// ---- drawing ----
void draw_list(Painter& p) {
  sysui::top_bar(p, "Focus");
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int n = n_rows();
  if (g_sel < g_top) g_top = g_sel;
  for (;;) {  // scroll the minimum that keeps the selection fully visible (rows have two heights)
    int y = 0;
    for (int i = g_top; i <= g_sel; i++) y += row_height(i);
    if (y <= r.h || g_top >= g_sel) break;
    g_top++;
  }
  int y = r.y;
  for (int i = g_top; i < n && y + row_height(i) <= r.y + r.h; i++) {
    sysui::Row row;
    char sub[48];
    row.selected = i == g_sel;
    row.rule = true;
    if (i == 0) {
      row.icon = "add";
      row.label = "Add task";
    } else if (i == 1) {
      row.icon = "chart";
      row.label = "Today / This week";
    } else {
      const F::Task* t = F::todo_at(i - 2);
      const int m = today_minutes(t->title);
      if (t->done) snprintf(sub, sizeof sub, "Done");
      else if (m) snprintf(sub, sizeof sub, "To do \xC2\xB7 %d min today", m);
      else snprintf(sub, sizeof sub, "To do");
      row.icon = t->done ? "flag" : "clock";
      row.label = t->title;
      row.sub = sub;
      row.two_line = true;
      row.chevron = false;
    }
    y += sysui::draw_row(p, y, row);
  }
  if (F::todo_count() == 0)
    sysui::draw_para(p, L::MARGIN, y + 20, L::CONTENT_W,
                     hal::fs::mounted() ? "No tasks yet. Choose Add task, then pick one to start a focus session."
                                        : "Tasks are stored on the SD card. Insert one first.");
  char hint[48];
  if (g_msg[0]) snprintf(hint, sizeof hint, "%s", g_msg);
  else {
    char m[16];
    fmt_min(m, sizeof m, g_today_total);
    snprintf(hint, sizeof hint, "%s focused today", m);
  }
  p.status_line(hint);
  sysui::hint_bar(p, "back", g_sel == 0 ? "add" : g_sel == 1 ? "open" : "actions", "up", "down");
}

void draw_title() {
  ui::Canvas c(hal::display::fb());
  g_kb_ref().draw(c, ui::chrome::TOP_H, false);
  Painter p(hal::display::fb());
  sysui::top_bar(p, "New task");
  sysui::hint_bar(p, "cancel", "type", "", "");
  if (g_msg[0]) p.text(L::MARGIN, L::TOP_H + L::PROMPT_MSG_TOP + 64, g_msg, Font::SmallBold);
}

void draw_running(Painter& p) {
  Alarm a;
  armed(&a);
  const bool brk = arg_phase(a) == kBreak;
  sysui::top_bar(p, brk ? "Break" : "Focus");
  gfx::Target& t = p.target();
  char lab[F::kLabelCap + 4];
  p.fit(a.text, Font::BodyBold, L::CONTENT_W, lab, sizeof lab);
  p.text_centered(L::SCREEN_W / 2, 110, brk ? "Break" : lab, Font::BodyBold);
  char s[8];
  snprintf(s, sizeof s, "%d", left_minutes());
  int sc = 17;
  while (sc > 1 && gfx::digits::width(s, sc) > L::CONTENT_W) sc--;
  gfx::digits::draw(t, L::center_x(gfx::digits::width(s, sc)), 170, sc, s);
  p.text_centered(L::SCREEN_W / 2, 170 + gfx::digits::height(sc) + 16, left_minutes() == 1 ? "minute left" : "minutes left",
                  Font::Body);
  const int bx = L::MARGIN, bw = L::CONTENT_W, by = 440, bh = 16;
  t.frame(bx, by, bw, bh, 2);
  const int64_t left = a.due - hal::clock::now();
  const int64_t total = a.dur_s ? a.dur_s : 1;
  const int64_t el = left < 0 ? total : total - left;
  const int done = (int)(el * (bw - 4) / total);
  if (done > 0) t.fill(bx + 2, by + 2, done > bw - 4 ? bw - 4 : done, bh - 4, gfx::Ink::Black);
  char of[48];
  if (brk) snprintf(of, sizeof of, "%d min break", arg_break(a));
  else snprintf(of, sizeof of, "%d min focus \xC2\xB7 %d min break", arg_focus(a), arg_break(a));
  p.text_centered(L::SCREEN_W / 2, by + bh + 16, of, Font::Body);
  p.status_line("Back keeps it running");
  sysui::hint_bar(p, "close", "", "cancel", "");
}

void draw_summary(Painter& p) {
  sysui::top_bar(p, "Focus summary");
  int y = L::TOP_H;
  char head[40], tot[16];
  fmt_min(tot, sizeof tot, g_sum_total);
  snprintf(head, sizeof head, "%s \xC2\xB7 %s", g_week ? "This week" : "Today", tot);
  y += sysui::draw_section(p, y, head);
  for (int i = 0; i < g_sum_n; i++) {
    sysui::Row row;
    char m[16];
    fmt_min(m, sizeof m, g_sum[i].minutes);
    row.label = g_sum[i].label;
    row.trail = m;
    row.chevron = false;
    row.rule = true;
    y += sysui::draw_row(p, y, row);
    if (y + sysui::ROW1_H > Painter::content_rect(true).y + Painter::content_rect(true).h) break;
  }
  if (g_sum_n == 0)
    sysui::draw_para(p, L::MARGIN, y + 20, L::CONTENT_W, "No focus sessions yet. A finished session shows up here.");
  p.status_line(g_week ? "Last 7 days \xC2\xB7 Left / Right: today" : "Left / Right: this week");
  sysui::hint_bar(p, "back", "", "", "");
}

void draw() {
  if (g_phase == Phase::Title) {
    draw_title();
    return;
  }
  Painter p(hal::display::fb());
  p.target().clear();
  if (g_phase == Phase::Running) {
    if (armed()) draw_running(p);
    else draw_list(p);
    return;
  }
  if (g_phase == Phase::Summary) {
    draw_summary(p);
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
bool running() { return armed(); }
bool in_break() {
  Alarm a;
  return armed(&a) && arg_phase(a) == kBreak;
}
int minutes_left() { return left_minutes(); }
bool summary_week() { return g_week; }
void register_handler() { sys::alarm::set_handler(Kind::Pomodoro, &kHandler); }
void reset() {
  g_phase = Phase::List;
  g_sel = g_top = 0;
  g_msg[0] = 0;
  g_week = false;
  g_sum_n = g_sum_total = g_today_n = g_today_total = 0;
  g_shown = -1;
  g_menu = ui::Dialog();
  g_menu_id = 0;
  g_kb_ref() = ui::Keyboard();
}

}  // namespace focus

namespace shell {
const ui::Screen focus_screen = {focus::enter, focus::key, focus::tick, focus::draw, nullptr};
}  // namespace shell
}  // namespace apps
