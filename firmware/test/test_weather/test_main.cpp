// test_weather (Phase 7, task 7C): Open-Meteo forecast JSON to weather.json, the WMO code table, the 12 h stale banner,
// metric / US, city search to place.json, a Harbor-pushed file read with Wi-Fi off, JSON parsing under a perf::Boost,
// and the Weather screen (goldens: weather_6day.png, weather_scrolled.png, weather_stale.png, weather_us.png,
// weather_none.png, weather_busy.png).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/shell.h"
#include "gfx/icons.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "net/openmeteo.h"
#include "sys/perf.h"
#include "sys/radio.h"
#include "sys/settings.h"

namespace apps::shell {
extern const ui::Screen weather_screen;
bool weather_loaded();
int weather_top();
int weather_visible();
bool weather_busy();
bool weather_stale();
const char* weather_message();
void weather_reset();
}  // namespace apps::shell

namespace sh = apps::shell;
namespace om = net::openmeteo;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const int64_t T0 = 1794560400;  // 2026-11-13 09:00 UTC
static std::string g_tmp;
#define NEAR(want, got) TEST_ASSERT_TRUE_MESSAGE(fabs((double)(want) - (double)(got)) < 0.005, #got " is not near " #want)

// ---------------------------------------------------------------- helpers
static void mkdirs_for(const std::string& full) {
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
}
static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  mkdirs_for(full);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static bool get(const std::string& rel, std::string& out) {
  FILE* f = fopen((g_tmp + rel).c_str(), "rb");
  if (!f) return false;
  char b[4096];
  size_t n;
  out.clear();
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  fclose(f);
  return true;
}
static bool exists(const std::string& rel) {
  struct stat st;
  return stat((g_tmp + rel).c_str(), &st) == 0;
}

struct Fx {
  std::string url, body;
  int status;
};
static std::vector<Fx> g_fx;
static void fx_add(const std::string& url, const std::string& body, int status = 200) {
  for (auto& f : g_fx)
    if (f.url == url) {
      f.body = body;
      f.status = status;
      return;
    }
  g_fx.push_back({url, body, status});
}
static void fx_flush() {
  std::string js = "{";
  for (size_t i = 0; i < g_fx.size(); i++) {
    char name[32];
    snprintf(name, sizeof name, "/fx/f%zu.bin", i);
    put(name, g_fx[i].body);
    char buf[64];
    snprintf(buf, sizeof buf, "\"status\":%d,\"file\":\"f%zu.bin\"", g_fx[i].status, i);
    js += (i ? "," : "") + std::string("\"") + g_fx[i].url + "\":{" + buf + "}";
  }
  js += "}";
  put("/fx/fixtures.json", js);
  TEST_ASSERT_TRUE(hal::host::net_load_fixtures((g_tmp + "/fx/fixtures.json").c_str()));
}
static void join_wifi() {
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
}

static om::Place lisbon() {
  om::Place p;
  snprintf(p.name, sizeof p.name, "Lisbon");
  p.lat = 38.7167;
  p.lon = -9.1333;
  snprintf(p.q, sizeof p.q, "Lisbon");
  return p;
}

// What Open-Meteo answers (metric): six days, one null rain probability.
static const char* kForecast =
    "{\"latitude\":38.72,\"longitude\":-9.14,\"timezone\":\"Europe/Lisbon\","
    "\"current_units\":{\"temperature_2m\":\"\xC2\xB0\x43\"},"
    "\"current\":{\"time\":\"2026-11-13T09:00\",\"interval\":900,\"temperature_2m\":18.2,\"weather_code\":3},"
    "\"daily\":{\"time\":[\"2026-11-13\",\"2026-11-14\",\"2026-11-15\",\"2026-11-16\",\"2026-11-17\",\"2026-11-18\"],"
    "\"weather_code\":[61,63,0,2,71,95],"
    "\"temperature_2m_max\":[18.6,17.2,20.4,19.5,2.9,15.1],"
    "\"temperature_2m_min\":[12.2,11.8,10.6,9.9,-3.4,8.5],"
    "\"precipitation_probability_max\":[70,90,0,10,null,60],"
    "\"wind_speed_10m_max\":[22.4,31.0,12.7,9.2,18.8,40.1]}}";

