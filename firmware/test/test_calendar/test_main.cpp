// test_calendar (Phase 7, task 7B): sys/calstore (streamed index of /data/calendar.jsonl, local-day arithmetic, all-day
// and multi-day events, escapes, 2000-event cap on a file over 1 MiB) and apps/calendar (month grid for Feb 2028 and for
// months starting on a Sunday / Monday, week-start setting, marked days, day list, event detail, keys).
// Goldens: cal_month, cal_month_sunday, cal_month_monday, cal_day, cal_day_multi, cal_day_empty, cal_event,
// cal_event_multi, cal_nofile.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "input/keys.h"
#include "apps/calendar.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "sys/calstore.h"
#include "sys/settings.h"

namespace cs = sys::calstore;
namespace cal = apps::calendar;
namespace sh = apps::shell;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;

static int64_t U(int y, int m, int d, int hh = 0, int mm = 0) {
  return (int64_t)cs::days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60;
}
static void mount_card() {
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}
static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static std::string ev(int64_t s, int64_t e, bool all, const char* t, const char* loc = "", const char* d = "") {
  char b[1400];
  snprintf(b, sizeof b, "{\"s\":%lld,\"e\":%lld,\"all\":%s,\"t\":\"%s\",\"loc\":\"%s\",\"d\":\"%s\"}\n", (long long)s, (long long)e,
           all ? "true" : "false", t, loc, d);
  return b;
}
static const char* kHeader = "{\"v\":1,\"synced\":1805000000,\"source\":\"ics\"}\n";

// Feb 2028: dots on 3, 14 (3 events), 20-22, 25-26, 29 (4 events).
static void feb2028() {
  std::string f = kHeader;
  f += ev(U(2028, 2, 3, 10), U(2028, 2, 3, 11), false, "Dentist", "Rua Augusta 12");
  f += ev(U(2028, 2, 14), U(2028, 2, 15), true, "Valentine's Day");
  f += ev(U(2028, 2, 14, 9), U(2028, 2, 14, 9, 30), false, "Standup");
  f += ev(U(2028, 2, 14, 12), U(2028, 2, 14, 13), false, "Lunch with Ana", "Caf\\u00e9 Central, Lisbon",
          "Bring the draft of the harbour map and the tide tables.\\nAna is vegetarian.");
  f += ev(U(2028, 2, 20), U(2028, 2, 23), true, "Ship builders conference", "Porto");
  f += ev(U(2028, 2, 25, 22), U(2028, 2, 26, 2), false, "Night shift");
  f += ev(U(2028, 2, 29, 8), U(2028, 2, 29, 9), false, "A");
  f += ev(U(2028, 2, 29, 10), U(2028, 2, 29, 11), false, "B");
  f += ev(U(2028, 2, 29, 12), U(2028, 2, 29, 13), false, "C");
  f += ev(U(2028, 2, 29, 14), U(2028, 2, 29, 15), false, "D");
  put("/data/calendar.jsonl", f);
}
// Feb 2026 starts on a Sunday (28 days).
static void feb2026() {
  std::string f = kHeader;
  f += ev(U(2026, 2, 2, 9), U(2026, 2, 2, 10), false, "Review");
  f += ev(U(2026, 2, 10), U(2026, 2, 11), true, "Anniversary");
  f += ev(U(2026, 2, 10, 18), U(2026, 2, 10, 19), false, "Dinner");
  f += ev(U(2026, 2, 28, 7), U(2026, 2, 28, 8), false, "Market");
  put("/data/calendar.jsonl", f);
}

static void set_now(int64_t unix) { hal::clock::set(unix); }

void setUp() {
  hal::host::reset_all();
  sys::settings::reset();
  cs::unload();
  cal::reset();
  sh::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/cal_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  set_now(U(2028, 2, 14, 10, 15));
}
void tearDown() {
  cal::reset();
  cs::unload();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
}

// ---- goldens ----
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
static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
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

// A held arrow key arrives as the device sends it: the key-down short press, then the hold (input::Keys).
static void press(Key k, bool held = false) {
  if (held && input::press_on_down(k)) cal::calendar_screen.key(k, false);
  cal::calendar_screen.key(k, held);
}
static void open_cal() {
  mount_card();
  sh::push(&sh::home_screen);
  sh::push(&cal::calendar_screen);
}
static int32_t D(int y, int m, int d) { return cs::days_from_civil(y, m, d); }

