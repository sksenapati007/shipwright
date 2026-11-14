// test_alarm (Phase 7F): the alarm service (RTC slot + NVS persistence, ordering, deep-sleep timer arming), the reminder
// store (/data/reminders.jsonl), the alarm DIALOG for Timer / Reminder / a Pomodoro-style plug-in, and the S5 rules for
// a timer wake (it is an ordinary boot: the self-test completes before any sleep, Back-at-boot rollback still works).
// Goldens in test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/reminders.h"
#include "apps/shell.h"
#include "apps/timer.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/host/wake_hooks.h"
#include "hal/kv.h"
#include "hal/wake.h"
#include "sys/alarm.h"
#include "sys/otadata.h"
#include "sys/reminders.h"
#include "sys/settings.h"
#include "sys/sleep.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

namespace H = hal::host;
namespace A = sys::alarm;
namespace R = sys::reminders;
namespace sh = apps::shell;
namespace au = apps::alarmui;
using input::Key;
typedef std::vector<uint8_t> Bytes;

constexpr int64_t T0 = 1794571200;  // 2026-11-13 12:00:00 UTC, a Friday
static const char* kSd = "/tmp/sw_test_alarm_sd";
static std::string g_tmp;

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
    (void)!system("rm -rf /tmp/sw_test_alarm_sd; mkdir -p /tmp/sw_test_alarm_sd/books");
    H::fs_set_root(kSd);
    hal::fs::mount();
  } else {
    H::fs_set_root(nullptr);
  }
}

void setUp() {
  H::reset_all();
  H::wake_reset();
  sys::settings::reset();
  A::reset();
  R::reset();
  au::reset();
  sh::reset();
  apps::timer::reset();
  apps::reminders_app::reset();
  hal::clock::set(T0);
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
  card(true);
}
void tearDown() {}

static A::Alarm mk(int64_t due, const char* text, uint32_t arg = 0, uint32_t dur = 0, int64_t at = 0) {
  A::Alarm a;
  a.due = due;
  a.at = at;
  a.arg = arg;
  a.dur_s = dur;
  snprintf(a.text, sizeof a.text, "%s", text);
  return a;
}

// ------------------------------------------------------------------------------------------ service
void test_set_get_clear() {
  A::Alarm a;
  TEST_ASSERT_FALSE(A::get(A::Kind::Timer, &a));
  A::set(A::Kind::Timer, mk(T0 + 600, "Timer", 0, 600));
  TEST_ASSERT_TRUE(A::get(A::Kind::Timer, &a));
  TEST_ASSERT_EQUAL_INT64(T0 + 600, a.due);
  TEST_ASSERT_EQUAL_UINT32(600, a.dur_s);
  TEST_ASSERT_FALSE(A::get(A::Kind::Reminder, nullptr));
  A::clear(A::Kind::Timer);
  TEST_ASSERT_FALSE(A::get(A::Kind::Timer, nullptr));
}

void test_survives_deep_sleep_in_rtc_slot() {
  A::set(A::Kind::Reminder, mk(T0 + 5000, "Pills, \"twice\"", 7, 0, T0 + 4000));
  // A deep sleep keeps the RTC slot and wipes RAM: load() must take the slot as it is, even with NVS gone.
  hal::kv::del("alarm", "r");
  A::load();
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &a));
  TEST_ASSERT_EQUAL_INT64(T0 + 5000, a.due);
  TEST_ASSERT_EQUAL_INT64(T0 + 4000, a.at);
  TEST_ASSERT_EQUAL_UINT32(7, a.arg);
  TEST_ASSERT_EQUAL_STRING("Pills, \"twice\"", a.text);
}

