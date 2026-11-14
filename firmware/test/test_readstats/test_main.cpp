// test_readstats (Phase 7.5 R4): sys/readstats sessions, totals, streak, trimming and the stats screen on the host HAL.
// Goldens in test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "apps/shell.h"
#include "apps/stats.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "sys/fsutil.h"
#include "sys/readstats.h"
#include "sys/settings.h"

namespace H = hal::host;
namespace R = sys::readstats;
namespace sh = apps::shell;
using input::Key;
typedef std::vector<uint8_t> Bytes;

constexpr int64_t T0 = 1794571200;  // 2026-11-13 12:00:00 UTC, a Friday
constexpr int64_t DAY0 = 1794528000;  // 2026-11-13 00:00:00 UTC
static const char* kSd = "/tmp/sw_test_readstats_sd";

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
    (void)!system("rm -rf /tmp/sw_test_readstats_sd; mkdir -p /tmp/sw_test_readstats_sd/books");
    H::fs_set_root(kSd);
    hal::fs::mount();
  } else {
    H::fs_set_root(nullptr);
  }
}

void setUp() {
  H::reset_all();
  sys::settings::reset();
  sh::reset();
  R::reset();
  hal::clock::set(T0);
  H::power_set_battery({true, 87, 4012, false});
  card(true);
  sh::stack().push(&sh::home_screen);
}
void tearDown() { sh::reset(); }

static std::string log_text() {
  std::string s;
  sys::fsutil::read_file(R::LOG_PATH, s);
  return s;
}
static int lines(const std::string& s) {
  int n = 0;
  for (char c : s) n += c == '\n';
  return n;
}
// A reading session of `minutes` minutes starting at `start`: a page turn every 60 s, leaving 30 s after the last one.
static void read_session(const char* id, int64_t start, int minutes) {
  for (int i = 0; i < minutes; i++) R::on_page_turn(id, start + 60 * i);
  R::on_leave(start + 60 * (minutes - 1) + 30);
}
static R::Stats stats(int64_t now = T0) {
  R::Stats st;
  TEST_ASSERT_TRUE(R::compute(now, timeutil::Tz{}, &st));
  return st;
}

void test_page_turns_in_a_row_form_one_session() {
  R::on_page_turn("aaaaaaaa", T0);
  R::on_page_turn("aaaaaaaa", T0 + 60);
  R::on_page_turn("aaaaaaaa", T0 + 150);
  TEST_ASSERT_TRUE(R::active());
  TEST_ASSERT_EQUAL(0, lines(log_text()));  // nothing written until it ends
  R::on_leave(T0 + 160);
  TEST_ASSERT_FALSE(R::active());
  const std::string l = log_text();
  TEST_ASSERT_EQUAL(1, lines(l));
  TEST_ASSERT_NOT_NULL(strstr(l.c_str(), "\"b\":\"aaaaaaaa\""));
  TEST_ASSERT_NOT_NULL(strstr(l.c_str(), "\"p\":3"));
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(160, st.today_s);  // start .. last turn + 10 s on the last page
  TEST_ASSERT_EQUAL(3, st.today_pages);
}

void test_idle_gap_ends_the_session_and_credits_the_idle_limit() {
  R::on_page_turn("aaaaaaaa", T0);
  R::on_page_turn("aaaaaaaa", T0 + 60);
  R::on_page_turn("aaaaaaaa", T0 + 60 + 121);  // more than 2 min later: a new session
  TEST_ASSERT_EQUAL(1, lines(log_text()));
  R::on_leave(T0 + 60 + 121 + 5);
  TEST_ASSERT_EQUAL(2, lines(log_text()));
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(60 + 120 + 5, st.today_s);  // first: 60 + capped 120; second: 5
  TEST_ASSERT_EQUAL(3, st.today_pages);
  TEST_ASSERT_EQUAL(2, st.sessions);
}

