// test_sys (Phase 2, task 2D): time zone, drift, idle decision, battery-flat, unset clock, resume magic.
#include <string.h>
#include <unity.h>

#include "hal/host/hooks.h"
#include "sys/sleep.h"
#include "sys/timeutil.h"

using namespace timeutil;
using namespace sleepmgr;

void setUp() { hal::host::reset_all(); }
void tearDown() {}

void test_tz_before_after_change() {
  Tz tz{60, 1000000, 120};
  TEST_ASSERT_EQUAL_INT32(60, tz_offset_min(tz, 999999));
  TEST_ASSERT_EQUAL_INT32(120, tz_offset_min(tz, 1000000));
  TEST_ASSERT_EQUAL_INT32(120, tz_offset_min(tz, 2000000));
  TEST_ASSERT_EQUAL_INT64(999999 + 3600, local_time(tz, 999999));
  TEST_ASSERT_EQUAL_INT64(1000000 + 7200, local_time(tz, 1000000));
  Tz none{-300, 0, 0};
  TEST_ASSERT_EQUAL_INT32(-300, tz_offset_min(none, 5));
}

void test_drift() {
  int32_t ppm = 7;
  TEST_ASSERT_FALSE(compute_drift_ppm(6 * 3600 - 1, 1, &ppm));
  TEST_ASSERT_EQUAL_INT32(7, ppm);
  // 86400 s elapsed, clock 1 s fast -> about 12 ppm
  TEST_ASSERT_TRUE(compute_drift_ppm(86400, 1, &ppm));
  TEST_ASSERT_EQUAL_INT32(12, ppm);
  TEST_ASSERT_TRUE(compute_drift_ppm(86400, -1, &ppm));
  TEST_ASSERT_EQUAL_INT32(-12, ppm);
  TEST_ASSERT_TRUE(compute_drift_ppm(86400, 100, &ppm));
  TEST_ASSERT_EQUAL_INT32(500, ppm);
  TEST_ASSERT_TRUE(compute_drift_ppm(86400, -100, &ppm));
  TEST_ASSERT_EQUAL_INT32(-500, ppm);
  TEST_ASSERT_EQUAL_INT32(500, clamp_ppm(9999));
  TEST_ASSERT_EQUAL_INT32(-500, clamp_ppm(-9999));
  // application: 100 ppm fast over 1e6 s -> subtract 100 s
  TEST_ASSERT_EQUAL_INT64(2000000 - 100, apply_drift(2000000, 1000000, 100));
  TEST_ASSERT_EQUAL_INT64(2000000 + 100, apply_drift(2000000, 1000000, -100));
  // clamped on application too
  TEST_ASSERT_EQUAL_INT64(2000000 - 500, apply_drift(2000000, 1000000, 100000));
  TEST_ASSERT_EQUAL_INT64(1000, apply_drift(1000, 2000, 100));  // before sync: unchanged
}

void test_civil() {
  Civil c = civil_from_unix(1767225600);  // 2026-01-01 00:00 Thursday
  TEST_ASSERT_EQUAL_INT(2026, c.year);
  TEST_ASSERT_EQUAL_INT(1, c.month);
  TEST_ASSERT_EQUAL_INT(1, c.day);
  TEST_ASSERT_EQUAL_INT(4, c.weekday);
  c = civil_from_unix(1709164800 + 3600 * 13 + 60 * 7 + 9);  // 2024-02-29 13:07:09
  TEST_ASSERT_EQUAL_INT(2024, c.year);
  TEST_ASSERT_EQUAL_INT(2, c.month);
  TEST_ASSERT_EQUAL_INT(29, c.day);
  TEST_ASSERT_EQUAL_INT(13, c.hour);
  TEST_ASSERT_EQUAL_INT(7, c.minute);
  TEST_ASSERT_EQUAL_INT(9, c.second);
  TEST_ASSERT_EQUAL_INT(4, c.weekday);
}

void test_rtc_unset_shows_dashes() {
  char buf[8];
  hal::host::clock_set_rtc_ok(false);
  TEST_ASSERT_FALSE(hal::clock::rtc_ok());
  format_hhmm(hal::clock::now(), hal::clock::rtc_ok(), buf, sizeof buf);
  TEST_ASSERT_EQUAL_STRING("--:--", buf);
  hal::host::clock_set_rtc_ok(true);
  hal::clock::set(1709164800 + 3600 * 13 + 60 * 7);
  format_hhmm(hal::clock::now(), hal::clock::rtc_ok(), buf, sizeof buf);
  TEST_ASSERT_EQUAL_STRING("13:07", buf);
}