void test_survives_power_loss_through_nvs() {
  A::set(A::Kind::Timer, mk(T0 + 90, "Timer", 0, 90));
  A::set(A::Kind::Reminder, mk(T0 + 3600, "Dentist, 3rd floor", 12, 0, T0 + 3000));
  memset(&A::g_rtc_slot, 0xA5, sizeof A::g_rtc_slot);  // cold boot: RTC memory is garbage
  A::load();
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Timer, &a));
  TEST_ASSERT_EQUAL_INT64(T0 + 90, a.due);
  TEST_ASSERT_EQUAL_UINT32(90, a.dur_s);
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &a));
  TEST_ASSERT_EQUAL_INT64(T0 + 3000, a.at);
  TEST_ASSERT_EQUAL_UINT32(12, a.arg);
  TEST_ASSERT_EQUAL_STRING("Dentist, 3rd floor", a.text);  // commas in the text survive
  TEST_ASSERT_FALSE(A::get(A::Kind::Pomodoro, nullptr));
}

void test_corrupt_rtc_crc_falls_back_to_nvs() {
  A::set(A::Kind::Timer, mk(T0 + 90, "Timer", 0, 90));
  A::g_rtc_slot.e[0].alarm.due = T0 + 1;  // a bit flip: magic still valid, crc no longer
  A::load();
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Timer, &a));
  TEST_ASSERT_EQUAL_INT64(T0 + 90, a.due);
}

void test_clear_removes_nvs_copy() {
  A::set(A::Kind::Timer, mk(T0 + 90, "Timer", 0, 90));
  A::clear(A::Kind::Timer);
  memset(&A::g_rtc_slot, 0, sizeof A::g_rtc_slot);
  A::load();
  TEST_ASSERT_FALSE(A::get(A::Kind::Timer, nullptr));
}

void test_next_due_and_future_ordering() {
  A::set(A::Kind::Timer, mk(T0 + 100, "t"));
  A::set(A::Kind::Reminder, mk(T0 - 50, "r"));
  A::set(A::Kind::Pomodoro, mk(T0 - 10, "p"));
  A::Kind k;
  A::Alarm a;
  TEST_ASSERT_TRUE(A::next_due(T0, &k, &a));
  TEST_ASSERT_EQUAL((int)A::Kind::Reminder, (int)k);  // earliest overdue first
  TEST_ASSERT_TRUE(A::next_future(T0, &k, &a));
  TEST_ASSERT_EQUAL((int)A::Kind::Timer, (int)k);
  TEST_ASSERT_FALSE(A::next_due(T0 - 100, &k, &a));
}

void test_arm_for_sleep_seconds() {
  TEST_ASSERT_FALSE(A::arm_for_sleep(T0));
  TEST_ASSERT_FALSE(H::wake_armed());
  A::set(A::Kind::Timer, mk(T0 + 600, "t"));
  TEST_ASSERT_TRUE(A::arm_for_sleep(T0));
  TEST_ASSERT_EQUAL_UINT32(600 - 9, H::wake_armed_seconds());  // delta/64 early
  A::clear(A::Kind::Timer);
  A::set(A::Kind::Reminder, mk(T0 + 100000, "r"));
  H::wake_reset();
  TEST_ASSERT_TRUE(A::arm_for_sleep(T0));
  TEST_ASSERT_EQUAL_UINT32(100000 - 90, H::wake_armed_seconds());  // margin capped at 90 s
  A::set(A::Kind::Reminder, mk(T0 + 30, "r"));
  A::arm_for_sleep(T0);
  TEST_ASSERT_EQUAL_UINT32(30, H::wake_armed_seconds());
}

void test_arm_skips_overdue_alarm() {
  A::set(A::Kind::Timer, mk(T0 - 5, "unanswered"));
  A::set(A::Kind::Reminder, mk(T0 + 1200, "later"));
  TEST_ASSERT_TRUE(A::arm_for_sleep(T0));
  TEST_ASSERT_EQUAL_UINT32(1200 - 18, H::wake_armed_seconds());
  A::clear(A::Kind::Reminder);
  H::wake_reset();
  TEST_ASSERT_FALSE_MESSAGE(A::arm_for_sleep(T0), "only an overdue alarm: nothing to wake for");
  TEST_ASSERT_FALSE(H::wake_armed());
}

