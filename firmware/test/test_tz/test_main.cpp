// test_tz (task 7H): POSIX-TZ daylight saving rules and the city table (sys/timeutil, sys/tzdb), the Time page with the
// city picker (apps/settings.cpp). DST instants are computed independently here from known UTC transition times.
// Goldens: tz_page, tz_page_city, tz_picker_all, tz_picker_current, tz_picker_keyboard, tz_picker_search, tz_picker_nomatch.
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/settings.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/host/hooks.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "sys/tzdb.h"
#include "ui/widgets.h"

namespace H = hal::host;
namespace sh = apps::shell;
using apps::Flow;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;

// ---- goldens ----
static Bytes encode_screen() {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes out(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, out.data(), out.size());
  TEST_ASSERT_TRUE(n > 0);
  out.resize(n);
  return out;
}
static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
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
  Bytes now = encode_screen();
  std::string path = std::string("test/golden/") + name + ".png";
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

static void step(int n = 1) {
  for (int i = 0; i < n; i++) {
    TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::loop_once());
    hal::power::idle(10);
  }
}
static void tap(uint8_t mask) {
  H::input_push(mask, 8);
  H::input_push(0, 5);
  step(14);
}
static void hold(uint8_t mask) {  // a long press (held=true arrives after 600 ms)
  H::input_push(mask, 80);
  H::input_push(0, 5);
  step(90);
}

constexpr int64_t T0 = 1794571200;  // 2026-11-13 12:00:00 UTC