// ---------------- calstore ----------------

void test_arithmetic() {
  TEST_ASSERT_EQUAL(29, cs::days_in_month(2028, 2));
  TEST_ASSERT_EQUAL(28, cs::days_in_month(2026, 2));
  TEST_ASSERT_EQUAL(28, cs::days_in_month(2100, 2));
  TEST_ASSERT_EQUAL(29, cs::days_in_month(2000, 2));
  TEST_ASSERT_EQUAL(31, cs::days_in_month(2026, 12));
  TEST_ASSERT_EQUAL(0, cs::days_from_civil(1970, 1, 1));
  TEST_ASSERT_EQUAL(4, cs::weekday_of_days(0));                       // Thursday
  TEST_ASSERT_EQUAL(2, cs::weekday_of_days(D(2028, 2, 1)));           // Tuesday
  TEST_ASSERT_EQUAL(0, cs::weekday_of_days(D(2026, 2, 1)));           // Sunday
  TEST_ASSERT_EQUAL(1, cs::weekday_of_days(D(2026, 9, 7)));           // Monday
  TEST_ASSERT_EQUAL(6, cs::weekday_of_days(D(1969, 12, 27)));         // Saturday, before the epoch
  int y, m, d;
  cs::civil_from_days(D(2028, 2, 29), &y, &m, &d);
  TEST_ASSERT_EQUAL(2028, y);
  TEST_ASSERT_EQUAL(2, m);
  TEST_ASSERT_EQUAL(29, d);
}

void test_header_and_events_load() {
  feb2028();
  mount_card();
  TEST_ASSERT_EQUAL(cs::State::Ok, cs::load(timeutil::Tz()));
  TEST_ASSERT_EQUAL(10, cs::count());
  TEST_ASSERT_EQUAL_INT64(1805000000, cs::synced());
  TEST_ASSERT_EQUAL_STRING("ics", cs::source());
  TEST_ASSERT_FALSE(cs::truncated());
  TEST_ASSERT_EQUAL(0, cs::skipped());
  char t[cs::TITLE_CAP];
  TEST_ASSERT_TRUE(cs::title(3, t, sizeof t));
  TEST_ASSERT_EQUAL_STRING("Lunch with Ana", t);
  cs::Detail dt;
  TEST_ASSERT_TRUE(cs::detail(3, &dt));
  TEST_ASSERT_EQUAL_STRING("Caf\xc3\xa9 Central, Lisbon", dt.loc);  // é -> UTF-8
  TEST_ASSERT_EQUAL_STRING("Bring the draft of the harbour map and the tide tables. Ana is vegetarian.", dt.desc);
  cs::unload();
  TEST_ASSERT_FALSE(cs::loaded());
  TEST_ASSERT_EQUAL(0, cs::count());
}

void test_no_file_and_no_card() {
  TEST_ASSERT_EQUAL(cs::State::NoFile, cs::load(timeutil::Tz()));  // no card
  mount_card();
  TEST_ASSERT_EQUAL(cs::State::NoFile, cs::load(timeutil::Tz()));  // no file
  put("/data/calendar.jsonl", "this is not json\n{broken\n");
  TEST_ASSERT_EQUAL(cs::State::Unreadable, cs::load(timeutil::Tz()));
  TEST_ASSERT_EQUAL(2, cs::skipped());
  put("/data/calendar.jsonl", "");
  TEST_ASSERT_EQUAL(cs::State::Ok, cs::load(timeutil::Tz()));  // an empty file is an empty calendar
  TEST_ASSERT_EQUAL(0, cs::count());
}