static const char* kSearchLisbon =
    "{\"results\":[{\"id\":2267057,\"name\":\"Lisbon\",\"latitude\":38.71667,\"longitude\":-9.13333,"
    "\"country\":\"Portugal\",\"country_code\":\"PT\",\"admin1\":\"Lisbon\"}],\"generationtime_ms\":0.6}";

static om::Weather sample(int64_t fetched = T0) {
  om::Weather w;
  TEST_ASSERT_TRUE(om::parse_forecast(kForecast, strlen(kForecast), lisbon(), false, fetched, w));
  return w;
}

void setUp() {
  hal::host::reset_all();
  sys::radio::reset();
  sys::settings::reset();
  sys::perf::reset();
  sh::weather_reset();
  sh::reset();
  g_fx.clear();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/weather_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  hal::host::clock_set_rtc_ok(true);
  hal::clock::set(T0);
}
void tearDown() {
  sh::weather_reset();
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

static void press(Key k) { sh::weather_screen.key(k, false); }
static void settle() {  // draw the busy frame, then let the job run
  sh::weather_screen.draw();
  sh::weather_screen.tick();
}
static void open_screen() {
  sh::push(&sh::home_screen);
  sh::push(&sh::weather_screen);
}

// ---------------------------------------------------------------- parsing and files
void test_forecast_to_weather_json() {
  const om::Weather w = sample();
  TEST_ASSERT_EQUAL(6, w.n);
  TEST_ASSERT_EQUAL_STRING("2026-11-13", w.days[0].d);
  TEST_ASSERT_EQUAL(61, w.days[0].code);
  TEST_ASSERT_EQUAL(19, w.days[0].hi);   // 18.6 rounds
  TEST_ASSERT_EQUAL(12, w.days[0].lo);
  TEST_ASSERT_EQUAL(70, w.days[0].pop);
  TEST_ASSERT_EQUAL(22, w.days[0].wind);
  TEST_ASSERT_EQUAL(3, w.days[4].hi);
  TEST_ASSERT_EQUAL(-3, w.days[4].lo);
  TEST_ASSERT_EQUAL(0, w.days[4].pop);   // null probability
  TEST_ASSERT_EQUAL(95, w.days[5].code);
  NEAR(18.2, w.t);
  TEST_ASSERT_EQUAL(3, w.now_code);
  TEST_ASSERT_FALSE(w.us);

  TEST_ASSERT_TRUE(om::save_weather(w));
  std::string raw;
  TEST_ASSERT_TRUE(get("/data/weather.json", raw));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "\"v\":1,\"place\":\"Lisbon\""));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "\"units\":\"metric\""));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "\"now\":{\"t\":18.2,\"code\":3}"));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "{\"d\":\"2026-11-13\",\"code\":61,\"hi\":19,\"lo\":12,\"pop\":70,\"wind\":22}"));
  om::Weather back;
  TEST_ASSERT_TRUE(om::load_weather(back));
  TEST_ASSERT_EQUAL(6, back.n);
  TEST_ASSERT_EQUAL_STRING("Lisbon", back.place.name);
  TEST_ASSERT_EQUAL_INT64(T0, back.fetched);
  TEST_ASSERT_EQUAL(-3, back.days[4].lo);
  TEST_ASSERT_EQUAL(om::weather_json(w).size(), om::weather_json(back).size());
}