// ------------------------------------------------------------------------------------------ reminder store
void test_reminders_add_roundtrip_and_escapes() {
  const uint32_t a = R::add("Take the pills", T0 + 3600, R::Repeat::Daily);
  const uint32_t b = R::add("Say \"hi\" \\ caf\xC3\xA9", T0 + 60, R::Repeat::None);
  TEST_ASSERT_TRUE(a > 0 && b > a);
  R::reset();
  TEST_ASSERT_TRUE(R::load());
  TEST_ASSERT_EQUAL(2, R::count());
  TEST_ASSERT_EQUAL_STRING("Say \"hi\" \\ caf\xC3\xA9", R::at(0)->title);  // sorted by time: b first
  TEST_ASSERT_EQUAL_UINT32(b, R::at(0)->id);
  TEST_ASSERT_EQUAL_STRING("Take the pills", R::at(1)->title);
  TEST_ASSERT_EQUAL((int)R::Repeat::Daily, (int)R::at(1)->rep);
  Bytes f;
  TEST_ASSERT_TRUE(read_file(std::string(kSd) + "/data/reminders.jsonl", f));
  TEST_ASSERT_TRUE(f.size() > 20 && f.back() == '\n');
}

void test_reminders_sort_active_before_done() {
  const uint32_t a = R::add("early", T0 + 100, R::Repeat::None);
  R::add("late", T0 + 900, R::Repeat::None);
  TEST_ASSERT_TRUE(R::mark_done(a, T0 + 200, timeutil::Tz{}));
  TEST_ASSERT_EQUAL_STRING("late", R::at(0)->title);
  TEST_ASSERT_EQUAL_STRING("early", R::at(1)->title);
  TEST_ASSERT_TRUE(R::at(1)->done);
}

void test_reminders_snooze_and_remove() {
  const uint32_t a = R::add("x", T0 + 100, R::Repeat::None);
  TEST_ASSERT_TRUE(R::snooze(a, T0 + 150));
  TEST_ASSERT_EQUAL_INT64(T0 + 150 + 600, R::effective_due(*R::find(a)));
  TEST_ASSERT_EQUAL_INT64(T0 + 100, R::find(a)->due);
  TEST_ASSERT_TRUE(R::remove(a));
  TEST_ASSERT_EQUAL(0, R::count());
  TEST_ASSERT_FALSE(R::remove(a));
  TEST_ASSERT_FALSE(R::snooze(a, T0));
}

void test_reminders_full_and_no_card() {
  for (int i = 0; i < R::kMax; i++) TEST_ASSERT_TRUE(R::add("n", T0 + 100 + i, R::Repeat::None) > 0);
  TEST_ASSERT_EQUAL_UINT32(0, R::add("one too many", T0 + 5, R::Repeat::None));
  TEST_ASSERT_EQUAL(R::kMax, R::count());
  TEST_ASSERT_EQUAL_UINT32(0, R::add("", T0, R::Repeat::None));
  R::reset();
  card(false);
  TEST_ASSERT_FALSE(R::load());
  TEST_ASSERT_EQUAL_UINT32(0, R::add("no card", T0 + 5, R::Repeat::None));
  TEST_ASSERT_EQUAL(0, R::count());
}

void test_reminders_corrupt_lines_skipped() {
  (void)!system("mkdir -p /tmp/sw_test_alarm_sd/data");
  const char* t = "garbage\n{\"id\":4,\"due\":99,\"rep\":2,\"done\":0,\"sn\":0,\"t\":\"ok\"}\n{\"id\":0,\"due\":1,\"t\":\"zero id\"}\n\n";
  write_file(std::string(kSd) + "/data/reminders.jsonl", Bytes(t, t + strlen(t)));
  TEST_ASSERT_TRUE(R::load());
  TEST_ASSERT_EQUAL(1, R::count());
  TEST_ASSERT_EQUAL_STRING("ok", R::at(0)->title);
  TEST_ASSERT_EQUAL((int)R::Repeat::Weekly, (int)R::at(0)->rep);
  TEST_ASSERT_TRUE(R::add("next", T0, R::Repeat::None) == 5);  // ids continue after the highest one
}

