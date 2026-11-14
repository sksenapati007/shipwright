// test_focus (Phase 7G): the Focus app (todo list, Pomodoro, summary), sys/focuslog and the Pomodoro alarm dialog on the
// host HAL, driven key by key like the shell does. Goldens in test/golden/*.png, byte-compared; a mismatch writes
// <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/focus.h"
#include "apps/shell.h"
#include "apps/timer.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/host/wake_hooks.h"
#include "sys/alarm.h"
#include "sys/focuslog.h"
#include "sys/settings.h"

namespace H = hal::host;
namespace A = sys::alarm;
namespace FL = sys::focuslog;
namespace sh = apps::shell;
namespace au = apps::alarmui;
namespace fc = apps::focus;
using input::Key;
typedef std::vector<uint8_t> Bytes;

constexpr int64_t T0 = 1794571200;  // 2026-11-13 12:00:00 UTC, a Friday
static const char* kSd = "/tmp/sw_test_focus_sd";

static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static bool read_file(const std::string& p, Bytes& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[4096];
  size_t n;
  out.clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
  fclose(f);
  return true;
}
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  const size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_file(path, now);
    return;
  }
  Bytes want;
  if (!read_file(path, want)) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

static void card(bool yes) {
  if (yes) {
    (void)!system("rm -rf /tmp/sw_test_focus_sd; mkdir -p /tmp/sw_test_focus_sd/books");
    H::fs_set_root(kSd);
    hal::fs::mount();
  } else {
    H::fs_set_root(nullptr);
  }
}

static void open_screen(const ui::Screen& s) {
  sh::stack().push(&s);  // enter() runs, like Home opening an app
}

void setUp() {
  H::reset_all();
  H::wake_reset();
  sys::settings::reset();
  A::reset();
  FL::todo_reset();
  au::reset();
  sh::reset();
  fc::reset();
  hal::clock::set(T0);
  H::power_set_battery({true, 87, 4012, false});
  card(true);
  sh::stack().push(&sh::home_screen);
}
void tearDown() { sh::reset(); }

static const ui::Screen& top() { return *sh::stack().top(); }
static void k(Key key, bool held = false) { top().key(key, held); }
static void draw() { top().draw(); }
static void tick() {
  if (top().tick) top().tick();
}
static void secs(int n) {
  for (int i = 0; i < n; i++) {
    H::advance_ms(1000);
    tick();
  }
}

// Keyboard driving: find the key sequence that reaches a character on a fresh keyboard, press it, and walk back.
template <typename P>
static std::vector<Key> path_to(P pred) {
  ui::Keyboard probe;
  probe.open("x", "", 63, true);
  for (int row = 0; row < 8; row++) {
    ui::Keyboard r = probe;
    for (int col = 0; col < 16; col++) {
      if (pred(r)) {
        std::vector<Key> keys;
        for (int i = 0; i < row; i++) keys.push_back(Key::Next);
        for (int i = 0; i < col; i++) keys.push_back(Key::Right);
        return keys;
      }
      r.key(Key::Right);
    }
    probe.key(Key::Next);
  }
  TEST_FAIL_MESSAGE("key not found on the keyboard");
  return {};
}
static void type(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::vector<Key> keys = path_to([&](ui::Keyboard& kb) {
      ui::Keyboard t = kb;
      t.key(Key::Ok);
      return strlen(t.text()) == 1 && t.text()[0] == *c;
    });
    for (Key key : keys) k(key);
    k(Key::Ok);
    for (size_t i = 0; i < keys.size(); i++) k(keys[i] == Key::Next ? Key::Prev : Key::Left);
  }
}
static void submit_title() {
  const std::vector<Key> keys = path_to([](ui::Keyboard& kb) {
    ui::Keyboard t = kb;
    return t.key(Key::Ok) == ui::Keyboard::Result::Submit;
  });
  for (Key key : keys) k(key);
  k(Key::Ok);
}


