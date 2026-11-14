// test_timer_reminders (Phase 7F): the Timer / stopwatch screen and the Reminders screen on the host HAL, driven key by
// key like the shell does. Goldens for every screen; behaviour for the countdown (keeps running with the screen closed),
// pause / resume / cancel, presets, the stopwatch, and the reminders list / add / done / snooze / delete flows.
// Goldens in test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "input/keys.h"
#include "apps/reminders.h"
#include "apps/shell.h"
#include "apps/timer.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/host/wake_hooks.h"
#include "sys/alarm.h"
#include "sys/reminders.h"
#include "sys/settings.h"

namespace H = hal::host;
namespace A = sys::alarm;
namespace R = sys::reminders;
namespace sh = apps::shell;
namespace au = apps::alarmui;
namespace tmr = apps::timer;
namespace ra = apps::reminders_app;
using input::Key;
typedef std::vector<uint8_t> Bytes;

constexpr int64_t T0 = 1794571200;  // 2026-11-13 12:00:00 UTC, a Friday
static const char* kSd = "/tmp/sw_test_timer_sd";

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
    (void)!system("rm -rf /tmp/sw_test_timer_sd; mkdir -p /tmp/sw_test_timer_sd/books");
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
  R::reset();
  au::reset();
  sh::reset();
  tmr::reset();
  ra::reset();
  hal::clock::set(T0);
  H::power_set_battery({true, 87, 4012, false});
  card(true);
  sh::stack().push(&sh::home_screen);
}
void tearDown() { sh::reset(); }

static const ui::Screen& top() { return *sh::stack().top(); }
// A held arrow key arrives as the device sends it: the key-down short press, then the hold (input::Keys).
static void k(Key key, bool held = false) {
  if (held && input::press_on_down(key)) top().key(key, false);
  top().key(key, held);
}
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

// ------------------------------------------------------------------------------------------ timer
void test_timer_set_screen_golden_and_default() {
  open_screen(sh::timer_screen);
  TEST_ASSERT_EQUAL(600, tmr::set_seconds());
  TEST_ASSERT_FALSE(tmr::running());
  draw();
  check_golden("timer_set");
}

void test_timer_adjust_minutes_and_seconds() {
  open_screen(sh::timer_screen);
  k(Key::Prev);  // minutes +1
  TEST_ASSERT_EQUAL(11 * 60, tmr::set_seconds());
  k(Key::Next, true);  // held: -10
  TEST_ASSERT_EQUAL(1 * 60, tmr::set_seconds());
  k(Key::Next);
  k(Key::Next);  // 0 then wraps to 99
  TEST_ASSERT_EQUAL(99 * 60, tmr::set_seconds());
  k(Key::Right);  // seconds field
  TEST_ASSERT_EQUAL(1, tmr::focus());
  k(Key::Next);  // 0 wraps to 59
  TEST_ASSERT_EQUAL(99 * 60 + 59, tmr::set_seconds());
  k(Key::Prev);  // 59 wraps to 0, minutes untouched
  TEST_ASSERT_EQUAL(99 * 60, tmr::set_seconds());
  draw();
  check_golden("timer_set_seconds");
}

void test_timer_start_counts_down_and_keeps_running_when_closed() {
  open_screen(sh::timer_screen);
  k(Key::Ok);
  TEST_ASSERT_TRUE(tmr::running());
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Timer, &a));
  TEST_ASSERT_EQUAL_INT64(T0 + 600, a.due);
  TEST_ASSERT_EQUAL_UINT32(600, a.dur_s);
  secs(150);
  draw();
  check_golden("timer_running");
  k(Key::Back);  // close: the countdown lives in the alarm service
  TEST_ASSERT_TRUE(top().enter == sh::home_screen.enter);
  TEST_ASSERT_TRUE(tmr::running());
  secs(10);
  open_screen(sh::timer_screen);
  TEST_ASSERT_TRUE(tmr::running());
  A::get(A::Kind::Timer, &a);
  TEST_ASSERT_EQUAL_INT64(T0 + 600, a.due);  // not restarted by reopening
}