void test_just_under_two_minutes_continues_and_two_minutes_ends() {
  R::on_page_turn("aaaaaaaa", T0);
  R::on_page_turn("aaaaaaaa", T0 + 119);
  R::on_leave(T0 + 119);
  TEST_ASSERT_EQUAL(1, lines(log_text()));
  TEST_ASSERT_EQUAL(119, stats().today_s);
  R::on_page_turn("aaaaaaaa", T0 + 1000);
  R::on_page_turn("aaaaaaaa", T0 + 1120);  // exactly 120 s: a new session
  TEST_ASSERT_EQUAL(2, lines(log_text()));
  R::on_leave(T0 + 1120);
}

void test_leave_caps_the_last_page_time() {
  R::on_page_turn("aaaaaaaa", T0);
  R::on_leave(T0 + 3600);  // left an hour later: only the idle limit counts
  TEST_ASSERT_EQUAL(120, stats().today_s);
}

void test_flush_closes_only_idle_sessions() {
  R::on_page_turn("aaaaaaaa", T0);
  R::flush(T0 + 60);
  TEST_ASSERT_TRUE(R::active());
  R::flush(T0 + 120);
  TEST_ASSERT_FALSE(R::active());
  TEST_ASSERT_EQUAL(1, lines(log_text()));
}

void test_leave_without_a_session_is_a_no_op() {
  R::on_leave(T0);
  TEST_ASSERT_EQUAL(0, lines(log_text()));
}

void test_turning_to_another_book_closes_the_session() {
  R::on_page_turn("aaaaaaaa", T0);
  R::on_page_turn("bbbbbbbb", T0 + 30);
  R::on_leave(T0 + 40);
  const std::string l = log_text();
  TEST_ASSERT_EQUAL(2, lines(l));
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(2, st.ntop);
  TEST_ASSERT_EQUAL(2, st.sessions);
}

void test_unset_clock_is_ignored() {
  R::on_page_turn("aaaaaaaa", 0);
  TEST_ASSERT_FALSE(R::active());
  R::on_page_turn("aaaaaaaa", -5);
  TEST_ASSERT_FALSE(R::active());
}

void test_no_card_drops_the_session_without_crashing() {
  card(false);
  R::on_page_turn("aaaaaaaa", T0);
  R::on_leave(T0 + 10);
  TEST_ASSERT_FALSE(R::active());
  R::Stats st;
  TEST_ASSERT_FALSE(R::compute(T0, timeutil::Tz{}, &st));
}

void test_daily_totals_week_bars_and_weekday() {
  read_session("aaaaaaaa", T0, 10);                       // today, 9 min + 30 s
  read_session("aaaaaaaa", T0 - 86400, 4);                // yesterday
  read_session("bbbbbbbb", T0 - 3 * 86400, 6);            // 3 days ago
  read_session("bbbbbbbb", T0 - 9 * 86400, 20);           // outside the week
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(9 * 60 + 30, st.today_s);
  TEST_ASSERT_EQUAL(10, st.today_pages);
  TEST_ASSERT_EQUAL(9 * 60 + 30, st.day_s[6]);
  TEST_ASSERT_EQUAL(3 * 60 + 30, st.day_s[5]);
  TEST_ASSERT_EQUAL(0, st.day_s[4]);
  TEST_ASSERT_EQUAL(5 * 60 + 30, st.day_s[3]);
  TEST_ASSERT_EQUAL(0, st.day_s[2]);
  TEST_ASSERT_EQUAL(9 * 60 + 30 + 3 * 60 + 30 + 5 * 60 + 30, st.week_s);
  TEST_ASSERT_EQUAL(5, st.weekday);  // Friday
  TEST_ASSERT_EQUAL(4, st.sessions);
}