void test_long_title_is_cut_on_a_utf8_boundary() {
  std::string t;
  for (int i = 0; i < 30; i++) t += "\xC3\xA9";  // 60 bytes of e-acute
  const uint32_t id = R::add(t.c_str(), T0 + 100, R::Repeat::None);
  const R::Item* it = R::find(id);
  TEST_ASSERT_TRUE(strlen(it->title) <= R::kTitleCap - 1);
  TEST_ASSERT_EQUAL(0, (int)(strlen(it->title) % 2));
  R::sync_alarm();
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &a));
  TEST_ASSERT_EQUAL(0, (int)(strlen(a.text) % 2));  // the 39-byte alarm text also ends on a boundary
}

void test_local_time_conversion_and_repeat() {
  timeutil::Tz tz;
  tz.offset_min = -300;  // UTC-5
  timeutil::Civil c = {};
  c.year = 2026; c.month = 11; c.day = 14; c.hour = 15; c.minute = 0;
  const int64_t u = R::unix_from_local(tz, c);
  TEST_ASSERT_EQUAL_INT64(1794571200 + 86400 + 8 * 3600, u);  // 15:00 at -5 h is 20:00 UTC the next day
  TEST_ASSERT_EQUAL(29, R::days_in_month(2028, 2));
  TEST_ASSERT_EQUAL(28, R::days_in_month(2027, 2));
  TEST_ASSERT_EQUAL(29, R::days_in_month(2000, 2));
  TEST_ASSERT_EQUAL(28, R::days_in_month(2100, 2));
  // daily: due long ago, now is later the same day: next slot is tomorrow at the same wall time
  tz = timeutil::Tz{};
  const int64_t due = T0 - 5 * 86400;  // 12:00 UTC five days ago
  TEST_ASSERT_EQUAL_INT64(T0 + 86400, R::next_due_after(tz, due, R::Repeat::Daily, T0));
  TEST_ASSERT_EQUAL_INT64(T0 + 7 * 86400, R::next_due_after(tz, due - 2 * 86400, R::Repeat::Weekly, T0 + 3600));
  TEST_ASSERT_EQUAL_INT64(T0 + 500, R::next_due_after(tz, T0 + 500, R::Repeat::Daily, T0));  // still in the future
  TEST_ASSERT_EQUAL_INT64(due, R::next_due_after(tz, due, R::Repeat::None, T0));
}

void test_repeat_keeps_wall_time_across_dst() {
  timeutil::Tz tz;
  tz.offset_min = -300;                      // before the change
  tz.next_offset_min = -240;                 // after it
  tz.next_change_unix = T0 + 2 * 86400 + 6 * 3600;  // a couple of days ahead
  timeutil::Civil c = {};
  c.year = 2026; c.month = 11; c.day = 13; c.hour = 21; c.minute = 0;  // 21:00 local, UTC-5
  const int64_t due = R::unix_from_local(tz, c);
  const int64_t next = R::next_due_after(tz, due, R::Repeat::Daily, due + 3 * 86400 - 7200);
  const timeutil::Civil l = timeutil::civil_from_unix(timeutil::local_time(tz, next));
  TEST_ASSERT_EQUAL(21, l.hour);  // 21:00 wall time on the day after the offset changed
  TEST_ASSERT_EQUAL(16, l.day);
}

void test_sync_alarm_follows_store() {
  TEST_ASSERT_FALSE(A::get(A::Kind::Reminder, nullptr));
  const uint32_t a = R::add("first", T0 + 500, R::Repeat::None);
  R::add("second", T0 + 900, R::Repeat::None);
  R::sync_alarm();
  A::Alarm al;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &al));
  TEST_ASSERT_EQUAL_INT64(T0 + 500, al.due);
  TEST_ASSERT_EQUAL_UINT32(a, al.arg);
  TEST_ASSERT_EQUAL_STRING("first", al.text);
  R::snooze(a, T0 + 100);  // snoozed to T0+700: still first
  R::sync_alarm();
  A::get(A::Kind::Reminder, &al);
  TEST_ASSERT_EQUAL_INT64(T0 + 700, al.due);
  TEST_ASSERT_EQUAL_INT64(T0 + 500, al.at);
  R::remove(a);
  R::sync_alarm();
  A::get(A::Kind::Reminder, &al);
  TEST_ASSERT_EQUAL_STRING("second", al.text);
  R::remove(R::at(0)->id);
  R::sync_alarm();
  TEST_ASSERT_FALSE(A::get(A::Kind::Reminder, nullptr));
}