void test_timer_pause_resume_cancel() {
  open_screen(sh::timer_screen);
  k(Key::Ok);
  secs(200);
  k(Key::Ok);  // pause: 400 s left
  TEST_ASSERT_TRUE(tmr::paused());
  TEST_ASSERT_FALSE(tmr::running());
  TEST_ASSERT_FALSE_MESSAGE(A::get(A::Kind::Timer, nullptr), "a paused timer must not wake the device");
  draw();
  check_golden("timer_paused");
  secs(1000);  // time passes while paused
  k(Key::Ok);  // resume
  TEST_ASSERT_FALSE(tmr::paused());
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Timer, &a));
  TEST_ASSERT_EQUAL_INT64(hal::clock::now() + 400, a.due);
  TEST_ASSERT_EQUAL_UINT32(600, a.dur_s);  // original length kept for Restart and the progress bar
  k(Key::Left);  // cancel
  TEST_ASSERT_FALSE(tmr::running());
  TEST_ASSERT_FALSE(A::get(A::Kind::Timer, nullptr));
}

void test_timer_presets_start_at_once() {
  open_screen(sh::timer_screen);
  k(Key::Right);
  k(Key::Right);  // preset 1 min
  TEST_ASSERT_EQUAL(2, tmr::focus());
  draw();
  check_golden("timer_set_preset");
  k(Key::Right);  // 5
  k(Key::Right);  // 10
  k(Key::Right);  // 25
  k(Key::Ok);
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Timer, &a));
  TEST_ASSERT_EQUAL_UINT32(25 * 60, a.dur_s);
  TEST_ASSERT_EQUAL(25 * 60, tmr::set_seconds());
}

void test_timer_held_arrow_moves_focus_once() {
  open_screen(sh::timer_screen);
  const int f0 = tmr::focus();
  k(Key::Right, true);  // key-down press, then the hold: one step only
  TEST_ASSERT_EQUAL(f0 + 1, tmr::focus());
}

void test_timer_zero_does_not_start() {
  open_screen(sh::timer_screen);
  k(Key::Next, true);  // -10 min: 0:00
  TEST_ASSERT_EQUAL(0, tmr::set_seconds());
  k(Key::Ok);
  TEST_ASSERT_FALSE(tmr::running());
}

void test_timer_finish_shows_dialog_while_the_screen_is_open() {
  open_screen(sh::timer_screen);
  k(Key::Next, true);
  k(Key::Right);
  k(Key::Prev);  // 0:01
  au::boot();
  k(Key::Ok);
  TEST_ASSERT_TRUE(tmr::running());
  secs(1);
  TEST_ASSERT_TRUE(au::tick(hal::clock::now()));
  TEST_ASSERT_TRUE(au::key(Key::Ok, false));
  TEST_ASSERT_FALSE(tmr::running());  // back on the setting page
}

void test_stopwatch_start_stop_reset_and_tabs() {
  open_screen(sh::timer_screen);
  for (int i = 0; i < 6; i++) k(Key::Right);  // stopwatch tab
  TEST_ASSERT_EQUAL(6, tmr::focus());
  draw();
  check_golden("timer_set_stopwatch_tab");
  k(Key::Ok);
  TEST_ASSERT_TRUE(tmr::mode() == tmr::Mode::Stopwatch);
  draw();
  check_golden("stopwatch_ready");
  k(Key::Ok);  // start
  TEST_ASSERT_TRUE(tmr::stopwatch_running());
  secs(83);
  draw();
  check_golden("stopwatch_running");
  k(Key::Ok);  // stop
  TEST_ASSERT_FALSE(tmr::stopwatch_running());
  TEST_ASSERT_EQUAL_UINT32(83000, tmr::stopwatch_ms());
  secs(30);
  TEST_ASSERT_EQUAL_UINT32(83000, tmr::stopwatch_ms());  // stopped means stopped
  k(Key::Ok);  // continue
  secs(7);
  TEST_ASSERT_EQUAL_UINT32(90000, tmr::stopwatch_ms());
  k(Key::Ok, true);  // hold: reset
  TEST_ASSERT_FALSE(tmr::stopwatch_running());
  TEST_ASSERT_EQUAL_UINT32(0, tmr::stopwatch_ms());
  k(Key::Left);
  TEST_ASSERT_TRUE(tmr::mode() == tmr::Mode::Timer);
}