void test_session_across_midnight_is_split() {
  // 23:58 to 00:03 local: 2 min before midnight, 3 min (plus the tail) after
  const int64_t start = DAY0 - 120;
  R::on_page_turn("aaaaaaaa", start);
  R::on_page_turn("aaaaaaaa", start + 100);
  R::on_page_turn("aaaaaaaa", start + 200);
  R::on_leave(start + 300);  // end = start + 200 + 100
  const R::Stats st = stats(DAY0 + 3600);
  TEST_ASSERT_EQUAL(180, st.day_s[6]);  // 00:00 .. 00:03
  TEST_ASSERT_EQUAL(120, st.day_s[5]);
  TEST_ASSERT_EQUAL(0, st.today_pages);  // pages count on the day the session started
  TEST_ASSERT_EQUAL(3, st.day_pages[5]);
}

void test_local_day_uses_the_time_zone() {
  read_session("aaaaaaaa", DAY0 + 23 * 3600, 3);  // 23:00 UTC = 01:00 next day at +2
  timeutil::Tz tz;
  tz.offset_min = 120;
  R::Stats st;
  TEST_ASSERT_TRUE(R::compute(DAY0 + 23 * 3600 + 600, tz, &st));
  TEST_ASSERT_EQUAL(2 * 60 + 30, st.today_s);
  R::Stats utc;
  TEST_ASSERT_TRUE(R::compute(DAY0 + 23 * 3600 + 600, timeutil::Tz{}, &utc));
  TEST_ASSERT_EQUAL(2 * 60 + 30, utc.today_s);
}

void test_streak_counts_days_of_five_minutes() {
  read_session("aaaaaaaa", T0, 6);                 // today: 5 min 30 s, qualifies
  read_session("aaaaaaaa", T0 - 86400, 6);         // yesterday
  read_session("aaaaaaaa", T0 - 2 * 86400, 6);     // two days ago
  read_session("aaaaaaaa", T0 - 3 * 86400, 3);     // too short: breaks the streak
  read_session("aaaaaaaa", T0 - 4 * 86400, 30);
  TEST_ASSERT_EQUAL(3, stats().streak);
}

void test_streak_survives_a_day_not_yet_read() {
  read_session("aaaaaaaa", T0 - 86400, 6);
  read_session("aaaaaaaa", T0 - 2 * 86400, 6);
  TEST_ASSERT_EQUAL(2, stats().streak);          // today empty so far: not broken yet
  read_session("aaaaaaaa", T0, 3);               // today under 5 minutes: still not broken
  TEST_ASSERT_EQUAL(2, stats().streak);
}

void test_streak_broken_by_a_missed_day() {
  read_session("aaaaaaaa", T0 - 2 * 86400, 20);
  TEST_ASSERT_EQUAL(0, stats().streak);
}

void test_two_short_sessions_in_a_day_add_up_for_the_streak() {
  read_session("aaaaaaaa", T0, 3);                // 2 min 30 s
  read_session("aaaaaaaa", T0 + 3600, 3);         // 2 min 30 s: together 5 min
  TEST_ASSERT_EQUAL(1, stats().streak);
}

void test_top_books_sorted_with_titles() {
  R::set_title("aaaaaaaa", "Short one");
  read_session("aaaaaaaa", T0, 3);
  R::set_title("bbbbbbbb", "Long \"quoted\" one");
  read_session("bbbbbbbb", T0 + 1000, 10);
  read_session("cccccccc", T0 + 5000, 5);
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(3, st.ntop);
  TEST_ASSERT_EQUAL_STRING("bbbbbbbb", st.top[0].id8);
  TEST_ASSERT_EQUAL_STRING("Long \"quoted\" one", st.top[0].title);
  TEST_ASSERT_EQUAL_STRING("cccccccc", st.top[1].id8);
  TEST_ASSERT_EQUAL_STRING("", st.top[1].title);
  TEST_ASSERT_EQUAL_STRING("aaaaaaaa", st.top[2].id8);
  TEST_ASSERT_EQUAL(10, st.top[0].pages);
  TEST_ASSERT_EQUAL(1, st.top[0].sessions);
}