void test_bad_documents_refused() {
  om::Weather w;
  const om::Place p = lisbon();
  TEST_ASSERT_FALSE(om::parse_forecast("", 0, p, false, T0, w));
  TEST_ASSERT_FALSE(om::parse_forecast("{\"daily\":{}}", 12, p, false, T0, w));
  TEST_ASSERT_FALSE(om::parse_forecast("not json", 8, p, false, T0, w));
  const char* nodate = "{\"daily\":{\"time\":[\"soon\"],\"temperature_2m_max\":[1],\"temperature_2m_min\":[0]}}";
  TEST_ASSERT_FALSE(om::parse_forecast(nodate, strlen(nodate), p, false, T0, w));
  const char* wrongv = "{\"v\":2,\"days\":[{\"d\":\"2026-11-13\",\"hi\":1,\"lo\":0}]}";
  TEST_ASSERT_FALSE(om::parse_weather_json(wrongv, strlen(wrongv), w));
  put("/data/weather.json", "{\"v\":1,\"days\":[");  // truncated
  TEST_ASSERT_FALSE(om::load_weather(w));
}

void test_wmo_table() {
  struct C {
    int code;
    const char* label;
    const char* icon;
  };
  const C table[] = {
      {0, "Clear sky", "sun"},        {1, "Mainly clear", "cloud-sun"}, {2, "Partly cloudy", "cloud-sun"},
      {3, "Overcast", "cloud"},       {45, "Fog", "fog"},               {48, "Rime fog", "fog"},
      {51, "Light drizzle", "rain"},  {55, "Heavy drizzle", "rain"},    {61, "Light rain", "rain"},
      {63, "Rain", "rain"},           {65, "Heavy rain", "rain"},       {66, "Freezing rain", "rain"},
      {71, "Light snow", "snow"},     {75, "Heavy snow", "snow"},       {77, "Snow grains", "snow"},
      {80, "Light showers", "rain"},  {82, "Heavy showers", "rain"},    {85, "Snow showers", "snow"},
      {95, "Thunderstorm", "thunder"}, {96, "Thunderstorm, hail", "thunder"}, {99, "Severe thunderstorm", "thunder"},
  };
  for (const C& c : table) {
    TEST_ASSERT_EQUAL_STRING(c.label, om::wmo_label(c.code));
    TEST_ASSERT_EQUAL_STRING(c.icon, om::wmo_icon(c.code));
    TEST_ASSERT_NOT_NULL(gfx::icon(om::wmo_icon(c.code)));  // every icon exists in the set
  }
  TEST_ASSERT_EQUAL_STRING("Unknown", om::wmo_label(42));
  TEST_ASSERT_EQUAL_STRING("Unknown", om::wmo_label(-1));
  TEST_ASSERT_NOT_NULL(gfx::icon(om::wmo_icon(42)));  // the fallback exists too
}

void test_stale_after_12_hours() {
  om::Weather w = sample();
  TEST_ASSERT_FALSE(om::stale(w, T0 + 11 * 3600 + 59 * 60));
  TEST_ASSERT_FALSE(om::stale(w, T0 + 12 * 3600));
  TEST_ASSERT_TRUE(om::stale(w, T0 + 12 * 3600 + 1));
  TEST_ASSERT_FALSE(om::stale(w, 0));  // clock unset: unknown, not stale
  w.fetched = 0;
  TEST_ASSERT_FALSE(om::stale(w, T0 + 90000));
}

void test_metric_and_us() {
  const om::Place p = lisbon();
  TEST_ASSERT_NULL(strstr(om::forecast_url(p, false).c_str(), "fahrenheit"));
  TEST_ASSERT_NOT_NULL(strstr(om::forecast_url(p, true).c_str(), "temperature_unit=fahrenheit&wind_speed_unit=mph"));
  TEST_ASSERT_NOT_NULL(strstr(om::forecast_url(p, false).c_str(), "latitude=38.7167&longitude=-9.1333"));
  TEST_ASSERT_NULL(strstr(om::forecast_url(p, false).c_str(), "apikey"));  // no key
  const om::Weather m = sample();
  const om::Weather us = om::convert(m, true);
  TEST_ASSERT_TRUE(us.us);
  NEAR(64.76, us.t);
  TEST_ASSERT_EQUAL(66, us.days[0].hi);   // 19 C
  TEST_ASSERT_EQUAL(54, us.days[0].lo);   // 12 C
  TEST_ASSERT_EQUAL(14, us.days[0].wind); // 22 km/h
  TEST_ASSERT_EQUAL(27, us.days[4].lo);   // -3 C = 26.6 F
  const om::Weather back = om::convert(us, false);
  TEST_ASSERT_EQUAL(19, back.days[0].hi);
  TEST_ASSERT_EQUAL(12, back.days[0].lo);
  TEST_ASSERT_INT_WITHIN(1, 22, back.days[0].wind);  // mph rounding is lossy
  TEST_ASSERT_EQUAL(-3, back.days[4].lo);
  // A fetch made for US units is stored as such.
  om::Weather w;
  TEST_ASSERT_TRUE(om::parse_forecast(kForecast, strlen(kForecast), p, true, T0, w));
  TEST_ASSERT_TRUE(w.us);
  std::string j = om::weather_json(w);
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"units\":\"us\""));
}