void test_stopwatch_over_an_hour_still_fits() {
  open_screen(sh::timer_screen);
  for (int i = 0; i < 6; i++) k(Key::Right);
  k(Key::Ok);
  k(Key::Ok);
  secs(3600 + 23 * 60 + 45);
  draw();
  check_golden("stopwatch_hours");
}

void test_timer_screen_redraws_once_per_second() {
  open_screen(sh::timer_screen);
  k(Key::Ok);
  tick();
  sh::stack().draw();  // clears dirty
  tick();
  TEST_ASSERT_FALSE(sh::stack().dirty());
  secs(1);
  TEST_ASSERT_TRUE(sh::stack().dirty());
}

void test_timer_without_rtc_warns() {
  H::clock_set_rtc_ok(false);
  open_screen(sh::timer_screen);
  draw();
  check_golden("timer_set_no_clock");
}

// ------------------------------------------------------------------------------------------ reminders
static int n_items() { return R::count(); }

void test_reminders_empty_golden() {
  open_screen(sh::reminders_screen);
  draw();
  check_golden("reminders_empty");
}

void test_reminders_no_card_golden() {
  card(false);
  open_screen(sh::reminders_screen);
  k(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("No SD card", ra::message());
  draw();
  check_golden("reminders_nocard");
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

static void start_add(const char* title) {
  open_screen(sh::reminders_screen);
  k(Key::Ok);  // "Add reminder" row
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::Title);
  type(title);
  submit_title();
}

void test_reminders_title_screen_and_empty_title_refused() {
  open_screen(sh::reminders_screen);
  k(Key::Ok);
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::Title);
  draw();
  check_golden("reminders_title");
  submit_title();
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::Title);
  TEST_ASSERT_EQUAL_STRING("Type a title first", ra::message());
  k(Key::Back);  // keyboard cancel
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::List);
}

void test_reminders_add_flow_title_picker_save() {
  start_add("pills");
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::Picker);
  ra::Pick p = ra::pick();
  TEST_ASSERT_EQUAL(2026, p.year);
  TEST_ASSERT_EQUAL(11, p.month);
  TEST_ASSERT_EQUAL(13, p.day);
  TEST_ASSERT_EQUAL(13, p.hour);  // the next full hour after 12:00
  TEST_ASSERT_EQUAL(0, p.minute);
  draw();
  check_golden("reminders_picker");
  k(Key::Right);  // hour 14
  k(Key::Prev);   // field: day
  k(Key::Right);  // 14 Nov
  k(Key::Next);
  k(Key::Next);
  k(Key::Next);   // field: repeat
  k(Key::Right);  // daily
  k(Key::Right);  // weekly
  k(Key::Left);   // daily
  draw();
  check_golden("reminders_picker_daily");
  k(Key::Ok);
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::List);
  TEST_ASSERT_EQUAL_STRING("Reminder added", ra::message());
  TEST_ASSERT_EQUAL(1, n_items());
  const R::Item* it = R::at(0);
  TEST_ASSERT_EQUAL_STRING("pills", it->title);
  TEST_ASSERT_EQUAL_INT64(T0 + 86400 + 2 * 3600, it->due);  // 2026-11-14 14:00 UTC (offset 0)
  TEST_ASSERT_EQUAL((int)R::Repeat::Daily, (int)it->rep);
  TEST_ASSERT_EQUAL(1, ra::selected());  // the new reminder is selected
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &a));  // armed for the wake
  TEST_ASSERT_EQUAL_INT64(it->due, a.due);
  draw();
  check_golden("reminders_added");
}