void test_top_books_cap_is_five() {
  const char* ids[7] = {"00000001", "00000002", "00000003", "00000004", "00000005", "00000006", "00000007"};
  for (int i = 0; i < 7; i++) read_session(ids[i], T0 + i * 1000, 2 + i);
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(R::kTopBooks, st.ntop);
  TEST_ASSERT_EQUAL_STRING("00000007", st.top[0].id8);
}

void test_log_is_trimmed() {
  for (int i = 0; i < R::kKeepSessions + 60; i++) read_session("aaaaaaaa", T0 - 200000 + i * 100, 1);
  const int n = lines(log_text());
  TEST_ASSERT_TRUE(n <= R::kKeepSessions + 40);
  TEST_ASSERT_TRUE(n >= R::kKeepSessions);
}

void test_bad_lines_and_bad_clocks_are_skipped() {
  read_session("aaaaaaaa", T0, 4);
  sys::fsutil::jsonl_append(R::LOG_PATH, "garbage");
  sys::fsutil::jsonl_append(R::LOG_PATH, "{\"b\":\"aaaaaaaa\",\"s\":100,\"e\":50,\"p\":3}");           // end before start
  sys::fsutil::jsonl_append(R::LOG_PATH, "{\"b\":\"aaaaaaaa\",\"s\":1000,\"e\":999999999,\"p\":3}");    // too long
  char future[96];
  snprintf(future, sizeof future, "{\"b\":\"aaaaaaaa\",\"s\":%lld,\"e\":%lld,\"p\":3}", (long long)(T0 + 5 * 86400),
           (long long)(T0 + 5 * 86400 + 60));
  sys::fsutil::jsonl_append(R::LOG_PATH, future);
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(1, st.sessions);
  TEST_ASSERT_EQUAL(3 * 60 + 30, st.total_s);
}

void test_summary_file_is_written_after_a_session() {
  R::set_title("aaaaaaaa", "A book");
  read_session("aaaaaaaa", T0, 6);
  std::string s;
  TEST_ASSERT_TRUE(sys::fsutil::read_file(R::SUMMARY_PATH, s));
  TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "\"total_s\":330"));
  TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "\"streak\":1"));
  TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "\"b\":\"aaaaaaaa\""));
  TEST_ASSERT_TRUE(s.size() < 1024);
}

void test_empty_card_has_zero_stats() {
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(0, st.sessions);
  TEST_ASSERT_EQUAL(0, st.streak);
  TEST_ASSERT_EQUAL(0, st.ntop);
}

// ------------------------------------------------------------------------------------------ screen
static void open_stats() { sh::stack().push(&sh::stats_screen); }
static void draw() { sh::stack().top()->draw(); }

static void seed_week() {
  R::set_title("aaaaaaaa", "The Left Hand of Darkness");
  read_session("aaaaaaaa", T0 - 6 * 86400, 12);
  read_session("aaaaaaaa", T0 - 5 * 86400, 25);
  read_session("bbbbbbbb", T0 - 3 * 86400, 7);
  R::set_title("cccccccc", "Dune");
  read_session("cccccccc", T0 - 2 * 86400, 40);
  read_session("cccccccc", T0 - 86400, 18);
  read_session("cccccccc", T0 - 3600, 15);
  R::set_title("aaaaaaaa", "The Left Hand of Darkness");
  read_session("aaaaaaaa", T0 - 1800, 9);
}

void test_screen_empty_golden() {
  open_stats();
  draw();
  check_golden("stats_empty");
}

void test_screen_week_golden() {
  seed_week();
  open_stats();
  draw();
  check_golden("stats_week");
}

void test_screen_no_card_golden() {
  card(false);
  open_stats();
  draw();
  check_golden("stats_no_card");
}