// ------------------------------------------------------------------------------------------ dialogs
static void draw_backdrop(const ui::Screen& s) { s.draw(); }  // the screen behind the modal

void test_timer_dialog_ok_and_restart() {
  au::boot();
  A::set(A::Kind::Timer, mk(T0 + 600, "Timer", 0, 600));
  TEST_ASSERT_FALSE(au::tick(T0 + 599));
  TEST_ASSERT_FALSE(au::active());
  TEST_ASSERT_TRUE(au::tick(T0 + 600));
  TEST_ASSERT_TRUE(au::active());
  TEST_ASSERT_EQUAL_STRING("Time's up \xC2\xB7 10:00", au::dialog_message());
  hal::clock::set(T0 + 600);  // the countdown behind the dialog reads 00:00
  draw_backdrop(sh::timer_screen);
  au::draw(hal::display::fb());
  check_golden("alarm_timer_done");
  // Restart (Right moves to it, Ok picks it): the same length again from now
  hal::clock::set(T0 + 610);
  TEST_ASSERT_TRUE(au::key(Key::Right, false));
  TEST_ASSERT_TRUE(au::key(Key::Ok, false));
  TEST_ASSERT_FALSE(au::active());
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Timer, &a));
  TEST_ASSERT_EQUAL_INT64(T0 + 1210, a.due);
  TEST_ASSERT_EQUAL_UINT32(600, a.dur_s);
  // second time: OK clears
  TEST_ASSERT_TRUE(au::tick(T0 + 1210));
  TEST_ASSERT_TRUE(au::key(Key::Ok, false));
  TEST_ASSERT_FALSE(A::get(A::Kind::Timer, nullptr));
}

void test_back_counts_as_first_answer_and_held_keys_are_ignored() {
  au::boot();
  A::set(A::Kind::Timer, mk(T0, "Timer", 0, 60));
  au::tick(T0);
  TEST_ASSERT_FALSE(au::key(Key::Ok, true));  // a held key is not an answer
  TEST_ASSERT_TRUE(au::active());
  TEST_ASSERT_TRUE(au::key(Key::Back, false));
  TEST_ASSERT_FALSE(au::active());
  TEST_ASSERT_FALSE(A::get(A::Kind::Timer, nullptr));
}

void test_reminder_dialog_ok_marks_done_and_next_arms() {
  au::boot();
  const uint32_t a = R::add("Take pills", T0 + 3 * 3600, R::Repeat::None);  // 15:00 UTC
  R::add("Later", T0 + 9 * 3600, R::Repeat::None);
  R::sync_alarm();
  hal::clock::set(T0 + 3 * 3600);
  TEST_ASSERT_TRUE(au::tick(hal::clock::now()));
  TEST_ASSERT_EQUAL_STRING("Take pills \xC2\xB7 3:00p", au::dialog_message());
  draw_backdrop(sh::reminders_screen);
  au::draw(hal::display::fb());
  check_golden("alarm_reminder_due");
  TEST_ASSERT_TRUE(au::key(Key::Ok, false));
  R::reset();
  R::load();
  TEST_ASSERT_TRUE(R::find(a)->done);
  A::Alarm al;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &al));
  TEST_ASSERT_EQUAL_STRING("Later", al.text);  // the next reminder is armed
}