void test_reminders_picker_uses_timezone_and_24h() {
  sys::settings::set_raw("tz", "{\"offset_min\":-300,\"next_change_unix\":0,\"next_offset_min\":0}");
  sys::settings::set_bool("clock.24h", true);
  start_add("zone");
  const ra::Pick p = ra::pick();
  TEST_ASSERT_EQUAL(8, p.hour);  // 12:00 UTC is 07:00 at UTC-5: next full hour 08:00 local
  draw();
  check_golden("reminders_picker_24h");
  k(Key::Ok);
  TEST_ASSERT_EQUAL_INT64(T0 + 3600, R::at(0)->due);  // 08:00 local = 13:00 UTC
}

void test_reminders_picker_rejects_the_past_and_clamps_days() {
  start_add("late");
  k(Key::Left);
  k(Key::Left);  // 11:00 today, already gone
  k(Key::Ok);
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::Picker);
  TEST_ASSERT_EQUAL_STRING("Pick a future time", ra::message());
  TEST_ASSERT_EQUAL(0, n_items());
  // clamp: day 30, then Month back to February gives 28
  k(Key::Prev);  // day field
  k(Key::Right, true);
  k(Key::Right, true);  // 13 + 14 = 27
  k(Key::Right);
  k(Key::Right);
  k(Key::Right);  // 30
  TEST_ASSERT_EQUAL(30, ra::pick().day);
  k(Key::Prev);  // month field
  for (int i = 0; i < 9; i++) k(Key::Left);  // Nov back to Feb
  TEST_ASSERT_EQUAL(2, ra::pick().month);
  TEST_ASSERT_EQUAL(28, ra::pick().day);
}

void test_reminders_picker_back_returns_to_the_title() {
  start_add("keepme");
  k(Key::Back);
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::Title);
  submit_title();  // the typed text is still there
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::Picker);
  k(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("keepme", R::at(0)->title);
}

static void seed_list() {
  R::add("Take the pills", T0 + 3 * 3600, R::Repeat::Daily);
  R::add("Dentist at the clinic on Main Street, second floor", T0 + 86400 + 3600, R::Repeat::None);
  const uint32_t late = R::add("Pay rent", T0 - 3600, R::Repeat::None);   // overdue
  const uint32_t snz = R::add("Call Sam", T0 + 1800, R::Repeat::Weekly);
  const uint32_t done = R::add("Old errand", T0 - 86400, R::Repeat::None);
  (void)late;
  R::snooze(snz, T0 - 100);
  R::mark_done(done, T0, timeutil::Tz{});
}

void test_reminders_list_golden_with_all_states() {
  seed_list();
  open_screen(sh::reminders_screen);
  TEST_ASSERT_EQUAL(5, n_items());
  k(Key::Next);
  draw();
  check_golden("reminders_list");
  // order: overdue, snoozed/soon, daily, dentist, done
  TEST_ASSERT_EQUAL_STRING("Pay rent", R::at(0)->title);
  TEST_ASSERT_EQUAL_STRING("Old errand", R::at(4)->title);
  TEST_ASSERT_TRUE(R::at(4)->done);
}

void test_reminders_list_scrolls_to_keep_the_selection_visible() {
  for (int i = 0; i < 14; i++) {
    char t[24];
    snprintf(t, sizeof t, "Item %02d", i + 1);
    R::add(t, T0 + 600 * (i + 1), R::Repeat::None);
  }
  open_screen(sh::reminders_screen);
  k(Key::Prev);  // wraps to the last row
  TEST_ASSERT_EQUAL(14, ra::selected());
  draw();
  check_golden("reminders_list_scrolled");
  k(Key::Next);  // wraps to Add
  TEST_ASSERT_EQUAL(0, ra::selected());
}