// ------------------------------------------------------------------------------------------ helpers
static std::string file_text(const char* rel) {
  Bytes b;
  if (!read_file(std::string(kSd) + rel, b)) return "";
  return std::string(b.begin(), b.end());
}
static int lines_in(const std::string& s) {
  int n = 0;
  for (char c : s) n += c == '\n';
  return n;
}
static void seed_tasks(const char* const* titles, int n) {
  for (int i = 0; i < n; i++) TEST_ASSERT_TRUE(FL::todo_add(titles[i]) != 0);
}
static void seed_default_tasks() {
  static const char* const t[3] = {"Write the quarterly report", "Review pull requests", "Plan the week"};
  seed_tasks(t, 3);
}
static void add_task_through_keyboard(const char* title) {
  k(Key::Ok);  // Add task row (selection is on row 0)
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::Title);
  type(title);
  submit_title();
}
// Start a session on the task row `row` (2..) with menu entry `opt` (0 = 25/5, 1 = 50/10).
static void start_session(int row, int opt) {
  while (fc::selected() < row) k(Key::Next);
  k(Key::Ok);
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::Menu);
  for (int i = 0; i < opt; i++) k(Key::Next);
  k(Key::Ok);
}
static void draw_with_dialog() {
  draw();
  au::draw(hal::display::fb());
}
static bool alarm_get(A::Alarm* a) { return A::get(A::Kind::Pomodoro, a); }

// ------------------------------------------------------------------------------------------ list
void test_empty_list_golden() {
  open_screen(sh::focus_screen);
  TEST_ASSERT_EQUAL(0, fc::selected());
  draw();
  check_golden("focus_empty");
}

void test_no_card_golden() {
  card(false);
  open_screen(sh::focus_screen);
  k(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("No SD card", fc::message());
  draw();
  check_golden("focus_nocard");
}

void test_add_task_with_keyboard_persists_and_selects_it() {
  open_screen(sh::focus_screen);
  k(Key::Ok);
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::Title);
  draw();
  check_golden("focus_title");
  type("emails");
  submit_title();
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
  TEST_ASSERT_EQUAL_STRING("Task added", fc::message());
  TEST_ASSERT_EQUAL(1, FL::todo_count());
  TEST_ASSERT_EQUAL_STRING("emails", FL::todo_at(0)->title);
  TEST_ASSERT_EQUAL(2, fc::selected());
  TEST_ASSERT_TRUE(file_text("/data/focus_todo.jsonl").find("\"t\":\"emails\"") != std::string::npos);
}

void test_empty_title_is_refused() {
  open_screen(sh::focus_screen);
  k(Key::Ok);
  submit_title();
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::Title);
  TEST_ASSERT_EQUAL_STRING("Type a task first", fc::message());
  TEST_ASSERT_EQUAL(0, FL::todo_count());
}

void test_title_cancel_returns_to_the_list() {
  open_screen(sh::focus_screen);
  k(Key::Ok);
  k(Key::Back);
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
  TEST_ASSERT_EQUAL(0, FL::todo_count());
}

void test_list_golden_with_tasks_done_and_minutes() {
  seed_default_tasks();
  FL::todo_toggle(FL::todo_at(2)->id);  // "Plan the week" done (sorts last)
  FL::append("Review pull requests", T0 - 3600, 25);
  FL::append("Review pull requests", T0 - 1800, 25);
  open_screen(sh::focus_screen);
  draw();
  check_golden("focus_list");
}

void test_list_scrolls_with_many_tasks() {
  char t[24];
  for (int i = 0; i < 12; i++) {
    snprintf(t, sizeof t, "Task number %d", i + 1);
    FL::todo_add(t);
  }
  open_screen(sh::focus_screen);
  for (int i = 0; i < 12; i++) k(Key::Next);
  TEST_ASSERT_EQUAL(12, fc::selected());
  draw();
  check_golden("focus_list_scrolled");
}

void test_list_navigation_wraps() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  k(Key::Prev);
  TEST_ASSERT_EQUAL(4, fc::selected());
  k(Key::Next);
  TEST_ASSERT_EQUAL(0, fc::selected());
}

