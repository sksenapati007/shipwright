// test_time (Phase 5, task 5G): NTP sync sets the clock and RTC and updates the drift; manual tz offset steps;
// format_clock honours clock.24h.
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unity.h>

#include "hal/clock.h"
#include "hal/host/hooks.h"
#include "hal/net.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "ui/chrome.h"

namespace H = hal::host;

constexpr int64_t T0 = 1794571200;  // 2026-11-13 12:00:00 UTC

void setUp() {
  H::reset_all();
  sys::settings::reset();
  hal::clock::set(T0);
}
void tearDown() {}

static int64_t last_sync() {
  std::string raw;
  return sys::settings::get_raw("clock.last_sync", raw) ? strtoll(raw.c_str(), nullptr, 10) : 0;
}

void test_ntp_sets_clock_and_rtc() {
  H::net_set_ntp_time(T0 + 90);
  timeutil::SyncResult r = timeutil::sync_ntp(1000);
  TEST_ASSERT_TRUE(r.ok);
  TEST_ASSERT_EQUAL_INT64(T0 + 90, hal::clock::now());  // hal::clock::set writes system clock and RTC
  TEST_ASSERT_EQUAL_INT64(-90, r.error_s);
  TEST_ASSERT_EQUAL_INT64(T0 + 90, last_sync());
  TEST_ASSERT_FALSE_MESSAGE(r.drift_updated, "first sync has no earlier reference");
}

void test_ntp_failure_changes_nothing() {
  H::net_set_ntp_time(0);
  timeutil::SyncResult r = timeutil::sync_ntp(1000);
  TEST_ASSERT_FALSE(r.ok);
  TEST_ASSERT_EQUAL_INT64(T0, hal::clock::now());
  TEST_ASSERT_EQUAL_INT64(0, last_sync());
  TEST_ASSERT_EQUAL_INT(0, sys::settings::get_int("clock.drift_ppm"));
}

void test_ntp_updates_drift_after_six_hours() {
  H::net_set_ntp_time(T0);
  TEST_ASSERT_TRUE(timeutil::sync_ntp(1000).ok);
  // One day later the clock runs 4.32 s fast: 50 ppm.
  H::advance_ms(86400u * 1000u);
  const int64_t truth = hal::clock::now() - 4;  // the clock reads 4 s ahead of this
  H::net_set_ntp_time(truth);
  timeutil::SyncResult r = timeutil::sync_ntp(1000);
  TEST_ASSERT_TRUE(r.ok);
  TEST_ASSERT_TRUE(r.drift_updated);
  TEST_ASSERT_EQUAL_INT64(4, r.error_s);
  TEST_ASSERT_INT_WITHIN(1, 46, r.drift_ppm);  // 4 s / 86400 s = 46.3 ppm
  TEST_ASSERT_EQUAL_INT(r.drift_ppm, sys::settings::get_int("clock.drift_ppm"));
  TEST_ASSERT_EQUAL_INT64(truth, last_sync());
}

void test_ntp_short_interval_keeps_drift() {
  sys::settings::set_int("clock.drift_ppm", 77);
  H::net_set_ntp_time(T0);
  TEST_ASSERT_TRUE(timeutil::sync_ntp(1000).ok);
  H::advance_ms(3600u * 1000u);
  H::net_set_ntp_time(hal::clock::now() - 2);
  timeutil::SyncResult r = timeutil::sync_ntp(1000);
  TEST_ASSERT_TRUE(r.ok);
  TEST_ASSERT_FALSE(r.drift_updated);
  TEST_ASSERT_EQUAL_INT(77, r.drift_ppm);
}

void test_manual_offset_steps_and_drops_dst() {
  TEST_ASSERT_EQUAL_INT(60, timeutil::next_manual_offset_min(0));
  TEST_ASSERT_EQUAL_INT(-12 * 60, timeutil::next_manual_offset_min(14 * 60));
  TEST_ASSERT_EQUAL_INT(-11 * 60, timeutil::next_manual_offset_min(-12 * 60));
  timeutil::Tz tz;
  tz.offset_min = 60;
  tz.next_change_unix = T0 + 1000;
  tz.next_offset_min = 120;
  timeutil::Tz m = timeutil::with_manual_offset(tz, 180);
  TEST_ASSERT_EQUAL_INT(180, m.offset_min);
  TEST_ASSERT_EQUAL_INT64(0, m.next_change_unix);
  TEST_ASSERT_EQUAL_INT64(T0 + 5000 + 180 * 60, timeutil::local_time(m, T0 + 5000));
}

void test_format_clock_12_and_24() {
  char b[16];
  ui::chrome::format_clock(b, sizeof b, 22, 5, true);
  TEST_ASSERT_EQUAL_STRING("22:05", b);
  ui::chrome::format_clock(b, sizeof b, 22, 5, false);
  TEST_ASSERT_EQUAL_STRING("10:05p", b);
  ui::chrome::format_clock(b, sizeof b, 0, 7, false);
  TEST_ASSERT_EQUAL_STRING("12:07a", b);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_ntp_sets_clock_and_rtc);
  RUN_TEST(test_ntp_failure_changes_nothing);
  RUN_TEST(test_ntp_updates_drift_after_six_hours);
  RUN_TEST(test_ntp_short_interval_keeps_drift);
  RUN_TEST(test_manual_offset_steps_and_drops_dst);
  RUN_TEST(test_format_clock_12_and_24);
  return UNITY_END();
}