void test_reminder_dialog_snooze_ten_minutes_keeps_original_time() {
  au::boot();
  const uint32_t a = R::add("Call Sam", T0 + 3 * 3600, R::Repeat::Daily);
  R::sync_alarm();
  const int64_t now = T0 + 3 * 3600 + 20;
  hal::clock::set(now);
  au::tick(now);
  TEST_ASSERT_TRUE(au::key(Key::Right, false));
  TEST_ASSERT_TRUE(au::key(Key::Ok, false));
  A::Alarm al;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &al));
  TEST_ASSERT_EQUAL_INT64(now + 600, al.due);
  TEST_ASSERT_EQUAL_INT64(T0 + 3 * 3600, al.at);
  TEST_ASSERT_EQUAL_INT64(now + 600, R::effective_due(*R::find(a)));
  // ten minutes later the dialog names the ORIGINAL time
  hal::clock::set(now + 600);
  au::tick(now + 600);
  TEST_ASSERT_EQUAL_STRING("Call Sam \xC2\xB7 3:00p", au::dialog_message());
}

void test_repeating_reminder_ok_advances_not_done() {
  au::boot();
  const uint32_t a = R::add("Water plants", T0 + 3600, R::Repeat::Weekly);
  R::sync_alarm();
  hal::clock::set(T0 + 3600);
  au::tick(T0 + 3600);
  au::key(Key::Ok, false);
  TEST_ASSERT_FALSE(R::find(a)->done);
  TEST_ASSERT_EQUAL_INT64(T0 + 3600 + 7 * 86400, R::find(a)->due);
  A::Alarm al;
  A::get(A::Kind::Reminder, &al);
  TEST_ASSERT_EQUAL_INT64(T0 + 3600 + 7 * 86400, al.due);
}

void test_reminder_answer_without_card_still_clears_or_snoozes() {
  au::boot();
  A::set(A::Kind::Reminder, mk(T0 + 10, "No card", 3, 0, T0 + 10));
  card(false);
  R::reset();
  hal::clock::set(T0 + 10);
  au::tick(T0 + 10);
  au::key(Key::Right, false);
  au::key(Key::Ok, false);  // snooze: the alarm slot carries it
  A::Alarm al;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &al));
  TEST_ASSERT_EQUAL_INT64(T0 + 10 + 600, al.due);
  hal::clock::set(T0 + 610);
  au::tick(T0 + 610);
  au::key(Key::Ok, false);
  TEST_ASSERT_FALSE(A::get(A::Kind::Reminder, nullptr));
}

void test_unanswered_dialog_returns_after_a_reboot() {
  au::boot();
  A::set(A::Kind::Timer, mk(T0 + 60, "Timer", 0, 60));
  hal::clock::set(T0 + 60);
  au::tick(T0 + 60);
  TEST_ASSERT_TRUE(au::active());
  // the device sleeps with the dialog up (the e-ink keeps it), a key wakes it: RAM is gone, the slot is not
  au::reset();
  TEST_ASSERT_FALSE(au::active());
  au::boot();
  TEST_ASSERT_TRUE(au::tick(T0 + 600));
  TEST_ASSERT_EQUAL_STRING("Time's up \xC2\xB7 1:00", au::dialog_message());
}

static void pomo_message(const A::Alarm& a, char* out, size_t cap) { snprintf(out, cap, "Focus done \xC2\xB7 round %u", (unsigned)a.arg); }
static int g_pomo_choice = -1;
static void pomo_answer(const A::Alarm& a, int choice) {
  g_pomo_choice = choice;
  if (choice == 0) A::set(A::Kind::Pomodoro, mk(hal::clock::now() + 300, "Break", a.arg + 1, 300));
  else A::clear(A::Kind::Pomodoro);
}
static const A::Handler kPomo = {"Pomodoro", {"Start break", "Stop"}, pomo_message, pomo_answer};