void test_json_parsing_under_boost() {
  TEST_ASSERT_EQUAL(0, (int)sys::perf::boosts_started());
  sample();
  TEST_ASSERT_EQUAL(1, (int)sys::perf::boosts_started());
  TEST_ASSERT_EQUAL(0, sys::perf::depth());  // released again
  om::Place p;
  TEST_ASSERT_TRUE(om::parse_search(kSearchLisbon, strlen(kSearchLisbon), p));
  TEST_ASSERT_EQUAL(2, (int)sys::perf::boosts_started());
  om::Weather w;
  const std::string j = om::weather_json(sample());
  sys::perf::reset();
  TEST_ASSERT_TRUE(om::parse_weather_json(j.data(), j.size(), w));
  TEST_ASSERT_EQUAL(1, (int)sys::perf::boosts_started());
  TEST_ASSERT_TRUE(om::parse_place_json("{\"name\":\"X\",\"lat\":1,\"lon\":2}", 28, p));
  TEST_ASSERT_EQUAL(2, (int)sys::perf::boosts_started());
}

// ---------------------------------------------------------------- network
void test_city_search_writes_place_json() {
  fx_add(om::search_url("Lisbon"), kSearchLisbon);
  fx_add(om::search_url("Nowhereville"), "{\"generationtime_ms\":0.3}");
  fx_add(om::search_url("Garbled"), "<html>");
  fx_flush();
  join_wifi();
  om::Place p;
  int st = 0;
  TEST_ASSERT_EQUAL(om::Err::Ok, om::search_city("Lisbon", p, &st));
  TEST_ASSERT_EQUAL(200, st);
  TEST_ASSERT_EQUAL_STRING("Lisbon", p.name);
  NEAR(38.71667, p.lat);
  std::string raw;
  TEST_ASSERT_TRUE(get("/data/place.json", raw));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "\"name\":\"Lisbon\""));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "\"q\":\"Lisbon\""));
  om::Place back;
  TEST_ASSERT_TRUE(om::load_place(back));
  NEAR(-9.1333, back.lon);
  // misses and garbage leave place.json alone
  TEST_ASSERT_EQUAL(om::Err::NotFound, om::search_city("Nowhereville", p));
  TEST_ASSERT_EQUAL(om::Err::BadJson, om::search_city("Garbled", p));
  TEST_ASSERT_EQUAL(om::Err::NotFound, om::search_city("", p));
  TEST_ASSERT_EQUAL(om::Err::Offline, om::search_city("Unknown Town", p));
  TEST_ASSERT_TRUE(get("/data/place.json", raw));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "Lisbon"));
  // spaces and non-ASCII are percent-encoded
  TEST_ASSERT_NOT_NULL(strstr(om::search_url("S\xC3\xA3o Paulo").c_str(), "name=S%C3%A3o%20Paulo&"));
}