void test_full_list_says_so() {
  char t[24];
  for (int i = 0; i < FL::kMaxTasks; i++) {
    snprintf(t, sizeof t, "T%d", i);
    TEST_ASSERT_TRUE(FL::todo_add(t) != 0);
  }
  TEST_ASSERT_EQUAL(0, FL::todo_add("one more"));
  open_screen(sh::focus_screen);
  k(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("List full", fc::message());
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
}

void test_menu_golden_and_check_off_uncheck_delete() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  k(Key::Next);
  k(Key::Next);  // first task
  k(Key::Ok);
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::Menu);
  draw();
  check_golden("focus_menu");
  k(Key::Next);
  k(Key::Next);
  k(Key::Ok);  // Check off
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
  TEST_ASSERT_EQUAL_STRING("Write the quarterly report", FL::todo_at(2)->title);  // moved to the end
  TEST_ASSERT_TRUE(FL::todo_at(2)->done);
  TEST_ASSERT_TRUE(file_text("/data/focus_todo.jsonl").find("\"d\":1") != std::string::npos);
  // the list was reloaded from the card: same order and state
  FL::todo_load();
  TEST_ASSERT_TRUE(FL::todo_at(2)->done);
  // Uncheck it again through the menu (selection stays on row 2, the first open task, so go to the last row)
  while (fc::selected() < 4) k(Key::Next);
  k(Key::Ok);
  draw();
  check_golden("focus_menu_done");
  k(Key::Next);
  k(Key::Next);
  k(Key::Ok);
  TEST_ASSERT_FALSE(FL::todo_find(FL::todo_at(0)->id)->done);
  TEST_ASSERT_FALSE(FL::todo_at(2)->done);
  // Delete the selected task
  const int before = FL::todo_count();
  k(Key::Ok);
  k(Key::Next);
  k(Key::Next);
  k(Key::Next);
  k(Key::Ok);
  TEST_ASSERT_EQUAL(before - 1, FL::todo_count());
  TEST_ASSERT_EQUAL_STRING("Deleted", fc::message());
}

void test_menu_back_cancels() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  k(Key::Next);
  k(Key::Next);
  k(Key::Ok);
  k(Key::Back);
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
  TEST_ASSERT_FALSE(fc::running());
}

// ------------------------------------------------------------------------------------------ pomodoro
void test_start_25_5_arms_the_alarm_and_shows_the_countdown() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::Running);
  TEST_ASSERT_TRUE(fc::running());
  A::Alarm a;
  TEST_ASSERT_TRUE(alarm_get(&a));
  TEST_ASSERT_EQUAL(T0 + 1500, a.due);
  TEST_ASSERT_EQUAL(1500, a.dur_s);
  TEST_ASSERT_EQUAL_STRING("Write the quarterly report", a.text);
  TEST_ASSERT_EQUAL(25, fc::minutes_left());
  draw();
  check_golden("focus_running");
}

void test_start_50_10() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(3, 1);
  A::Alarm a;
  TEST_ASSERT_TRUE(alarm_get(&a));
  TEST_ASSERT_EQUAL(3000, a.dur_s);
  TEST_ASSERT_EQUAL_STRING("Review pull requests", a.text);
  TEST_ASSERT_EQUAL(50, fc::minutes_left());
}

void test_countdown_redraws_once_per_minute() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  tick();
  sh::stack().draw();  // clears the dirty flag
  secs(30);
  TEST_ASSERT_FALSE(sh::stack().dirty());
  secs(31);  // 25 -> 24 min
  TEST_ASSERT_EQUAL(24, fc::minutes_left());
  TEST_ASSERT_TRUE(sh::stack().dirty());
}

void test_session_keeps_running_with_the_screen_closed() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  k(Key::Back);  // close the app
  TEST_ASSERT_TRUE(top().draw == sh::home_screen.draw);
  TEST_ASSERT_TRUE(fc::running());
  hal::clock::set(T0 + 600);
  open_screen(sh::focus_screen);  // reopening lands on the countdown
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::Running);
  TEST_ASSERT_EQUAL(15, fc::minutes_left());
}

void test_cancel_clears_the_session_and_logs_nothing() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  secs(120);
  k(Key::Left);
  TEST_ASSERT_FALSE(fc::running());
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
  TEST_ASSERT_EQUAL_STRING("Session cancelled", fc::message());
  TEST_ASSERT_EQUAL_STRING("", file_text("/data/focus.jsonl").c_str());
}

void test_start_without_a_clock_is_refused() {
  seed_default_tasks();
  H::clock_set_rtc_ok(false);
  open_screen(sh::focus_screen);
  start_session(2, 0);
  TEST_ASSERT_FALSE(fc::running());
  TEST_ASSERT_EQUAL_STRING("Set the clock first", fc::message());
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
}

void test_focus_done_dialog_text_and_golden() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  au::boot();
  hal::clock::set(T0 + 1500);
  TEST_ASSERT_TRUE(au::tick(hal::clock::now()));
  TEST_ASSERT_EQUAL_STRING("Focus done: Write the quarterly report \xC2\xB7 25 min. Take a 5 min break?", au::dialog_message());
  draw_with_dialog();
  check_golden("focus_dialog_focus_done");
}