void setUp() {
  H::reset_all();
  sys::settings::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/tz_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  mkdir((g_tmp + "/sd").c_str(), 0755);
  H::fs_set_root((g_tmp + "/sd").c_str());
  H::ota_set_dir(g_tmp.c_str());
  sh::reset();
  hal::clock::set(T0);
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
}
void tearDown() {
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---- helpers ----
static const char* rule_of(const char* city) {
  int i = tzdb::find(city);
  TEST_ASSERT_TRUE_MESSAGE(i >= 0, city);
  return tzdb::city_rule((size_t)i);
}
static int32_t off(const char* posix, int64_t utc) {
  int32_t m = 0;
  TEST_ASSERT_TRUE_MESSAGE(timeutil::posix_offset_min(posix, utc, &m), posix);
  return m;
}
// One transition: the offset one second before and at the instant.
static void transition(const char* city, int64_t at, int32_t before, int32_t after) {
  const char* r = rule_of(city);
  TEST_ASSERT_EQUAL_INT32_MESSAGE(before, off(r, at - 1), city);
  TEST_ASSERT_EQUAL_INT32_MESSAGE(after, off(r, at), city);
}

// ---- DST rules ----
void test_europe_london_2026() {
  transition("London, GB", 1774746000, 0, 60);    // 2026-03-29 01:00 UTC
  transition("London, GB", 1792890000, 60, 0);    // 2026-10-25 01:00 UTC
  TEST_ASSERT_EQUAL_INT32(0, off(rule_of("London, GB"), 1768478400));  // mid January
  TEST_ASSERT_EQUAL_INT32(60, off(rule_of("London, GB"), 1784116800)); // mid July
}
void test_america_new_york_2026() {
  transition("New York, US", 1772953200, -300, -240);  // 2026-03-08 07:00 UTC (02:00 EST)
  transition("New York, US", 1793512800, -240, -300);  // 2026-11-01 06:00 UTC (02:00 EDT)
}
void test_australia_sydney_southern_hemisphere() {
  transition("Sydney, AU", 1791043200, 600, 660);   // 2026-10-03 16:00 UTC (02:00 AEST Oct 4)
  transition("Sydney, AU", 1806768000, 660, 600);   // 2027-04-03 16:00 UTC (03:00 AEDT Apr 4)
  TEST_ASSERT_EQUAL_INT32(660, off(rule_of("Sydney, AU"), 1768478400));  // January is summer
  TEST_ASSERT_EQUAL_INT32(600, off(rule_of("Sydney, AU"), 1784116800));  // July is winter
}
void test_asia_kolkata_and_dubai_have_no_dst() {
  for (int64_t t : {1768478400LL, 1774746000LL, 1784116800LL, 1793512800LL}) {
    TEST_ASSERT_EQUAL_INT32(330, off(rule_of("Mumbai, IN"), t));
    TEST_ASSERT_EQUAL_INT32(240, off(rule_of("Dubai, AE"), t));
  }
}
void test_other_shapes() {
  // Chatham-style quarter offsets and a 45-minute zone.
  TEST_ASSERT_EQUAL_INT32(345, off(rule_of("Kathmandu, NP"), T0));
  TEST_ASSERT_EQUAL_INT32(-150, off(rule_of("St. John's, CA"), 1784116800));  // NDT -2:30 in July
  TEST_ASSERT_EQUAL_INT32(-210, off(rule_of("St. John's, CA"), 1768478400));  // NST -3:30 in January
  // Ireland: negative DST (IST is standard, GMT is the "DST" in winter).
  TEST_ASSERT_EQUAL_INT32(60, off(rule_of("Dublin, IE"), 1784116800));
  TEST_ASSERT_EQUAL_INT32(0, off(rule_of("Dublin, IE"), 1768478400));
  // Greenland: negative transition time.
  TEST_ASSERT_EQUAL_INT32(-120, off(rule_of("Nuuk, GL"), 1768478400));
  // Explicit rule strings: Julian day and zero-based day forms, default DST offset and default 02:00 time.
  TEST_ASSERT_EQUAL_INT32(-420, off("MST7MDT,J60,J305", 1768478400));  // before J60 (Mar 1) in the year
  TEST_ASSERT_EQUAL_INT32(-360, off("MST7MDT,J60,J305", 1784116800));
  TEST_ASSERT_EQUAL_INT32(-360, off("MST7MDT,59,304", 1784116800));
  TEST_ASSERT_EQUAL_INT32(-240, off("EST5EDT", 1784116800));  // default US rule
  TEST_ASSERT_EQUAL_INT32(-300, off("EST5EDT", 1768478400));
}
void test_every_table_rule_parses_and_is_plausible() {
  TEST_ASSERT_TRUE(tzdb::kCityCount >= 250 && tzdb::kCityCount <= tzdb::kCityMax);
  TEST_ASSERT_TRUE(tzdb::kRuleCount <= 130);
  for (unsigned r = 0; r < tzdb::kRuleCount; r++) {
    TEST_ASSERT_TRUE_MESSAGE(strlen(tzdb::kRules[r]) < timeutil::kPosixCap, tzdb::kRules[r]);
    for (int64_t t = T0; t < T0 + 366 * 86400LL; t += 7 * 86400) {
      int32_t m = 0;
      TEST_ASSERT_TRUE_MESSAGE(timeutil::posix_offset_min(tzdb::kRules[r], t, &m), tzdb::kRules[r]);
      TEST_ASSERT_TRUE_MESSAGE(m >= -720 && m <= 840, tzdb::kRules[r]);
    }
  }
  for (unsigned c = 0; c < tzdb::kCityCount; c++) TEST_ASSERT_TRUE(strlen(tzdb::kCities[c].name) < timeutil::kCityCap);
}
void test_bad_posix_strings_are_rejected() {
  int32_t m = 99;
  for (const char* bad : {"", "X", "UTC", "<+05", "EST5EDT,M13.1.0,M11.1.0", "EST5EDT,M3.9.0,M11.1.0", "EST5EDT,M3.2.0", "EST5x"}) {
    TEST_ASSERT_FALSE_MESSAGE(timeutil::posix_offset_min(bad, T0, &m), bad);
  }
  TEST_ASSERT_EQUAL_INT32(99, m);
}

// ---- Tz integration ----
void test_tz_with_posix_follows_dst_and_falls_back_to_the_offset() {
  timeutil::Tz tz = timeutil::with_posix(timeutil::Tz(), rule_of("London, GB"), "London, GB", T0);
  TEST_ASSERT_EQUAL_INT32(0, tz.offset_min);
  TEST_ASSERT_EQUAL_INT32(60, timeutil::tz_offset_min(tz, 1784116800));
  TEST_ASSERT_EQUAL_INT64(1784116800 + 3600, timeutil::local_time(tz, 1784116800));
  // A manual offset drops the rule and the city.
  timeutil::Tz m = timeutil::with_manual_offset(tz, 120);
  TEST_ASSERT_EQUAL_STRING("", m.posix);
  TEST_ASSERT_EQUAL_STRING("", m.city);
  TEST_ASSERT_EQUAL_INT32(120, timeutil::tz_offset_min(m, 1768478400));
  // A rule that does not parse falls back to the stored offsets.
  timeutil::Tz bad;
  bad.offset_min = 90;
  strcpy(bad.posix, "garbage");
  TEST_ASSERT_EQUAL_INT32(90, timeutil::tz_offset_min(bad, T0));
}
void test_store_and_load_roundtrip_and_old_format() {
  timeutil::Tz tz = timeutil::with_posix(timeutil::Tz(), rule_of("Sydney, AU"), "Sydney, AU", T0);
  sh::store_tz(tz);
  const timeutil::Tz back = sh::load_tz();
  TEST_ASSERT_EQUAL_STRING(tz.posix, back.posix);
  TEST_ASSERT_EQUAL_STRING("Sydney, AU", back.city);
  TEST_ASSERT_EQUAL_INT32(660, back.offset_min);
  // Harbor's TIME sync writes the three-field object: no rule, offsets only.
  sys::settings::set_raw("tz", "{\"offset_min\":60,\"next_change_unix\":1900000000,\"next_offset_min\":120}");
  const timeutil::Tz old = sh::load_tz();
  TEST_ASSERT_EQUAL_STRING("", old.posix);
  TEST_ASSERT_EQUAL_INT32(60, timeutil::tz_offset_min(old, 1800000000));
  TEST_ASSERT_EQUAL_INT32(120, timeutil::tz_offset_min(old, 1900000000));
}

// ---- search ----
void test_search() {
  uint16_t r[16];
  size_t n = tzdb::search("lon", r, 16);
  TEST_ASSERT_TRUE(n >= 1);
  TEST_ASSERT_EQUAL_STRING("London, GB", tzdb::city_name(r[0]));  // prefix matches first
  n = tzdb::search("YORK", r, 16);
  TEST_ASSERT_TRUE(n >= 1);
  TEST_ASSERT_EQUAL_STRING("New York, US", tzdb::city_name(r[0]));  // case-insensitive
  n = tzdb::search("san fr", r, 16);  // every word must match
  TEST_ASSERT_EQUAL(1, (int)n);
  TEST_ASSERT_EQUAL_STRING("San Francisco, US", tzdb::city_name(r[0]));
  TEST_ASSERT_EQUAL(0, (int)tzdb::search("zzzz", r, 16));
  TEST_ASSERT_EQUAL((int)tzdb::kCityCount, (int)tzdb::search("", nullptr, 0));  // count only
  r[3] = 0xFFFF;
  TEST_ASSERT_EQUAL((int)tzdb::kCityCount, (int)tzdb::search("", r, 3));        // the count is the full match count
  TEST_ASSERT_EQUAL_UINT16(0xFFFF, r[3]);                                       // but only `cap` entries are written
  TEST_ASSERT_EQUAL(-1, tzdb::find("Atlantis, XX"));
}

// ---- Time page and picker ----
static void open_time_page(void (*after_boot)() = nullptr) {
  sh::boot();
  step(3);
  if (after_boot) after_boot();  // boot loads the settings, so seed them here
  sh::push(&sh::settings_screen);
  step(3);
  tap(hal::input::Ok);  // Time is the first Settings row
}
// Keys go straight to the screen on top (the debounce path is covered by test_keys); the shell then redraws.
static void press(input::Key k, bool held = false) { sh::stack().top()->key(k, held); }
// The shell's keyboard starts fresh each time it opens, so a shadow keyboard fed the same presses always knows where the
// focus is: each character is reached by the first (Next rows, Right columns) path that types it from there.
static ui::Keyboard g_shadow;
static void shadow_open() { g_shadow.open("", "", 31, false); }
static void press_both(input::Key k) {
  press(k);
  g_shadow.key(k);
}
static void type_text(const char* text) {
  shadow_open();
  for (const char* c = text; *c; c++) {
    const std::string want = std::string(g_shadow.text()) + *c;
    bool found = false;
    for (int dr = 0; dr < 8 && !found; dr++) {
      for (int dc = 0; dc < 16 && !found; dc++) {
        ui::Keyboard t = g_shadow;
        for (int i = 0; i < dr; i++) t.key(input::Key::Next);
        for (int i = 0; i < dc; i++) t.key(input::Key::Right);
        t.key(input::Key::Ok);
        if (want != t.text()) continue;
        for (int i = 0; i < dr; i++) press_both(input::Key::Next);
        for (int i = 0; i < dc; i++) press_both(input::Key::Right);
        press_both(input::Key::Ok);
        found = true;
      }
    }
    TEST_ASSERT_TRUE_MESSAGE(found, "key not found on the keyboard");
  }
}
static void submit_text() {
  for (int dr = 0; dr < 8; dr++) {
    for (int dc = 0; dc < 16; dc++) {
      ui::Keyboard t = g_shadow;
      for (int i = 0; i < dr; i++) t.key(input::Key::Next);
      for (int i = 0; i < dc; i++) t.key(input::Key::Right);
      if (t.key(input::Key::Ok) != ui::Keyboard::Result::Submit) continue;
      for (int i = 0; i < dr; i++) press_both(input::Key::Next);
      for (int i = 0; i < dc; i++) press_both(input::Key::Right);
      press_both(input::Key::Ok);
      step(3);
      return;
    }
  }
  TEST_FAIL_MESSAGE("no OK key on the keyboard");
}
static void search_for(const char* q) {
  tap(hal::input::Ok);  // Search row opens the keyboard
  type_text(q);
  submit_text();
}

void test_time_page_and_picker_goldens() {
  open_time_page();
  check_golden("tz_page");
  tap(hal::input::Ok);  // Time zone row: opens the picker
  check_golden("tz_picker_all");
  tap(hal::input::Ok);  // Search row: keyboard
  check_golden("tz_picker_keyboard");
  tap(hal::input::Back);  // cancel back to the list
  check_golden("tz_picker_all");
}

void test_pick_city_by_search_stores_the_rule_and_the_page_shows_it() {
  open_time_page();
  tap(hal::input::Ok);
  search_for("sydney");
  check_golden("tz_picker_search");
  tap(hal::input::Ok);  // a search leaves the selection on the first match: pick Sydney
  const timeutil::Tz tz = sh::load_tz();
  TEST_ASSERT_EQUAL_STRING("Sydney, AU", tz.city);
  TEST_ASSERT_EQUAL_STRING(rule_of("Sydney, AU"), tz.posix);
  TEST_ASSERT_EQUAL_INT32(660, tz.offset_min);  // 2026-11-13 is AEDT
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());  // saved to the card
  TEST_ASSERT_EQUAL_STRING("Sydney, AU", sh::load_tz().city);
  check_golden("tz_page_city");
}
void test_search_without_match_and_manual_offset_fallback() {
  open_time_page();
  tap(hal::input::Ok);
  search_for("zzz");
  check_golden("tz_picker_nomatch");
  tap(hal::input::Next);  // Manual offset row
  tap(hal::input::Ok);    // 0 -> +1 h, drops any city
  const timeutil::Tz tz = sh::load_tz();
  TEST_ASSERT_EQUAL_INT32(60, tz.offset_min);
  TEST_ASSERT_EQUAL_STRING("", tz.posix);
  TEST_ASSERT_EQUAL_STRING("", tz.city);
}
void test_week_start_and_weather_units_rows() {
  open_time_page();
  for (int i = 0; i < 3; i++) tap(hal::input::Next);  // Week starts on
  TEST_ASSERT_EQUAL_INT32(0, sys::settings::get_int("cal.week_start"));
  tap(hal::input::Ok);
  TEST_ASSERT_EQUAL_INT32(1, sys::settings::get_int("cal.week_start"));
  tap(hal::input::Ok);
  TEST_ASSERT_EQUAL_INT32(6, sys::settings::get_int("cal.week_start"));
  tap(hal::input::Ok);
  TEST_ASSERT_EQUAL_INT32(0, sys::settings::get_int("cal.week_start"));
  tap(hal::input::Next);  // Weather units
  tap(hal::input::Ok);
  char u[8];
  sys::settings::get_str("weather.units", u, sizeof u);
  TEST_ASSERT_EQUAL_STRING("us", u);
  tap(hal::input::Ok);
  sys::settings::get_str("weather.units", u, sizeof u);
  TEST_ASSERT_EQUAL_STRING("metric", u);
}
void test_picker_preselects_the_current_city() {
  open_time_page([] { sh::store_tz(timeutil::with_posix(timeutil::Tz(), rule_of("Tokyo, JP"), "Tokyo, JP", T0)); });
  tap(hal::input::Ok);
  check_golden("tz_picker_current");
  tap(hal::input::Back);  // leaving without a pick keeps the city
  TEST_ASSERT_EQUAL_STRING("Tokyo, JP", sh::load_tz().city);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_europe_london_2026);
  RUN_TEST(test_america_new_york_2026);
  RUN_TEST(test_australia_sydney_southern_hemisphere);
  RUN_TEST(test_asia_kolkata_and_dubai_have_no_dst);
  RUN_TEST(test_other_shapes);
  RUN_TEST(test_every_table_rule_parses_and_is_plausible);
  RUN_TEST(test_bad_posix_strings_are_rejected);
  RUN_TEST(test_tz_with_posix_follows_dst_and_falls_back_to_the_offset);
  RUN_TEST(test_store_and_load_roundtrip_and_old_format);
  RUN_TEST(test_search);
  RUN_TEST(test_time_page_and_picker_goldens);
  RUN_TEST(test_pick_city_by_search_stores_the_rule_and_the_page_shows_it);
  RUN_TEST(test_search_without_match_and_manual_offset_fallback);
  RUN_TEST(test_week_start_and_weather_units_rows);
  RUN_TEST(test_picker_preselects_the_current_city);
  return UNITY_END();
}