void test_reminders_menu_done_snooze_delete_cancel() {
  seed_list();
  open_screen(sh::reminders_screen);
  k(Key::Next);  // "Pay rent" (first by time)
  k(Key::Ok);
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::Menu);
  draw();
  check_golden("reminders_menu");
  k(Key::Back);  // closes without changes
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::List);
  TEST_ASSERT_EQUAL(5, n_items());
  // Snooze 10 min
  k(Key::Ok);
  k(Key::Right);
  k(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("Snoozed 10 min", ra::message());
  const R::Item* it = R::find(R::at(0)->id);
  (void)it;
  bool found = false;
  for (int i = 0; i < n_items(); i++)
    if (!strcmp(R::at(i)->title, "Pay rent")) {
      found = true;
      TEST_ASSERT_EQUAL_INT64(T0 + 600, R::at(i)->snooze);
    }
  TEST_ASSERT_TRUE(found);
  // Done on a one-shot reminder
  R::reset();
  R::load();
  const uint32_t id = R::at(0)->id;
  k(Key::Ok);  // selection stayed on row 1
  k(Key::Ok);  // "Done" is the first option
  TEST_ASSERT_EQUAL_STRING("Marked done", ra::message());
  TEST_ASSERT_TRUE(R::find(id)->done);
  // Delete the finished one: its menu has Delete / Cancel only
  int di = -1;
  for (int i = 0; i < n_items(); i++)
    if (R::at(i)->done && !strcmp(R::at(i)->title, "Old errand")) di = i;
  TEST_ASSERT_TRUE(di >= 0);
  while (ra::selected() != di + 1) k(Key::Next);
  k(Key::Ok);
  draw();
  check_golden("reminders_menu_done");
  k(Key::Ok);  // Delete
  TEST_ASSERT_EQUAL_STRING("Deleted", ra::message());
  TEST_ASSERT_EQUAL(4, n_items());
}

void test_reminders_enter_rearms_alarm_from_the_file() {
  R::add("Soon", T0 + 900, R::Repeat::None);
  A::clear(A::Kind::Reminder);
  open_screen(sh::reminders_screen);
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &a));
  TEST_ASSERT_EQUAL_INT64(T0 + 900, a.due);
}

void test_reminders_full_list_says_so() {
  for (int i = 0; i < R::kMax; i++) R::add("n", T0 + 100 + i, R::Repeat::None);
  open_screen(sh::reminders_screen);
  k(Key::Ok);
  TEST_ASSERT_TRUE(ra::phase() == ra::Phase::List);
  TEST_ASSERT_EQUAL_STRING("List full", ra::message());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_timer_set_screen_golden_and_default);
  RUN_TEST(test_timer_adjust_minutes_and_seconds);
  RUN_TEST(test_timer_start_counts_down_and_keeps_running_when_closed);
  RUN_TEST(test_timer_pause_resume_cancel);
  RUN_TEST(test_timer_presets_start_at_once);
  RUN_TEST(test_timer_held_arrow_moves_focus_once);
  RUN_TEST(test_timer_zero_does_not_start);
  RUN_TEST(test_timer_finish_shows_dialog_while_the_screen_is_open);
  RUN_TEST(test_stopwatch_start_stop_reset_and_tabs);
  RUN_TEST(test_stopwatch_over_an_hour_still_fits);
  RUN_TEST(test_timer_screen_redraws_once_per_second);
  RUN_TEST(test_timer_without_rtc_warns);
  RUN_TEST(test_reminders_empty_golden);
  RUN_TEST(test_reminders_no_card_golden);
  RUN_TEST(test_reminders_title_screen_and_empty_title_refused);
  RUN_TEST(test_reminders_add_flow_title_picker_save);
  RUN_TEST(test_reminders_picker_uses_timezone_and_24h);
  RUN_TEST(test_reminders_picker_rejects_the_past_and_clamps_days);
  RUN_TEST(test_reminders_picker_back_returns_to_the_title);
  RUN_TEST(test_reminders_list_golden_with_all_states);
  RUN_TEST(test_reminders_list_scrolls_to_keep_the_selection_visible);
  RUN_TEST(test_reminders_menu_done_snooze_delete_cancel);
  RUN_TEST(test_reminders_enter_rearms_alarm_from_the_file);
  RUN_TEST(test_reminders_full_list_says_so);
  return UNITY_END();
}