void test_refresh_writes_weather_json_and_handles_errors() {
  const om::Place p = lisbon();
  fx_add(om::forecast_url(p, false), kForecast);
  fx_flush();
  join_wifi();
  om::Weather w;
  int st = 0;
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w, &st));
  TEST_ASSERT_EQUAL(6, w.n);
  TEST_ASSERT_EQUAL_INT64(T0, w.fetched);
  TEST_ASSERT_TRUE(exists("/data/weather.json"));
  // 500 and garbage keep the saved file
  fx_add(om::forecast_url(p, false), "oops", 500);
  fx_flush();
  TEST_ASSERT_EQUAL(om::Err::Http, om::refresh(p, false, w, &st));
  TEST_ASSERT_EQUAL(500, st);
  fx_add(om::forecast_url(p, false), "{\"daily\":3}");
  fx_flush();
  TEST_ASSERT_EQUAL(om::Err::BadJson, om::refresh(p, false, w));
  om::Weather kept;
  TEST_ASSERT_TRUE(om::load_weather(kept));
  TEST_ASSERT_EQUAL(6, kept.n);
  TEST_ASSERT_EQUAL(om::Err::Offline, om::refresh(p, true, w));  // US url not served
  // a response over the cap is refused
  fx_add(om::forecast_url(p, false), std::string(om::kMaxDoc + 10, ' '));
  fx_flush();
  TEST_ASSERT_EQUAL(om::Err::TooLarge, om::refresh(p, false, w));
}