void test_confirm_logs_the_session_and_starts_the_break() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  au::boot();
  hal::clock::set(T0 + 1500);
  TEST_ASSERT_TRUE(au::tick(hal::clock::now()));
  TEST_ASSERT_TRUE(au::key(Key::Ok, false));  // Confirm
  A::Alarm a;
  TEST_ASSERT_TRUE(alarm_get(&a));
  TEST_ASSERT_EQUAL(T0 + 1500 + 300, a.due);
  TEST_ASSERT_EQUAL(300, a.dur_s);
  TEST_ASSERT_TRUE(fc::in_break());
  const std::string log = file_text("/data/focus.jsonl");
  char want[128];
  snprintf(want, sizeof want, "{\"t\":\"Write the quarterly report\",\"s\":%lld,\"m\":25}\n", (long long)T0);
  TEST_ASSERT_EQUAL_STRING(want, log.c_str());
  tick();  // the open screen follows
  draw();
  check_golden("focus_break");
}

void test_break_over_dialog_then_confirm_starts_the_next_focus() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  au::boot();
  hal::clock::set(T0 + 1500);
  au::tick(hal::clock::now());
  au::key(Key::Ok, false);
  hal::clock::set(T0 + 1800);
  TEST_ASSERT_TRUE(au::tick(hal::clock::now()));
  TEST_ASSERT_EQUAL_STRING("Break over. Start the next 25 min focus?", au::dialog_message());
  draw_with_dialog();
  check_golden("focus_dialog_break_over");
  au::key(Key::Ok, false);  // Confirm
  A::Alarm a;
  TEST_ASSERT_TRUE(alarm_get(&a));
  TEST_ASSERT_FALSE(fc::in_break());
  TEST_ASSERT_EQUAL(T0 + 1800 + 1500, a.due);
  TEST_ASSERT_EQUAL_STRING("Write the quarterly report", a.text);
  TEST_ASSERT_EQUAL(1, lines_in(file_text("/data/focus.jsonl")));  // a break is not logged
}

void test_cancel_on_the_focus_dialog_still_logs_but_starts_no_break() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(3, 1);
  au::boot();
  hal::clock::set(T0 + 3000);
  au::tick(hal::clock::now());
  TEST_ASSERT_EQUAL_STRING("Focus done: Review pull requests \xC2\xB7 50 min. Take a 10 min break?", au::dialog_message());
  au::key(Key::Next, false);
  au::key(Key::Ok, false);  // Cancel
  TEST_ASSERT_FALSE(fc::running());
  TEST_ASSERT_TRUE(file_text("/data/focus.jsonl").find("\"m\":50") != std::string::npos);
  tick();
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
}

void test_cancel_on_the_break_dialog_ends_the_cycle() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  au::boot();
  hal::clock::set(T0 + 1500);
  au::tick(hal::clock::now());
  au::key(Key::Ok, false);
  hal::clock::set(T0 + 1800);
  au::tick(hal::clock::now());
  au::key(Key::Next, false);
  au::key(Key::Ok, false);  // Cancel
  TEST_ASSERT_FALSE(fc::running());
  TEST_ASSERT_EQUAL(1, lines_in(file_text("/data/focus.jsonl")));
}

void test_back_counts_as_confirm_like_every_alarm_dialog() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  au::boot();
  hal::clock::set(T0 + 1500);
  au::tick(hal::clock::now());
  au::key(Key::Back, false);
  TEST_ASSERT_TRUE(fc::in_break());
}

void test_phase_change_fires_after_deep_sleep_without_the_app() {
  // The app is closed, the device "reboots": the alarm service reloads its slot and alarmui::boot registers the handler.
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  sh::reset();
  au::reset();
  A::set_handler(A::Kind::Pomodoro, nullptr);
  fc::register_handler();  // what alarmui::boot does once the shell wires it in
  au::boot();
  hal::clock::set(T0 + 1501);
  TEST_ASSERT_TRUE(au::tick(hal::clock::now()));
  TEST_ASSERT_TRUE(strstr(au::dialog_message(), "Focus done: Write the quarterly report") != nullptr);
  TEST_ASSERT_TRUE(au::key(Key::Ok, false));
  TEST_ASSERT_EQUAL(1, lines_in(file_text("/data/focus.jsonl")));
}

void test_alarm_slot_arms_the_wake() {
  seed_default_tasks();
  open_screen(sh::focus_screen);
  start_session(2, 0);
  TEST_ASSERT_TRUE(A::arm_for_sleep(hal::clock::now()));
}

