// test_memlog (Phase 11): the hourly "mem:" line in /log.txt. Fake clock (hal::power::idle advances virtual time).
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>

#include "apps/shell.h"
#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/kv.h"
#include "hal/power.h"
#include "sys/fsutil.h"
#include "sys/log.h"
#include "sys/memlog.h"
#include "sys/settings.h"

namespace H = hal::host;
static std::string g_tmp;
static const int64_t T0 = 1794571200;

static int count_lines(const char* needle = "mem: heap") {
  std::string all;
  if (!sys::fsutil::read_file("/log.txt", all, 512 * 1024)) return 0;
  int n = 0;
  for (size_t p = all.find(needle); p != std::string::npos; p = all.find(needle, p + 1)) n++;
  return n;
}
static std::string log_text() {
  std::string all;
  sys::fsutil::read_file("/log.txt", all, 512 * 1024);
  return all;
}

void setUp() {
  H::reset_all();
  sys::memlog::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/memlog_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  H::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  H::clock_set_rtc_ok(true);
  hal::clock::set(T0);
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::power_set_battery({true, 87, 4012, false});
}
void tearDown() {
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  H::fs_set_root(nullptr);
}

// Ten-minute loop passes for `minutes` of awake time.
static void run(int minutes) {
  for (int i = 0; i < minutes / 10; i++) {
    hal::power::idle(10 * 60 * 1000);
    sys::memlog::tick();
  }
}

void test_two_lines_after_two_hours_and_none_twice_in_an_hour() {
  sys::memlog::tick();  // first pass of a cold boot: starts the awake hour, no line
  TEST_ASSERT_EQUAL(0, count_lines());
  run(59);               // 50 minutes of passes
  TEST_ASSERT_EQUAL_MESSAGE(0, count_lines(), "nothing inside the first hour");
  run(10);               // 60 minutes
  TEST_ASSERT_EQUAL(1, count_lines());
  run(50);
  TEST_ASSERT_EQUAL_MESSAGE(1, count_lines(), "never twice in one hour");
  run(10);               // 2 hours
  TEST_ASSERT_EQUAL(2, count_lines());
  const std::string t = log_text();
  TEST_ASSERT_NOT_NULL(strstr(t.c_str(), "mem: heap 217088 largest 98304 psram "));
  TEST_ASSERT_NOT_NULL_MESSAGE(strstr(t.c_str(), " up 60\n"), "minutes awake in this boot");
  TEST_ASSERT_NOT_NULL(strstr(t.c_str(), " up 120\n"));
}

void test_line_uses_the_hal_numbers() {
  H::power_set_heap(123456, 7890);
  sys::memlog::tick();
  run(60);
  const std::string t = log_text();
  TEST_ASSERT_NOT_NULL(strstr(t.c_str(), "mem: heap 123456 largest 7890 psram "));
  char want[64];
  snprintf(want, sizeof want, "psram %u largest %u up 60", (unsigned)hal::power::psram_free(), (unsigned)hal::power::psram_largest());
  TEST_ASSERT_NOT_NULL(strstr(t.c_str(), want));
}

void test_wake_logs_at_most_once_per_hour_in_total() {
  // First boot after sleep with no earlier line: logs at once.
  H::power_set_wake_reason(4);  // timer / key wake
  sys::memlog::tick();
  TEST_ASSERT_EQUAL(1, count_lines());
  sys::memlog::tick();
  TEST_ASSERT_EQUAL_MESSAGE(1, count_lines(), "one line per boot at most from the wake rule");
  // Slept 30 minutes, woke again: silent.
  hal::clock::set(T0 + 30 * 60);
  sys::memlog::reset();  // a new boot
  sys::memlog::tick();
  TEST_ASSERT_EQUAL(1, count_lines());
  // 61 minutes after the line: logs.
  hal::clock::set(T0 + 61 * 60);
  sys::memlog::reset();
  sys::memlog::tick();
  TEST_ASSERT_EQUAL(2, count_lines());
  // Quiet wakes every minute for 50 minutes: no line.
  for (int i = 1; i <= 50; i++) {
    hal::clock::set(T0 + 61 * 60 + i * 60);
    sys::memlog::reset();
    sys::memlog::tick();
  }
  TEST_ASSERT_EQUAL_MESSAGE(2, count_lines(), "a minute clock must not log a line a minute");
}