// ---------------------------------------------------------------- screen
void test_screen_six_day_golden_and_scrolling() {
  TEST_ASSERT_TRUE(om::save_weather(sample(T0 - 5 * 60)));
  open_screen();
  TEST_ASSERT_TRUE(sh::weather_loaded());
  TEST_ASSERT_EQUAL(0, sh::weather_top());
  TEST_ASSERT_EQUAL(4, sh::weather_visible());
  TEST_ASSERT_FALSE(sh::weather_stale());
  sh::weather_screen.draw();
  check_golden("weather_6day");
  press(Key::Left);
  TEST_ASSERT_EQUAL(0, sh::weather_top());  // clamped
  press(Key::Right);
  press(Key::Next);
  press(Key::Right);
  TEST_ASSERT_EQUAL(2, sh::weather_top());  // days 3-6
  TEST_ASSERT_EQUAL(4, sh::weather_visible());
  sh::weather_screen.draw();
  check_golden("weather_scrolled");
  press(Key::Prev);
  TEST_ASSERT_EQUAL(1, sh::weather_top());
  press(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_screen_stale_banner_golden() {
  TEST_ASSERT_TRUE(om::save_weather(sample(T0 - 14 * 3600)));
  open_screen();
  TEST_ASSERT_TRUE(sh::weather_stale());
  sh::weather_screen.draw();
  check_golden("weather_stale");
}

void test_screen_us_units_golden() {
  TEST_ASSERT_TRUE(om::save_weather(sample(T0 - 90)));  // stored metric
  sys::settings::set_str("weather.units", "us");
  open_screen();
  sh::weather_screen.draw();
  check_golden("weather_us");
}

void test_screen_works_from_pushed_file_with_wifi_off() {
  // What Harbor writes: its own place name, fetched time and units.
  put("/data/weather.json",
      "{\"v\":1,\"place\":\"Reykjav\xC3\xADk\",\"lat\":64.15,\"lon\":-21.94,\"fetched\":1794559400,\"units\":\"metric\","
      "\"now\":{\"t\":-1.5,\"code\":71},\"days\":[{\"d\":\"2026-11-13\",\"code\":71,\"hi\":0,\"lo\":-4,\"pop\":80,\"wind\":35},"
      "{\"d\":\"2026-11-14\",\"code\":3,\"hi\":2,\"lo\":-2,\"pop\":10,\"wind\":20}]}");
  hal::net::wifi_off();
  hal::host::net_set_wifi_on_ok(false);  // the radio could not start even if asked
  open_screen();
  TEST_ASSERT_TRUE(sh::weather_loaded());
  TEST_ASSERT_EQUAL(2, sh::weather_visible());  // fewer than four days is fine
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
  sh::weather_screen.draw();
  press(Key::Right);
  TEST_ASSERT_EQUAL(0, sh::weather_top());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
  // Refresh with no radio: a message, the pushed data stays on screen
  press(Key::Ok);
  settle();
  TEST_ASSERT_TRUE(sh::weather_loaded());
  TEST_ASSERT_NOT_EQUAL(0, (int)strlen(sh::weather_message()));
}

void test_screen_no_forecast_and_no_place() {
  open_screen();
  TEST_ASSERT_FALSE(sh::weather_loaded());
  sh::weather_screen.draw();
  check_golden("weather_none");
  press(Key::Ok);  // no place, no city
  sh::weather_screen.draw();
  check_golden("weather_busy");
  sh::weather_screen.tick();
  TEST_ASSERT_FALSE(sh::weather_busy());
  TEST_ASSERT_EQUAL_STRING("No place set. Choose one in Harbor.", sh::weather_message());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_screen_refresh_by_city_search_then_forecast() {
  sys::settings::set_str("weather.city", "Lisbon");
  fx_add(om::search_url("Lisbon"), kSearchLisbon);
  om::Place p;
  TEST_ASSERT_TRUE(om::parse_search(kSearchLisbon, strlen(kSearchLisbon), p));
  fx_add(om::forecast_url(p, false), kForecast);
  fx_flush();
  join_wifi();
  open_screen();
  press(Key::Ok);
  TEST_ASSERT_TRUE(sh::weather_busy());
  settle();
  TEST_ASSERT_FALSE(sh::weather_busy());
  TEST_ASSERT_EQUAL_STRING("", sh::weather_message());
  TEST_ASSERT_TRUE(sh::weather_loaded());
  TEST_ASSERT_TRUE(exists("/data/place.json"));
  TEST_ASSERT_TRUE(exists("/data/weather.json"));
  TEST_ASSERT_EQUAL(3, (int)hal::host::net_calls().size());  // search, forecast, air quality (unserved here: optional)
  // Second refresh: the place matches the city, so only the forecast is fetched
  press(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL(5, (int)hal::host::net_calls().size());  // + forecast, air quality
}

void test_screen_refresh_error_keeps_saved_forecast() {
  TEST_ASSERT_TRUE(om::save_weather(sample(T0 - 3600)));
  TEST_ASSERT_TRUE(om::save_place(lisbon()));
  join_wifi();  // nothing is served: offline
  fx_flush();
  open_screen();
  press(Key::Ok);
  settle();
  TEST_ASSERT_TRUE(sh::weather_loaded());
  TEST_ASSERT_EQUAL_STRING("Could not reach the weather service (saved)", sh::weather_message());
  om::Weather w;
  TEST_ASSERT_TRUE(om::load_weather(w));
  TEST_ASSERT_EQUAL_INT64(T0 - 3600, w.fetched);
}

void test_screen_no_card() {
  hal::fs::unmount();
  open_screen();
  TEST_ASSERT_FALSE(sh::weather_loaded());
  sh::weather_screen.draw();
  press(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL_STRING("Insert a card to save the forecast", sh::weather_message());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_forecast_to_weather_json);
  RUN_TEST(test_bad_documents_refused);
  RUN_TEST(test_wmo_table);
  RUN_TEST(test_stale_after_12_hours);
  RUN_TEST(test_metric_and_us);
  RUN_TEST(test_json_parsing_under_boost);
  RUN_TEST(test_city_search_writes_place_json);
  RUN_TEST(test_refresh_writes_weather_json_and_handles_errors);
  RUN_TEST(test_screen_six_day_golden_and_scrolling);
  RUN_TEST(test_screen_stale_banner_golden);
  RUN_TEST(test_screen_us_units_golden);
  RUN_TEST(test_screen_works_from_pushed_file_with_wifi_off);
  RUN_TEST(test_screen_no_forecast_and_no_place);
  RUN_TEST(test_screen_refresh_by_city_search_then_forecast);
  RUN_TEST(test_screen_refresh_error_keeps_saved_forecast);
  RUN_TEST(test_screen_no_card);
  return UNITY_END();
}