void test_pomodoro_plugs_in_through_the_api() {
  au::boot();
  A::set_handler(A::Kind::Pomodoro, &kPomo);
  A::set(A::Kind::Pomodoro, mk(T0 + 1500, "Focus", 1, 1500));
  hal::clock::set(T0 + 1500);
  TEST_ASSERT_TRUE(au::tick(T0 + 1500));
  TEST_ASSERT_EQUAL_STRING("Focus done \xC2\xB7 round 1", au::dialog_message());
  au::key(Key::Ok, false);
  TEST_ASSERT_EQUAL(0, g_pomo_choice);
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Pomodoro, &a));
  TEST_ASSERT_EQUAL_UINT32(2, a.arg);
  TEST_ASSERT_EQUAL_INT64(T0 + 1800, a.due);
}

void test_earliest_due_alarm_shows_first_then_the_next() {
  au::boot();
  A::set(A::Kind::Timer, mk(T0 - 5, "Timer", 0, 30));
  A::set(A::Kind::Reminder, mk(T0 - 50, "Older", 9, 0, T0 - 50));
  TEST_ASSERT_TRUE(au::tick(T0));
  TEST_ASSERT_NOT_NULL(strstr(au::dialog_message(), "Older"));
  TEST_ASSERT_FALSE_MESSAGE(au::tick(T0), "one dialog at a time");
  au::key(Key::Ok, false);
  TEST_ASSERT_TRUE(au::tick(T0));
  TEST_ASSERT_NOT_NULL(strstr(au::dialog_message(), "Time's up"));
}

void test_boot_rearms_from_reminder_file() {
  R::add("Pushed by Harbor", T0 + 4000, R::Repeat::None);
  A::reset();
  hal::kv::del("alarm", "r");  // nothing armed yet: only the file knows
  au::boot();
  A::Alarm a;
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, &a));
  TEST_ASSERT_EQUAL_STRING("Pushed by Harbor", a.text);
}

void test_boot_without_card_keeps_saved_reminder_alarm() {
  A::set(A::Kind::Reminder, mk(T0 + 100, "kept", 1, 0, T0 + 100));
  card(false);
  R::reset();
  au::boot();
  TEST_ASSERT_TRUE(A::get(A::Kind::Reminder, nullptr));
}

// ------------------------------------------------------------------------------------------ S5: a timer wake is a boot
static Bytes build_image(int markers) {
  Bytes seg;
  for (int i = 0; i < 300; i++) seg.push_back((uint8_t)(i * 7 + 3));
  std::string tag = SHIPWRIGHT_BOARD_TAG;
  for (int m = 0; m < markers; m++) {
    seg.push_back('.');
    seg.insert(seg.end(), tag.begin(), tag.end());
    seg.push_back(0);
  }
  while (seg.size() % 4) seg.push_back(0);
  Bytes img(24, 0);
  img[0] = 0xE9;
  img[1] = 1;
  img[12] = 9;
  img[23] = 1;
  uint32_t load = 0x3C010020, len = (uint32_t)seg.size();
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(load >> (8 * i)));
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(len >> (8 * i)));
  img.insert(img.end(), seg.begin(), seg.end());
  uint8_t x = 0xEF;
  for (uint8_t b : seg) x ^= b;
  while ((img.size() & 15) != 15) img.push_back(0);
  img.push_back(x);
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, img.data(), img.size());
  uint8_t h[32];
  sha256_final(&c, h);
  img.insert(img.end(), h, h + 32);
  return img;
}
static void setup_banks() {
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/alarm_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  H::ota_set_dir(g_tmp.c_str());
  write_file(g_tmp + "/app1.bin", build_image(1));
  write_file(g_tmp + "/app0.bin", build_image(0));
  Bytes od(0x2000, 0xFF);
  uint8_t e[32];
  sys::otadata::make_entry(6, sys::otadata::New, e);
  memcpy(od.data() + 0x1000, e, 32);
  write_file(g_tmp + "/otadata.bin", od);
  H::ota_set_running(1);
}
static void cleanup_banks() {
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}
static jmp_buf g_jmp;
static bool g_slept = false, g_pending_at_sleep = true;
static void on_deep_sleep() {
  g_slept = true;
  g_pending_at_sleep = sh::diag().self_test() == apps::SelfTest::Pending;
  longjmp(g_jmp, 1);
}
static bool run_until_sleep(int steps) {
  g_slept = false;
  H::power_set_deep_sleep_hook(on_deep_sleep);
  if (setjmp(g_jmp) == 0) {
    for (int i = 0; i < steps; i++) {
      sh::loop_once();
      hal::power::idle(10);
    }
  }
  H::power_set_deep_sleep_hook(nullptr);
  return g_slept;
}
static int boot_try() {
  char v[16];
  return hal::kv::get("sw", "boot_try", v, sizeof v) ? atoi(v) : 0;
}