void test_idle_decision() {
  IdleIn in{};
  in.timeout_min = 5;
  in.stay_awake_usb = true;
  in.boot_ms = 0;
  in.last_activity_ms = 0;
  in.now_ms = 10 * 60000;
  TEST_ASSERT_EQUAL(Decision::Sleep, idle_decision(in));
  in.now_ms = 5 * 60000 - 1;
  TEST_ASSERT_EQUAL(Decision::Stay, idle_decision(in));
  in.now_ms = 5 * 60000;
  TEST_ASSERT_EQUAL(Decision::Sleep, idle_decision(in));
  // 30 s boot guard, even with a tiny timeout
  in.timeout_min = 2;
  in.now_ms = 29999;
  TEST_ASSERT_EQUAL(Decision::Stay, idle_decision(in));
  // USB host guard
  in.now_ms = 10 * 60000;
  in.usb_host = true;
  TEST_ASSERT_EQUAL(Decision::Stay, idle_decision(in));
  in.stay_awake_usb = false;
  TEST_ASSERT_EQUAL(Decision::Sleep, idle_decision(in));
  // activity resets
  in.usb_host = false;
  in.last_activity_ms = in.now_ms - 1000;
  TEST_ASSERT_EQUAL(Decision::Stay, idle_decision(in));
  // wrap
  in.last_activity_ms = 0xFFFFFFFFu - 1000;
  in.now_ms = 1000;
  in.boot_ms = 0xFFFFFFFFu - 100000;
  TEST_ASSERT_EQUAL(Decision::Stay, idle_decision(in));
  // never
  in.timeout_min = 0;
  in.last_activity_ms = 0;
  in.boot_ms = 0;
  in.now_ms = 100 * 60000;
  TEST_ASSERT_EQUAL(Decision::Stay, idle_decision(in));
}

void test_battery_flat() {
  TEST_ASSERT_TRUE(battery_flat({true, 2, 3300, false}));
  TEST_ASSERT_FALSE(battery_flat({true, 3, 3300, false}));
  TEST_ASSERT_FALSE(battery_flat({false, 0, 0, false}));  // gauge silent: not "flat"
}

void test_resume_magic() {
  uint32_t s = 0;
  int32_t a = 0;
  resume_clear();
  TEST_ASSERT_FALSE(resume_load(&s, &a));
  resume_save(7, -3);
  TEST_ASSERT_TRUE(resume_load(&s, &a));
  TEST_ASSERT_EQUAL_UINT32(7, s);
  TEST_ASSERT_EQUAL_INT32(-3, a);
  resume_clear();
  TEST_ASSERT_FALSE(resume_load(&s, &a));
  Resume bad{0xDEADBEEF, 1, 1};
  TEST_ASSERT_FALSE(resume_valid(bad));
  Resume good{kResumeMagic, 1, 1};
  TEST_ASSERT_TRUE(resume_valid(good));
}

static const char* age(int64_t d) {
  static char b[32];
  format_age(2000000000, 2000000000 - d, b, sizeof b);
  return b;
}
void test_format_age_boundaries() {
  const int64_t M = 60, H = 3600, D = 86400;
  TEST_ASSERT_EQUAL_STRING("just now", age(0));
  TEST_ASSERT_EQUAL_STRING("just now", age(59));
  TEST_ASSERT_EQUAL_STRING("1 min ago", age(60));
  TEST_ASSERT_EQUAL_STRING("59 min ago", age(59 * M + 59));
  TEST_ASSERT_EQUAL_STRING("an hour ago", age(60 * M));
  TEST_ASSERT_EQUAL_STRING("an hour ago", age(2 * H - 1));
  TEST_ASSERT_EQUAL_STRING("2 hours ago", age(2 * H));
  TEST_ASSERT_EQUAL_STRING("23 hours ago", age(24 * H - 1));
  TEST_ASSERT_EQUAL_STRING("yesterday", age(24 * H));
  TEST_ASSERT_EQUAL_STRING("yesterday", age(48 * H - 1));
  TEST_ASSERT_EQUAL_STRING("2 days ago", age(48 * H));
  TEST_ASSERT_EQUAL_STRING("6 days ago", age(7 * D - 1));
  TEST_ASSERT_EQUAL_STRING("1w ago", age(7 * D));
  TEST_ASSERT_EQUAL_STRING("1w ago", age(14 * D - 1));
  TEST_ASSERT_EQUAL_STRING("2w ago", age(14 * D));
  TEST_ASSERT_EQUAL_STRING("4w ago", age(34 * D));
  TEST_ASSERT_EQUAL_STRING("4w ago", age(35 * D - 1));
  TEST_ASSERT_EQUAL_STRING("1mo ago", age(35 * D));
  TEST_ASSERT_EQUAL_STRING("2mo ago", age(60 * D));
  TEST_ASSERT_EQUAL_STRING("11mo ago", age(364 * D));
  TEST_ASSERT_EQUAL_STRING("1y ago", age(365 * D));
  TEST_ASSERT_EQUAL_STRING("1y ago", age(729 * D));
  TEST_ASSERT_EQUAL_STRING("2y ago", age(730 * D));
}
void test_format_age_unknown() {
  char b[32];
  format_age(0, 100, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("time unknown", b);
  format_age(1000, 0, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("time unknown", b);
  format_age(1000, 1000 + 301, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("time unknown", b);
  format_age(1000, 1000 + 300, b, sizeof b);  // within 5 min of skew: just now
  TEST_ASSERT_EQUAL_STRING("just now", b);
  format_age(1000, 500, b, 4);  // truncates, never overflows
  TEST_ASSERT_EQUAL_INT(3, (int)strlen(b));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_tz_before_after_change);
  RUN_TEST(test_drift);
  RUN_TEST(test_civil);
  RUN_TEST(test_rtc_unset_shows_dashes);
  RUN_TEST(test_idle_decision);
  RUN_TEST(test_battery_flat);
  RUN_TEST(test_resume_magic);
  RUN_TEST(test_format_age_boundaries);
  RUN_TEST(test_format_age_unknown);
  return UNITY_END();
}