void test_awake_line_counts_for_the_wake_rule() {
  sys::memlog::tick();
  run(60);
  TEST_ASSERT_EQUAL(1, count_lines());
  // sleep 10 minutes after that line and wake: silent, because the awake line is recent
  run(10);
  H::power_set_wake_reason(4);
  sys::memlog::reset();
  sys::memlog::tick();
  TEST_ASSERT_EQUAL(1, count_lines());
}

void test_cold_boot_and_unset_clock_are_silent() {
  H::clock_set_rtc_ok(false);
  H::power_set_wake_reason(4);
  sys::memlog::tick();
  TEST_ASSERT_EQUAL_MESSAGE(0, count_lines(), "a wake with the RTC not set cannot tell how long it slept");
  run(60);
  TEST_ASSERT_EQUAL_MESSAGE(1, count_lines(), "the awake hour still counts");
}

void test_no_card_is_harmless() {
  H::fs_set_root(nullptr);
  sys::memlog::tick();
  run(120);  // SW_LOG without a card returns quietly
  TEST_PASS();
}

void test_log_stays_under_its_cap() {
  // 400 hours of awake time: 400 lines of about 70 bytes, far under the 256 KB cap, and the roll still works when it is hit.
  sys::memlog::tick();
  for (int h = 0; h < 400; h++) run(60);
  TEST_ASSERT_EQUAL(400, count_lines());
  struct stat st;
  TEST_ASSERT_EQUAL(0, stat((g_tmp + "/log.txt").c_str(), &st));
  TEST_ASSERT_TRUE((uint32_t)st.st_size < sys::LOG_MAX_BYTES);
  // fill the log to the cap with other lines: the next mem line is still written and the file is rolled
  for (int i = 0; i < 3000; i++) SW_LOG("filler line %d with some padding to make it long enough to fill the log quickly, yes", i);
  run(60);
  TEST_ASSERT_TRUE(count_lines() >= 1);
  TEST_ASSERT_EQUAL(0, stat((g_tmp + "/log.txt").c_str(), &st));
  TEST_ASSERT_TRUE((uint32_t)st.st_size <= sys::LOG_MAX_BYTES);
}

static jmp_buf g_jmp;
static void on_sleep() { longjmp(g_jmp, 1); }

void test_shell_loop_calls_it() {
  sys::settings::reset();
  sys::settings::set_int("sleep.idle_s", 0);  // never idle-sleep: the loop runs for an hour of virtual time
  sys::settings::save();                      // boot() loads the card's settings
  apps::shell::reset();
  H::power_set_deep_sleep_hook(on_sleep);
  int passes = 0;
  if (setjmp(g_jmp) == 0) {
    apps::shell::boot();
    for (; passes < 6 * 61; passes++) {
      apps::shell::loop_once();
      hal::power::idle(10 * 1000);
    }
  }
  H::power_set_deep_sleep_hook(nullptr);
  char m[64];
  snprintf(m, sizeof m, "the shell slept after %d passes", passes);
  TEST_ASSERT_EQUAL_MESSAGE(6 * 61, passes, m);
  TEST_ASSERT_TRUE_MESSAGE(count_lines() >= 1, "the shell loop must call memlog::tick");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_two_lines_after_two_hours_and_none_twice_in_an_hour);
  RUN_TEST(test_line_uses_the_hal_numbers);
  RUN_TEST(test_wake_logs_at_most_once_per_hour_in_total);
  RUN_TEST(test_awake_line_counts_for_the_wake_rule);
  RUN_TEST(test_cold_boot_and_unset_clock_are_silent);
  RUN_TEST(test_no_card_is_harmless);
  RUN_TEST(test_log_stays_under_its_cap);
  RUN_TEST(test_shell_loop_calls_it);
  return UNITY_END();
}