void test_timer_wake_runs_the_self_test_before_sleeping_and_confirms_the_boot() {
  setup_banks();
  A::set(A::Kind::Timer, mk(T0 + 30, "Timer", 0, 30));
  H::wake_set_timer_wake(true);
  au::boot();
  TEST_ASSERT_TRUE(au::woke_by_timer());
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_EQUAL(1, boot_try());  // this boot counts as a try until the self-test passes
  // A Power press right away (the user, or nothing: even a request to sleep) must wait for the self-test.
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_FALSE_MESSAGE(g_pending_at_sleep, "slept before the self-test finished");
  TEST_ASSERT_EQUAL_MESSAGE(0, boot_try(), "the completed self-test must clear boot_try");
  TEST_ASSERT_TRUE(H::ota_marked_valid());
  cleanup_banks();
}

void test_back_held_at_boot_still_rolls_back_with_an_alarm_pending() {
  setup_banks();
  A::set(A::Kind::Timer, mk(T0 + 30, "Timer", 0, 30));
  H::wake_set_timer_wake(true);
  H::input_push(hal::input::Back, 400);
  au::boot();
  TEST_ASSERT_EQUAL((int)apps::Flow::Restart, (int)sh::boot());
  cleanup_banks();
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_set_get_clear);
  RUN_TEST(test_survives_deep_sleep_in_rtc_slot);
  RUN_TEST(test_survives_power_loss_through_nvs);
  RUN_TEST(test_corrupt_rtc_crc_falls_back_to_nvs);
  RUN_TEST(test_clear_removes_nvs_copy);
  RUN_TEST(test_next_due_and_future_ordering);
  RUN_TEST(test_arm_for_sleep_seconds);
  RUN_TEST(test_arm_skips_overdue_alarm);
  RUN_TEST(test_reminders_add_roundtrip_and_escapes);
  RUN_TEST(test_reminders_sort_active_before_done);
  RUN_TEST(test_reminders_snooze_and_remove);
  RUN_TEST(test_reminders_full_and_no_card);
  RUN_TEST(test_reminders_corrupt_lines_skipped);
  RUN_TEST(test_long_title_is_cut_on_a_utf8_boundary);
  RUN_TEST(test_local_time_conversion_and_repeat);
  RUN_TEST(test_repeat_keeps_wall_time_across_dst);
  RUN_TEST(test_sync_alarm_follows_store);
  RUN_TEST(test_timer_dialog_ok_and_restart);
  RUN_TEST(test_back_counts_as_first_answer_and_held_keys_are_ignored);
  RUN_TEST(test_reminder_dialog_ok_marks_done_and_next_arms);
  RUN_TEST(test_reminder_dialog_snooze_ten_minutes_keeps_original_time);
  RUN_TEST(test_repeating_reminder_ok_advances_not_done);
  RUN_TEST(test_reminder_answer_without_card_still_clears_or_snoozes);
  RUN_TEST(test_unanswered_dialog_returns_after_a_reboot);
  RUN_TEST(test_pomodoro_plugs_in_through_the_api);
  RUN_TEST(test_earliest_due_alarm_shows_first_then_the_next);
  RUN_TEST(test_boot_rearms_from_reminder_file);
  RUN_TEST(test_boot_without_card_keeps_saved_reminder_alarm);
  RUN_TEST(test_timer_wake_runs_the_self_test_before_sleeping_and_confirms_the_boot);
  RUN_TEST(test_back_held_at_boot_still_rolls_back_with_an_alarm_pending);
  return UNITY_END();
}