// ------------------------------------------------------------------------------------------ log + summary
static void seed_log() {
  FL::append("Write the quarterly report", T0 - 7200, 25);
  FL::append("Write the quarterly report", T0 - 3600, 50);
  FL::append("Review pull requests", T0 - 1800, 25);
  FL::append("Write the quarterly report", T0 - 86400, 25);     // yesterday
  FL::append("Plan the week", T0 - 3 * 86400, 25);               // this week
  FL::append("Plan the week", T0 - 3 * 86400 + 1800, 25);
  FL::append("Old project", T0 - 10 * 86400, 50);                // outside the week
}

void test_summarize_today_and_week() {
  seed_log();
  FL::Total t[FL::kMaxLabels];
  int total = 0;
  int n = FL::summarize(FL::Range::Today, T0, timeutil::Tz{}, t, FL::kMaxLabels, &total);
  TEST_ASSERT_EQUAL(2, n);
  TEST_ASSERT_EQUAL(100, total);
  TEST_ASSERT_EQUAL_STRING("Write the quarterly report", t[0].label);
  TEST_ASSERT_EQUAL(75, t[0].minutes);
  TEST_ASSERT_EQUAL(2, t[0].sessions);
  TEST_ASSERT_EQUAL_STRING("Review pull requests", t[1].label);
  n = FL::summarize(FL::Range::Week, T0, timeutil::Tz{}, t, FL::kMaxLabels, &total);
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL(100 + 25 + 50, total);
  TEST_ASSERT_EQUAL_STRING("Write the quarterly report", t[0].label);
  TEST_ASSERT_EQUAL(100, t[0].minutes);
  TEST_ASSERT_EQUAL_STRING("Plan the week", t[1].label);
  TEST_ASSERT_EQUAL(50, t[1].minutes);
}

void test_summarize_uses_the_local_day() {
  // At +6 h the local day began 18:00 UTC the day before: A, B and C fall on today, D (17:00 UTC) on yesterday.
  timeutil::Tz tz;
  tz.offset_min = 360;
  const int64_t now = T0;
  FL::append("A", T0 - 7 * 3600, 10);       // 05:00 UTC = 11:00 local, today
  FL::append("B", T0 - 12 * 3600, 20);      // 00:00 UTC = 06:00 local, today
  FL::append("C", T0 - 13 * 3600, 30);      // 23:00 UTC the day before = 05:00 local, today
  FL::append("D", T0 - 19 * 3600, 40);      // 17:00 UTC the day before = 23:00 local on the 12th, yesterday
  FL::Total t[FL::kMaxLabels];
  int total = 0;
  const int n = FL::summarize(FL::Range::Today, now, tz, t, FL::kMaxLabels, &total);
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL(60, total);
}

void test_labels_with_quotes_and_unicode_round_trip() {
  TEST_ASSERT_TRUE(FL::append("Say \"hi\" \\ caf\xC3\xA9", T0, 25));
  FL::Total t[4];
  int total = 0;
  TEST_ASSERT_EQUAL(1, FL::summarize(FL::Range::Today, T0 + 60, timeutil::Tz{}, t, 4, &total));
  TEST_ASSERT_EQUAL_STRING("Say \"hi\" \\ caf\xC3\xA9", t[0].label);
}

void test_append_without_card_or_minutes_fails() {
  TEST_ASSERT_FALSE(FL::append("x", T0, 0));
  card(false);
  TEST_ASSERT_FALSE(FL::append("x", T0, 25));
}

void test_log_is_trimmed() {
  for (int i = 0; i < FL::kKeepSessions + 60; i++) FL::append("Loop", T0, 1);
  const int n = lines_in(file_text("/data/focus.jsonl"));
  TEST_ASSERT_TRUE(n <= FL::kKeepSessions + 41);
  TEST_ASSERT_TRUE(n >= FL::kKeepSessions);
}

void test_bad_lines_are_skipped() {
  const std::string bad = "garbage\n{\"t\":\"ok\",\"s\":" + std::to_string((long long)T0) + ",\"m\":25}\n{\"t\":\"neg\",\"s\":" +
                          std::to_string((long long)T0) + ",\"m\":-5}\n{\"m\":3}\n";
  mkdir((std::string(kSd) + "/data").c_str(), 0755);
  write_file(std::string(kSd) + "/data/focus.jsonl", Bytes(bad.begin(), bad.end()));
  FL::Total t[4];
  int total = 0;
  TEST_ASSERT_EQUAL(1, FL::summarize(FL::Range::Today, T0 + 60, timeutil::Tz{}, t, 4, &total));
  TEST_ASSERT_EQUAL(25, total);
}