void test_screen_back_leaves() {
  open_stats();
  sh::stack().top()->key(Key::Back, false);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_screen_closes_an_idle_session_on_enter() {
  R::on_page_turn("aaaaaaaa", T0 - 600);
  open_stats();
  TEST_ASSERT_FALSE(R::active());
  TEST_ASSERT_EQUAL(1, lines(log_text()));
}

// ------------------------------------------------------------------------------------------ Phase 8.5 figures
static void put_state(const char* id, int pct) {
  char js[160];
  snprintf(js, sizeof js, "{\"v\":1,\"path\":\"/books/%s.epub\",\"title\":\"T\",\"pct\":%d,\"updated\":1,\"marks\":[]}", id, pct);
  sys::fsutil::write_atomic((std::string("/data/books/") + id + "/state.json").c_str(), js, strlen(js));
}

void test_time_of_day_buckets() {
  read_session("aaaaaaaa", DAY0 + 6 * 3600, 3);    // 06:00 morning, 150 s
  read_session("aaaaaaaa", DAY0 + 13 * 3600, 4);   // afternoon, 210 s
  read_session("aaaaaaaa", DAY0 + 18 * 3600, 5);   // evening, 270 s
  read_session("aaaaaaaa", DAY0 + 23 * 3600, 2);   // night, 90 s
  read_session("aaaaaaaa", DAY0 + 2 * 3600, 6);    // 02:00 is night too, 330 s
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(150, st.tod_s[R::kMorning]);
  TEST_ASSERT_EQUAL(210, st.tod_s[R::kAfternoon]);
  TEST_ASSERT_EQUAL(270, st.tod_s[R::kEvening]);
  TEST_ASSERT_EQUAL(90 + 330, st.tod_s[R::kNight]);
  TEST_ASSERT_EQUAL(R::kNight, R::top_tod(st));
}

void test_a_session_over_a_bucket_edge_is_split() {
  const int64_t s = DAY0 + 11 * 3600 + 58 * 60;  // 11:58
  R::on_page_turn("aaaaaaaa", s);
  R::on_page_turn("aaaaaaaa", s + 100);
  R::on_page_turn("aaaaaaaa", s + 200);
  R::on_leave(s + 250);  // ends 12:02:10
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(120, st.tod_s[R::kMorning]);
  TEST_ASSERT_EQUAL(130, st.tod_s[R::kAfternoon]);
  TEST_ASSERT_EQUAL(250, st.total_s);
}

void test_time_of_day_follows_the_time_zone() {
  read_session("aaaaaaaa", DAY0 + 3 * 3600, 3);  // 03:00 UTC: night; at +4 h it is 07:00, morning
  timeutil::Tz tz;
  tz.offset_min = 240;
  R::Stats st;
  TEST_ASSERT_TRUE(R::compute(T0, tz, &st));
  TEST_ASSERT_EQUAL(150, st.tod_s[R::kMorning]);
  TEST_ASSERT_EQUAL(0, st.tod_s[R::kNight]);
}

void test_weekday_totals_and_session_stats() {
  read_session("aaaaaaaa", T0, 3);                       // Friday (5), 150 s
  read_session("bbbbbbbb", T0 - 4 * 86400, 5);           // Monday (1), 270 s
  read_session("bbbbbbbb", T0 - 12 * 86400 + 600, 2);    // the Sunday before last (0), 90 s
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(150, st.wd_s[5]);
  TEST_ASSERT_EQUAL(270, st.wd_s[1]);
  TEST_ASSERT_EQUAL(90, st.wd_s[0]);
  TEST_ASSERT_EQUAL(0, st.wd_s[3]);
  TEST_ASSERT_EQUAL(3, st.sessions);
  TEST_ASSERT_EQUAL(510 / 3, st.avg_session_s);
  TEST_ASSERT_EQUAL(2, st.books);
}

void test_books_finished_come_from_state_json() {
  read_session("aaaaaaaa", T0, 3);
  read_session("bbbbbbbb", T0 + 1000, 3);
  read_session("cccccccc", T0 + 2000, 3);
  put_state("aaaaaaaa", 100);
  put_state("bbbbbbbb", 99);
  // cccccccc has no state file
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(3, st.books);
  TEST_ASSERT_EQUAL(1, st.books_finished);
}

void test_top_tod_is_minus_one_without_reading() { TEST_ASSERT_EQUAL(-1, R::top_tod(stats())); }

static R::BookDetail detail(const char* id, int pct, int64_t now = T0) {
  R::Stats st;
  R::BookDetail bd;
  TEST_ASSERT_TRUE(R::compute_book(now, timeutil::Tz{}, id, pct, &st, &bd));
  return bd;
}

void test_book_detail_figures_and_estimates() {
  // 3 days: 10 pages / 9.5 min, 6 / 5.5 min, 4 / 3.5 min on book a; another book b the same day is not counted.
  read_session("aaaaaaaa", T0 - 2 * 86400, 10);
  read_session("aaaaaaaa", T0 - 86400, 6);
  read_session("aaaaaaaa", T0, 4);
  read_session("bbbbbbbb", T0 + 4000, 30);
  const R::BookDetail bd = detail("aaaaaaaa", 40);
  TEST_ASSERT_TRUE(bd.found);
  TEST_ASSERT_EQUAL(570 + 330 + 210, bd.seconds);
  TEST_ASSERT_EQUAL(20, bd.pages);
  TEST_ASSERT_EQUAL(3, bd.sessions);
  TEST_ASSERT_EQUAL(3, bd.days);
  TEST_ASSERT_EQUAL(T0 - 2 * 86400, bd.first_read);
  TEST_ASSERT_EQUAL(1110 / 3, bd.daily_avg_s);
  TEST_ASSERT_EQUAL(20 * 600 / 1110, bd.ppm10);  // 1.0 pages a minute
  // left = seconds * (100 - pct) / pct
  TEST_ASSERT_EQUAL(1110 * 60 / 40, bd.left_s);
  const int64_t need = (bd.left_s + bd.daily_avg_s - 1) / bd.daily_avg_s;
  TEST_ASSERT_EQUAL(T0 + need * 86400, bd.est_finish);
  TEST_ASSERT_FALSE(bd.finished);
}

void test_book_detail_needs_data_before_estimating() {
  read_session("aaaaaaaa", T0, 2);  // 90 s: under kEstimateMinS
  R::BookDetail bd = detail("aaaaaaaa", 10);
  TEST_ASSERT_TRUE(bd.found);
  TEST_ASSERT_EQUAL(-1, bd.left_s);
  TEST_ASSERT_EQUAL(0, bd.est_finish);
  read_session("bbbbbbbb", T0, 10);
  bd = detail("bbbbbbbb", 0);  // no progress yet: no estimate
  TEST_ASSERT_EQUAL(-1, bd.left_s);
  TEST_ASSERT_EQUAL(0, bd.est_finish);
  bd = detail("cccccccc", 50);  // never read
  TEST_ASSERT_FALSE(bd.found);
  TEST_ASSERT_EQUAL(0, bd.seconds);
}

void test_book_detail_finished() {
  read_session("aaaaaaaa", T0 - 86400, 10);
  read_session("aaaaaaaa", T0 - 3600, 10);
  const R::BookDetail bd = detail("aaaaaaaa", 100);
  TEST_ASSERT_TRUE(bd.finished);
  TEST_ASSERT_EQUAL(0, bd.left_s);
  TEST_ASSERT_EQUAL(0, bd.est_finish);
  TEST_ASSERT_EQUAL(bd.last_read, bd.finished_at);
  TEST_ASSERT_TRUE(bd.finished_at > T0 - 3600);
}

void test_store_stays_bounded_with_many_books() {
  for (int i = 0; i < 50; i++) {
    char id[9];
    snprintf(id, sizeof id, "%08x", 0x100 + i);
    read_session(id, T0 - 100000 + i * 1000, 2);
  }
  const R::Stats st = stats();
  TEST_ASSERT_EQUAL(50, st.books);
  TEST_ASSERT_EQUAL(R::kTopBooks, st.ntop);
}

void test_screen_ok_goes_home() {
  sh::stack().push(&sh::settings_screen);
  open_stats();
  sh::stack().top()->key(Key::Ok, false);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

// A busy history for the goldens: every time of day and several weekdays.
static void seed_history() {
  struct S { int day; int hour; int min; const char* id; };
  const S s[] = {{-20, 7, 25, "aaaaaaaa"}, {-18, 8, 40, "aaaaaaaa"}, {-14, 21, 50, "aaaaaaaa"}, {-12, 13, 20, "bbbbbbbb"},
                 {-9, 19, 35, "bbbbbbbb"}, {-7, 22, 60, "cccccccc"}, {-6, 7, 15, "cccccccc"}, {-5, 12, 30, "cccccccc"},
                 {-4, 20, 45, "aaaaaaaa"}, {-3, 6, 10, "aaaaaaaa"}, {-2, 18, 55, "aaaaaaaa"}, {-1, 22, 30, "aaaaaaaa"},
                 {0, 8, 20, "aaaaaaaa"}};
  for (const S& x : s) read_session(x.id, DAY0 + (int64_t)x.day * 86400 + x.hour * 3600, x.min);
  put_state("aaaaaaaa", 100);
  put_state("bbbbbbbb", 12);
  put_state("cccccccc", 100);
}

void test_screen_history_golden() {
  seed_history();
  open_stats();
  draw();
  check_golden("stats_history");
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_page_turns_in_a_row_form_one_session);
  RUN_TEST(test_idle_gap_ends_the_session_and_credits_the_idle_limit);
  RUN_TEST(test_just_under_two_minutes_continues_and_two_minutes_ends);
  RUN_TEST(test_leave_caps_the_last_page_time);
  RUN_TEST(test_flush_closes_only_idle_sessions);
  RUN_TEST(test_leave_without_a_session_is_a_no_op);
  RUN_TEST(test_turning_to_another_book_closes_the_session);
  RUN_TEST(test_unset_clock_is_ignored);
  RUN_TEST(test_no_card_drops_the_session_without_crashing);
  RUN_TEST(test_daily_totals_week_bars_and_weekday);
  RUN_TEST(test_session_across_midnight_is_split);
  RUN_TEST(test_local_day_uses_the_time_zone);
  RUN_TEST(test_streak_counts_days_of_five_minutes);
  RUN_TEST(test_streak_survives_a_day_not_yet_read);
  RUN_TEST(test_streak_broken_by_a_missed_day);
  RUN_TEST(test_two_short_sessions_in_a_day_add_up_for_the_streak);
  RUN_TEST(test_top_books_sorted_with_titles);
  RUN_TEST(test_top_books_cap_is_five);
  RUN_TEST(test_log_is_trimmed);
  RUN_TEST(test_bad_lines_and_bad_clocks_are_skipped);
  RUN_TEST(test_summary_file_is_written_after_a_session);
  RUN_TEST(test_empty_card_has_zero_stats);
  RUN_TEST(test_screen_empty_golden);
  RUN_TEST(test_screen_week_golden);
  RUN_TEST(test_screen_no_card_golden);
  RUN_TEST(test_screen_back_leaves);
  RUN_TEST(test_screen_closes_an_idle_session_on_enter);
  RUN_TEST(test_time_of_day_buckets);
  RUN_TEST(test_a_session_over_a_bucket_edge_is_split);
  RUN_TEST(test_time_of_day_follows_the_time_zone);
  RUN_TEST(test_weekday_totals_and_session_stats);
  RUN_TEST(test_books_finished_come_from_state_json);
  RUN_TEST(test_top_tod_is_minus_one_without_reading);
  RUN_TEST(test_book_detail_figures_and_estimates);
  RUN_TEST(test_book_detail_needs_data_before_estimating);
  RUN_TEST(test_book_detail_finished);
  RUN_TEST(test_store_stays_bounded_with_many_books);
  RUN_TEST(test_screen_ok_goes_home);
  RUN_TEST(test_screen_history_golden);
  return UNITY_END();
}