void test_bad_lines_skipped_crlf_and_no_trailing_newline() {
  std::string f = kHeader;
  f += "garbage\n";
  f += std::string(5000, 'x') + "\n";  // over LINE_MAX: skipped, never truncated into an event
  f += "{\"t\":\"no start\"}\n";
  std::string good = ev(U(2028, 2, 5, 9), U(2028, 2, 5, 10), false, "Good one");
  good.pop_back();  // no newline after the last line, only a stray carriage return
  f += good + "\r";
  put("/data/calendar.jsonl", f);
  mount_card();
  TEST_ASSERT_EQUAL(cs::State::Ok, cs::load(timeutil::Tz()));
  TEST_ASSERT_EQUAL(1, cs::count());
  TEST_ASSERT_EQUAL(3, cs::skipped());
  char t[cs::TITLE_CAP];
  TEST_ASSERT_TRUE(cs::title(0, t, sizeof t));
  TEST_ASSERT_EQUAL_STRING("Good one", t);
}

void test_all_day_and_multi_day_ranges() {
  feb2028();
  mount_card();
  cs::load(timeutil::Tz());
  // Valentine's all-day: one day only (the end is exclusive).
  cs::Info v = cs::info(1);
  TEST_ASSERT_TRUE(v.all);
  TEST_ASSERT_EQUAL(D(2028, 2, 14), v.day0);
  TEST_ASSERT_EQUAL(D(2028, 2, 14), v.day1);
  // Conference: Feb 20, 21, 22.
  cs::Info c = cs::info(4);
  TEST_ASSERT_EQUAL(D(2028, 2, 20), c.day0);
  TEST_ASSERT_EQUAL(D(2028, 2, 22), c.day1);
  // Night shift crosses midnight: Feb 25 and 26.
  cs::Info n = cs::info(5);
  TEST_ASSERT_FALSE(n.all);
  TEST_ASSERT_EQUAL(D(2028, 2, 25), n.day0);
  TEST_ASSERT_EQUAL(D(2028, 2, 26), n.day1);
  int idx[8];
  TEST_ASSERT_EQUAL(1, cs::events_on(D(2028, 2, 21), idx, 8));
  TEST_ASSERT_EQUAL(0, cs::events_on(D(2028, 2, 23), idx, 8));
  TEST_ASSERT_EQUAL(1, cs::events_on(D(2028, 2, 26), idx, 8));
  // Feb 14: the all-day event first, then by start time.
  TEST_ASSERT_EQUAL(3, cs::events_on(D(2028, 2, 14), idx, 8));
  char t[cs::TITLE_CAP];
  cs::title(idx[0], t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("Valentine's Day", t);
  cs::title(idx[1], t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("Standup", t);
  cs::title(idx[2], t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("Lunch with Ana", t);
}

void test_marked_days_counts() {
  feb2028();
  mount_card();
  cs::load(timeutil::Tz());
  const int32_t first = D(2028, 2, 1);
  uint8_t c[29];
  cs::day_counts(first, 29, c);
  for (int d = 1; d <= 29; d++) {
    int want = 0;
    if (d == 3) want = 1;
    else if (d == 14) want = 3;
    else if (d >= 20 && d <= 22) want = 1;
    else if (d == 25 || d == 26) want = 1;
    else if (d == 29) want = 4;
    TEST_ASSERT_EQUAL_MESSAGE(want, c[d - 1], "day count");
  }
}

void test_timezone_moves_events_between_days() {
  put("/data/calendar.jsonl", std::string(kHeader) + ev(U(2028, 2, 14, 2), U(2028, 2, 14, 3), false, "Early"));
  mount_card();
  cs::load(timeutil::Tz());
  TEST_ASSERT_EQUAL(D(2028, 2, 14), cs::info(0).day0);
  timeutil::Tz west;
  west.offset_min = -300;  // 02:00 UTC is 21:00 the day before
  cs::load(west);
  TEST_ASSERT_EQUAL(D(2028, 2, 13), cs::info(0).day0);
  timeutil::Tz east;
  east.offset_min = 120;
  cs::load(east);
  TEST_ASSERT_EQUAL(D(2028, 2, 14), cs::info(0).day0);
  // an event ending exactly at local midnight stays on its own day
  put("/data/calendar.jsonl", std::string(kHeader) + ev(U(2028, 2, 14, 22), U(2028, 2, 15, 0), false, "Late"));
  cs::load(timeutil::Tz());
  TEST_ASSERT_EQUAL(D(2028, 2, 14), cs::info(0).day1);
}

void test_escapes_surrogates_and_truncation() {
  std::string longdesc(700, 'z');
  std::string f = kHeader;
  f += ev(U(2028, 3, 1, 9), U(2028, 3, 1, 10), false, "Quote \\\"hi\\\" \\\\ \\/ \\ud83d\\ude80 end", "", longdesc.c_str());
  put("/data/calendar.jsonl", f);
  mount_card();
  cs::load(timeutil::Tz());
  cs::Detail dt;
  TEST_ASSERT_TRUE(cs::detail(0, &dt));
  TEST_ASSERT_EQUAL_STRING("Quote \"hi\" \\ / \xf0\x9f\x9a\x80 end", dt.title);
  TEST_ASSERT_EQUAL((int)(cs::DESC_CAP - 1), (int)strlen(dt.desc));  // cut to fit, still NUL-terminated
}

// A line of exactly LINE_CAP bytes is kept and read back whole (the NUL goes after it, not into the next buffer); one
// byte more is skipped.
static std::string line_of(size_t total, const char* title) {
  const std::string head = std::string("{\"s\":") + std::to_string((long long)U(2028, 3, 1, 9)) + ",\"e\":" +
                           std::to_string((long long)U(2028, 3, 1, 10)) + ",\"all\":false,\"t\":\"" + title + "\",\"d\":\"";
  const std::string tail = "\"}";
  std::string l = head + std::string(total - head.size() - tail.size(), 'q') + tail;
  return l;
}
void test_line_exactly_line_cap_long() {
  std::string f = kHeader;
  f += line_of(cs::LINE_CAP, "Exact") + "\n";
  f += line_of(cs::LINE_CAP + 1, "TooLong") + "\n";
  f += ev(U(2028, 3, 2, 9), U(2028, 3, 2, 10), false, "After");
  put("/data/calendar.jsonl", f);
  mount_card();
  TEST_ASSERT_EQUAL(cs::State::Ok, cs::load(timeutil::Tz()));
  TEST_ASSERT_EQUAL(2, cs::count());
  TEST_ASSERT_EQUAL(1, cs::skipped());
  cs::Detail dt;
  TEST_ASSERT_TRUE(cs::detail(0, &dt));
  TEST_ASSERT_EQUAL_STRING("Exact", dt.title);
  TEST_ASSERT_TRUE(cs::detail(1, &dt));
  TEST_ASSERT_EQUAL_STRING("After", dt.title);
  cs::unload();
}

void test_2000_events_stream_from_a_file_over_1mib() {
  std::string desc(480, 'x');
  std::string f = kHeader;
  for (int i = 0; i < 2000; i++) {
    char t[24];
    snprintf(t, sizeof t, "Event %04d", i);
    f += ev(U(2028, 1, 1) + i * 3600, U(2028, 1, 1) + i * 3600 + 1800, false, t, "Somewhere", desc.c_str());
  }
  put("/data/calendar.jsonl", f);
  struct stat st;
  TEST_ASSERT_EQUAL(0, stat((g_tmp + "/data/calendar.jsonl").c_str(), &st));
  TEST_ASSERT_TRUE_MESSAGE(st.st_size > 1024 * 1024, "the fixture must exceed 1 MiB");
  mount_card();
  const uint32_t before = hal::power::psram_free();
  TEST_ASSERT_EQUAL(cs::State::Ok, cs::load(timeutil::Tz()));
  TEST_ASSERT_EQUAL(2000, cs::count());
  TEST_ASSERT_FALSE(cs::truncated());
  // only the compact index and two small scratch buffers are held, never the file
  TEST_ASSERT_TRUE(before - hal::power::psram_free() < 64 * 1024);
  char t[cs::TITLE_CAP];
  TEST_ASSERT_TRUE(cs::title(0, t, sizeof t));
  TEST_ASSERT_EQUAL_STRING("Event 0000", t);
  TEST_ASSERT_TRUE(cs::title(1999, t, sizeof t));
  TEST_ASSERT_EQUAL_STRING("Event 1999", t);
  cs::Detail dt;
  TEST_ASSERT_TRUE(cs::detail(1234, &dt));
  TEST_ASSERT_EQUAL_STRING("Event 1234", dt.title);
  TEST_ASSERT_EQUAL(480, (int)strlen(dt.desc));
  // 24 events a day: the day list is cut at its cap only when it must be
  int idx[cs::DAY_LIST_MAX];
  TEST_ASSERT_EQUAL(24, cs::events_on(D(2028, 1, 1), idx, cs::DAY_LIST_MAX));
  cs::unload();
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
}

void test_more_than_2000_is_capped_and_flagged() {
  std::string f = kHeader;
  for (int i = 0; i < 2100; i++) f += ev(U(2028, 1, 1) + i * 600, U(2028, 1, 1) + i * 600 + 60, false, "x");
  put("/data/calendar.jsonl", f);
  mount_card();
  TEST_ASSERT_EQUAL(cs::State::Ok, cs::load(timeutil::Tz()));
  TEST_ASSERT_EQUAL(2000, cs::count());
  TEST_ASSERT_TRUE(cs::truncated());
}

// ---------------- the app ----------------

void test_month_grid_feb_2028_golden() {
  feb2028();
  open_cal();
  TEST_ASSERT_EQUAL(D(2028, 2, 14), cal::selected_day());
  cal::calendar_screen.draw();
  check_golden("cal_month");
}

void test_month_starting_on_sunday_golden() {
  feb2026();
  set_now(U(2026, 2, 10, 8));
  open_cal();
  cal::calendar_screen.draw();
  check_golden("cal_month_sunday");
}

void test_week_start_setting_changes_the_grid() {
  feb2026();
  set_now(U(2026, 2, 10, 8));
  sys::settings::set_int("cal.week_start", 1);
  open_cal();
  cal::calendar_screen.draw();
  check_golden("cal_month_monday");  // Feb 2026 with Monday first: the 1st lands in the last column, five rows
  sh::pop();
  sys::settings::set_int("cal.week_start", 6);  // Saturday first also works (and stays in range)
  sh::push(&cal::calendar_screen);
  cal::calendar_screen.draw();
}

void test_no_calendar_file_golden() {
  mount_card();
  sh::push(&sh::home_screen);
  sh::push(&cal::calendar_screen);
  cal::calendar_screen.draw();
  check_golden("cal_nofile");
}

void test_month_keys_move_day_week_month() {
  feb2028();
  open_cal();
  press(Key::Right);
  TEST_ASSERT_EQUAL(D(2028, 2, 15), cal::selected_day());
  press(Key::Left);
  press(Key::Left);
  TEST_ASSERT_EQUAL(D(2028, 2, 13), cal::selected_day());
  press(Key::Next);
  TEST_ASSERT_EQUAL(D(2028, 2, 20), cal::selected_day());
  press(Key::Prev);
  press(Key::Prev);
  TEST_ASSERT_EQUAL(D(2028, 2, 6), cal::selected_day());
  press(Key::Prev);  // across the month start
  TEST_ASSERT_EQUAL(D(2028, 1, 30), cal::selected_day());
  press(Key::Right, true);  // held: a month, clamped to its length
  TEST_ASSERT_EQUAL(D(2028, 2, 29), cal::selected_day());
  press(Key::Right, true);
  TEST_ASSERT_EQUAL(D(2028, 3, 29), cal::selected_day());
  press(Key::Left, true);
  press(Key::Left, true);
  TEST_ASSERT_EQUAL(D(2028, 1, 29), cal::selected_day());
  press(Key::Ok, true);  // held Ok: today
  TEST_ASSERT_EQUAL(D(2028, 2, 14), cal::selected_day());
  cal::calendar_screen.draw();  // every month renders (no crash on short and long ones)
  for (int i = 0; i < 14; i++) {
    press(Key::Right, true);
    cal::calendar_screen.draw();
  }
}

void test_day_list_event_detail_and_back_chain() {
  feb2028();
  open_cal();
  TEST_ASSERT_EQUAL(2, sh::stack().depth());
  press(Key::Ok);
  TEST_ASSERT_EQUAL((int)cal::View::Day, (int)cal::view());
  TEST_ASSERT_EQUAL(3, cal::day_event_count());
  cal::calendar_screen.draw();
  check_golden("cal_day");
  press(Key::Next);
  press(Key::Next);
  TEST_ASSERT_EQUAL(2, cal::selected_row());
  press(Key::Next);  // wraps
  TEST_ASSERT_EQUAL(0, cal::selected_row());
  press(Key::Prev);
  TEST_ASSERT_EQUAL(2, cal::selected_row());
  press(Key::Ok);
  TEST_ASSERT_EQUAL((int)cal::View::Event, (int)cal::view());
  cal::calendar_screen.draw();
  check_golden("cal_event");
  press(Key::Right);  // neighbouring event of the same day (wraps to the all-day one)
  TEST_ASSERT_EQUAL(0, cal::selected_row());
  press(Key::Back);
  TEST_ASSERT_EQUAL((int)cal::View::Day, (int)cal::view());
  press(Key::Back);
  TEST_ASSERT_EQUAL((int)cal::View::Month, (int)cal::view());
  TEST_ASSERT_EQUAL(2, sh::stack().depth());
  press(Key::Back);  // leaves the app
  TEST_ASSERT_EQUAL(1, sh::stack().depth());
  TEST_ASSERT_FALSE(cs::loaded());  // the store went with it
}

void test_multi_day_event_rows_and_detail() {
  feb2028();
  open_cal();
  cal::select_day(D(2028, 2, 26));
  press(Key::Ok);
  TEST_ASSERT_EQUAL(1, cal::day_event_count());
  cal::calendar_screen.draw();
  check_golden("cal_day_multi");  // "until 02:00 (day 2 of 2)"
  press(Key::Ok);
  cal::calendar_screen.draw();
  check_golden("cal_event_multi");
}

void test_empty_day_shows_a_note_and_ok_stays_put() {
  feb2028();
  open_cal();
  cal::select_day(D(2028, 2, 10));
  press(Key::Ok);
  TEST_ASSERT_EQUAL(0, cal::day_event_count());
  press(Key::Ok);  // nothing to open
  TEST_ASSERT_EQUAL((int)cal::View::Day, (int)cal::view());
  press(Key::Next);
  cal::calendar_screen.draw();
  check_golden("cal_day_empty");
}

void test_clock_unset_opens_on_the_first_event() {
  feb2028();
  hal::host::clock_set_rtc_ok(false);
  open_cal();
  TEST_ASSERT_EQUAL(D(2028, 2, 3), cal::selected_day());
  cal::calendar_screen.draw();
}

void test_reads_only_the_calendar_file() {
  // the app must work from /data/calendar.jsonl alone: no other file on the card is needed
  feb2028();
  open_cal();
  press(Key::Ok);
  press(Key::Ok);
  cal::calendar_screen.draw();
  TEST_ASSERT_TRUE(cs::loaded());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_arithmetic);
  RUN_TEST(test_header_and_events_load);
  RUN_TEST(test_no_file_and_no_card);
  RUN_TEST(test_bad_lines_skipped_crlf_and_no_trailing_newline);
  RUN_TEST(test_all_day_and_multi_day_ranges);
  RUN_TEST(test_marked_days_counts);
  RUN_TEST(test_timezone_moves_events_between_days);
  RUN_TEST(test_escapes_surrogates_and_truncation);
  RUN_TEST(test_line_exactly_line_cap_long);
  RUN_TEST(test_2000_events_stream_from_a_file_over_1mib);
  RUN_TEST(test_more_than_2000_is_capped_and_flagged);
  RUN_TEST(test_month_grid_feb_2028_golden);
  RUN_TEST(test_month_starting_on_sunday_golden);
  RUN_TEST(test_week_start_setting_changes_the_grid);
  RUN_TEST(test_no_calendar_file_golden);
  RUN_TEST(test_month_keys_move_day_week_month);
  RUN_TEST(test_day_list_event_detail_and_back_chain);
  RUN_TEST(test_multi_day_event_rows_and_detail);
  RUN_TEST(test_empty_day_shows_a_note_and_ok_stays_put);
  RUN_TEST(test_clock_unset_opens_on_the_first_event);
  RUN_TEST(test_reads_only_the_calendar_file);
  return UNITY_END();
}