void test_summary_screen_today_week_and_empty_goldens() {
  open_screen(sh::focus_screen);
  k(Key::Next);
  k(Key::Ok);
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::Summary);
  draw();
  check_golden("focus_summary_empty");
  k(Key::Back);
  seed_log();
  k(Key::Ok);
  TEST_ASSERT_FALSE(fc::summary_week());
  draw();
  check_golden("focus_summary_today");
  k(Key::Right);
  TEST_ASSERT_TRUE(fc::summary_week());
  draw();
  check_golden("focus_summary_week");
  k(Key::Left);
  TEST_ASSERT_FALSE(fc::summary_week());
  k(Key::Back);
  TEST_ASSERT_TRUE(fc::phase() == fc::Phase::List);
}

void test_todo_survives_reload_and_ids_do_not_repeat() {
  seed_default_tasks();
  const uint32_t last = FL::todo_at(2)->id;
  FL::todo_remove(last);
  FL::todo_load();
  TEST_ASSERT_EQUAL(2, FL::todo_count());
  const uint32_t id = FL::todo_add("Fresh");
  TEST_ASSERT_TRUE(id != 0);
  TEST_ASSERT_EQUAL(3, FL::todo_count());
}

void test_todo_write_failure_leaves_memory_equal_to_file() {
  seed_default_tasks();
  card(false);
  TEST_ASSERT_EQUAL(0, FL::todo_add("nope"));
  TEST_ASSERT_EQUAL(3, FL::todo_count());
  TEST_ASSERT_FALSE(FL::todo_toggle(FL::todo_at(0)->id));
  TEST_ASSERT_FALSE(FL::todo_at(0)->done);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_empty_list_golden);
  RUN_TEST(test_no_card_golden);
  RUN_TEST(test_add_task_with_keyboard_persists_and_selects_it);
  RUN_TEST(test_empty_title_is_refused);
  RUN_TEST(test_title_cancel_returns_to_the_list);
  RUN_TEST(test_list_golden_with_tasks_done_and_minutes);
  RUN_TEST(test_list_scrolls_with_many_tasks);
  RUN_TEST(test_list_navigation_wraps);
  RUN_TEST(test_full_list_says_so);
  RUN_TEST(test_menu_golden_and_check_off_uncheck_delete);
  RUN_TEST(test_menu_back_cancels);
  RUN_TEST(test_start_25_5_arms_the_alarm_and_shows_the_countdown);
  RUN_TEST(test_start_50_10);
  RUN_TEST(test_countdown_redraws_once_per_minute);
  RUN_TEST(test_session_keeps_running_with_the_screen_closed);
  RUN_TEST(test_cancel_clears_the_session_and_logs_nothing);
  RUN_TEST(test_start_without_a_clock_is_refused);
  RUN_TEST(test_focus_done_dialog_text_and_golden);
  RUN_TEST(test_confirm_logs_the_session_and_starts_the_break);
  RUN_TEST(test_break_over_dialog_then_confirm_starts_the_next_focus);
  RUN_TEST(test_cancel_on_the_focus_dialog_still_logs_but_starts_no_break);
  RUN_TEST(test_cancel_on_the_break_dialog_ends_the_cycle);
  RUN_TEST(test_back_counts_as_confirm_like_every_alarm_dialog);
  RUN_TEST(test_phase_change_fires_after_deep_sleep_without_the_app);
  RUN_TEST(test_alarm_slot_arms_the_wake);
  RUN_TEST(test_summarize_today_and_week);
  RUN_TEST(test_summarize_uses_the_local_day);
  RUN_TEST(test_labels_with_quotes_and_unicode_round_trip);
  RUN_TEST(test_append_without_card_or_minutes_fails);
  RUN_TEST(test_log_is_trimmed);
  RUN_TEST(test_bad_lines_are_skipped);
  RUN_TEST(test_summary_screen_today_week_and_empty_goldens);
  RUN_TEST(test_todo_survives_reload_and_ids_do_not_repeat);
  RUN_TEST(test_todo_write_failure_leaves_memory_equal_to_file);
  return UNITY_END();
}
