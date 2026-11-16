// test_weather (Phase 7, task 7C): Open-Meteo forecast JSON to weather.json, the WMO code table, the 12 h stale banner,
// metric / US, city search to place.json, a Harbor-pushed file read with Wi-Fi off, JSON parsing under a perf::Boost,
// the Phase 9.7 city list (defaults, add / remove / limit / move, per-city caches, old-card migration), the moon phase
// (known full / new moons), multi-result city search, paging and the Cities menu, and the Weather screen (goldens: weather_6day.png, weather_scrolled.png, weather_stale.png, weather_us.png,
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
#include "net/cities.h"
#include "net/openmeteo.h"
#include "sys/moon.h"
#include "sys/perf.h"
#include "ui/widgets.h"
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
int weather_city_index();
int weather_city_count();
int weather_phase();
int weather_hits();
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
void test_city_search_saves_nothing() {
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
  TEST_ASSERT_EQUAL_STRING("Lisbon", p.q);
  NEAR(38.71667, p.lat);
  // the search itself writes no file; the caller decides
  TEST_ASSERT_FALSE(exists("/data/place.json"));
  TEST_ASSERT_FALSE(exists("/data/cities.json"));
  TEST_ASSERT_EQUAL(om::Err::NotFound, om::search_city("Nowhereville", p));
  TEST_ASSERT_EQUAL(om::Err::BadJson, om::search_city("Garbled", p));
  TEST_ASSERT_EQUAL(om::Err::NotFound, om::search_city("", p));
  TEST_ASSERT_EQUAL(om::Err::Offline, om::search_city("Unknown Town", p));
// spaces and non-ASCII are percent-encoded
  TEST_ASSERT_NOT_NULL(strstr(om::search_url("S\xC3\xA3o Paulo").c_str(), "name=S%C3%A3o%20Paulo&"));
  TEST_ASSERT_NOT_NULL(strstr(om::search_many_url("Pune", 5).c_str(), "name=Pune&count=5&"));
  TEST_ASSERT_NOT_NULL(strstr(om::search_many_url("Pune", 99).c_str(), "&count=5&"));  // capped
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
  press(Key::Prev);
  TEST_ASSERT_EQUAL(0, sh::weather_top());  // clamped
  press(Key::Next);
  press(Key::Next);
  press(Key::Next);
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
  press(Key::Next);
  TEST_ASSERT_EQUAL(0, sh::weather_top());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
  // Refresh with no radio: a message, the pushed data stays on screen
  press(Key::Ok);
  settle();
  TEST_ASSERT_TRUE(sh::weather_loaded());
  TEST_ASSERT_NOT_EQUAL(0, (int)strlen(sh::weather_message()));
}

void test_screen_no_forecast_default_city() {
  open_screen();
  TEST_ASSERT_FALSE(sh::weather_loaded());
  TEST_ASSERT_EQUAL(5, sh::weather_city_count());  // the built-in cities, no place needed
  sh::weather_screen.draw();
  check_golden("weather_none");
  press(Key::Ok);  // Wi-Fi is not joined and there is no saved network
  sh::weather_screen.draw();
  check_golden("weather_busy");
  sh::weather_screen.tick();
  TEST_ASSERT_FALSE(sh::weather_busy());
  TEST_ASSERT_EQUAL_STRING("Not connected to Wi-Fi", sh::weather_message());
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
  // the typed name replaced the city on screen (Dubai); the list and its forecast cache are on the card
  TEST_ASSERT_TRUE(exists("/data/cities.json"));
  TEST_ASSERT_TRUE(exists(om::cache_path(p)));
  TEST_ASSERT_EQUAL(5, sh::weather_city_count());
  om::CityList cl;
  om::load_cities(cl);
  TEST_ASSERT_EQUAL_STRING("Lisbon", cl.c[0].name);
  TEST_ASSERT_EQUAL_STRING("Delhi", cl.c[1].name);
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

// ---------------------------------------------------------------- moon phase
void test_moon_known_dates() {
  using sys::moon::Phase;
  // Full moon 2024-01-25 17:54 UTC.
  sys::moon::Info m = sys::moon::at(1706205240);
  TEST_ASSERT_TRUE(m.illum_pct >= 95);
  TEST_ASSERT_TRUE(fabs(m.age_days - 14.765) < 1.0);
  TEST_ASSERT_TRUE(Phase::Full == m.phase);
  // New moon 2024-02-09 22:59 UTC (the age wraps: close to 0 or to the month length).
  m = sys::moon::at(1707519540);
  TEST_ASSERT_TRUE(m.illum_pct <= 5);
  const double d = m.age_days < 15 ? m.age_days : sys::moon::kSynodicDays - m.age_days;
  TEST_ASSERT_TRUE(d < 1.0);
  TEST_ASSERT_TRUE(Phase::New == m.phase);
  // First quarter 2024-01-18 03:53 UTC: about half lit, waxing (the mean model is up to a day off a quarter).
  m = sys::moon::at(1705549980);
  TEST_ASSERT_TRUE(m.illum_pct >= 35 && m.illum_pct <= 65);
  TEST_ASSERT_TRUE(m.waxing);
  TEST_ASSERT_TRUE(Phase::FirstQuarter == m.phase);
  // Last quarter 2024-01-04 03:30 UTC: half lit, waning.
  m = sys::moon::at(1704339000);
  TEST_ASSERT_TRUE(m.illum_pct >= 35 && m.illum_pct <= 65);
  TEST_ASSERT_FALSE(m.waxing);
  TEST_ASSERT_TRUE(Phase::LastQuarter == m.phase);
  // The reference new moon itself, and the date form.
  m = sys::moon::at(sys::moon::kRefNewMoonUnix);
  TEST_ASSERT_EQUAL(0, m.illum_pct);
  TEST_ASSERT_TRUE(fabs(m.age_days) < 1e-6);
  m = sys::moon::on_date(2024, 1, 25);
  TEST_ASSERT_TRUE(m.illum_pct >= 95);
  // Before 2000 the age is still inside one month.
  m = sys::moon::at(-1000000000);
  TEST_ASSERT_TRUE(m.age_days >= 0 && m.age_days < sys::moon::kSynodicDays);
}

void test_moon_eight_names_in_order() {
  static const char* kWant[8] = {"New moon",  "Waxing crescent", "First quarter", "Waxing gibbous",
                                 "Full moon", "Waning gibbous",  "Last quarter",  "Waning crescent"};
  for (int k = 0; k < 8; k++) {
    const int64_t t = sys::moon::kRefNewMoonUnix + (int64_t)(k / 8.0 * sys::moon::kSynodicDays * 86400.0) + 3600;
    const sys::moon::Info m = sys::moon::at(t);
    TEST_ASSERT_EQUAL_STRING(kWant[k], sys::moon::phase_name(m.phase));
  }
  // Illumination grows to the full moon and shrinks after it.
  int prev = -1;
  for (int day = 0; day <= 14; day++) {
    const int i = sys::moon::at(sys::moon::kRefNewMoonUnix + (int64_t)day * 86400).illum_pct;
    TEST_ASSERT_TRUE(i >= prev);
    prev = i;
  }
  TEST_ASSERT_TRUE(sys::moon::at(sys::moon::kRefNewMoonUnix + (int64_t)(sys::moon::kSynodicDays * 0.75 * 86400)).illum_pct < 60);
}

// ---------------------------------------------------------------- city list
void test_cities_defaults() {
  om::CityList l;
  om::load_cities(l);  // no file
  TEST_ASSERT_EQUAL(5, l.n);
  static const char* kName[5] = {"Dubai", "Delhi", "Bhubaneswar", "Bengaluru", "Ahmedabad"};
  static const double kLat[5] = {25.2048, 28.6139, 20.2961, 12.9716, 23.0225};
  static const double kLon[5] = {55.2708, 77.2090, 85.8245, 77.5946, 72.5714};
  for (int i = 0; i < 5; i++) {
    TEST_ASSERT_EQUAL_STRING(kName[i], l.c[i].name);
    NEAR(kLat[i], l.c[i].lat);
    NEAR(kLon[i], l.c[i].lon);
    TEST_ASSERT_EQUAL_STRING(kName[i], om::default_city(i).name);
  }
  TEST_ASSERT_EQUAL(0, om::current_index(l));
  TEST_ASSERT_FALSE(exists("/data/cities.json"));  // reading the defaults writes nothing
  // no card: still the defaults
  hal::fs::unmount();
  om::CityList n;
  om::load_cities(n);
  TEST_ASSERT_EQUAL(5, n.n);
}

void test_cities_add_remove_limit_move() {
  om::CityList l;
  om::load_cities(l);
  int cur = 2;
  om::Place p = lisbon();
  TEST_ASSERT_EQUAL(om::ListErr::Full, om::add_city(l, p, &cur));  // 5 already
  TEST_ASSERT_EQUAL(5, l.n);
  TEST_ASSERT_EQUAL(2, cur);
  // remove city 1 (Delhi): the current index follows its city
  TEST_ASSERT_EQUAL(om::ListErr::Ok, om::remove_city(l, 1, &cur));
  TEST_ASSERT_EQUAL(4, l.n);
  TEST_ASSERT_EQUAL_STRING("Bhubaneswar", l.c[1].name);
  TEST_ASSERT_EQUAL(1, cur);
  TEST_ASSERT_EQUAL(om::ListErr::BadIndex, om::remove_city(l, 9, &cur));
  // add: appended, current moves to it; the same place twice is refused
  TEST_ASSERT_EQUAL(om::ListErr::Ok, om::add_city(l, p, &cur));
  TEST_ASSERT_EQUAL(5, l.n);
  TEST_ASSERT_EQUAL(4, cur);
  TEST_ASSERT_EQUAL_STRING("Lisbon", l.c[4].name);
  om::remove_city(l, 4, &cur);
  TEST_ASSERT_EQUAL(3, cur);  // clamped
  TEST_ASSERT_EQUAL(om::ListErr::Ok, om::add_city(l, p, &cur));
  TEST_ASSERT_EQUAL(om::ListErr::Duplicate, om::add_city(l, lisbon(), &cur));
  // move to first: order and current index
  cur = 3;
  TEST_ASSERT_EQUAL(om::ListErr::Ok, om::move_to_first(l, 4, &cur));  // Lisbon to the front
  TEST_ASSERT_EQUAL_STRING("Lisbon", l.c[0].name);
  TEST_ASSERT_EQUAL_STRING("Dubai", l.c[1].name);
  TEST_ASSERT_EQUAL_STRING("Ahmedabad", l.c[4].name);
  TEST_ASSERT_EQUAL(4, cur);  // the same city as before (Bengaluru moved from 3 to 4)
  cur = 4;
  TEST_ASSERT_EQUAL(om::ListErr::Ok, om::move_to_first(l, 4, &cur));
  TEST_ASSERT_EQUAL(0, cur);
  // at least one stays
  while (l.n > 1) TEST_ASSERT_EQUAL(om::ListErr::Ok, om::remove_city(l, l.n - 1, &cur));
  TEST_ASSERT_EQUAL(om::ListErr::Last, om::remove_city(l, 0, &cur));
  TEST_ASSERT_EQUAL(1, l.n);
  // the limit text
  TEST_ASSERT_EQUAL_STRING("Limit is 5 cities", om::list_message(om::ListErr::Full));
}

void test_cities_file_round_trip_and_bad_file() {
  om::CityList l;
  om::load_cities(l);
  int cur = 0;
  om::remove_city(l, 4, &cur);
  om::remove_city(l, 3, &cur);
  om::Place p = lisbon();
  snprintf(p.name, sizeof p.name, "S\xC3\xA3o \"Q\"");
  om::add_city(l, p, &cur);
  TEST_ASSERT_TRUE(om::save_cities(l));
  TEST_ASSERT_TRUE(om::cities_on_card());
  om::CityList back;
  om::load_cities(back);
  TEST_ASSERT_EQUAL(4, back.n);
  TEST_ASSERT_EQUAL_STRING("S\xC3\xA3o \"Q\"", back.c[3].name);
  TEST_ASSERT_EQUAL_STRING("Lisbon", back.c[3].q);
  NEAR(38.7167, back.c[3].lat);
  // a corrupt or empty file falls back to the defaults; more than five entries are cut
  put("/data/cities.json", "{garbage");
  om::load_cities(back);
  TEST_ASSERT_EQUAL(5, back.n);
  TEST_ASSERT_EQUAL_STRING("Dubai", back.c[0].name);
  put("/data/cities.json", "{\"v\":1,\"cities\":[]}");
  om::load_cities(back);
  TEST_ASSERT_EQUAL(5, back.n);
  put("/data/cities.json",
      "{\"v\":1,\"cities\":[{\"name\":\"A\",\"lat\":1,\"lon\":1},{\"name\":\"B\",\"lat\":2,\"lon\":2},{\"name\":\"C\",\"lat\":3,\"lon\":3},"
      "{\"name\":\"D\",\"lat\":4,\"lon\":4},{\"name\":\"E\",\"lat\":5,\"lon\":5},{\"name\":\"F\",\"lat\":6,\"lon\":6},"
      "{\"name\":\"bad\",\"lat\":99,\"lon\":0}]}");
  om::load_cities(back);
  TEST_ASSERT_EQUAL(5, back.n);
  TEST_ASSERT_EQUAL_STRING("E", back.c[4].name);
  // the current index is clamped into the list
  sys::settings::set_int("weather.cur", 9);
  TEST_ASSERT_EQUAL(0, om::current_index(back));
  sys::settings::set_int("weather.cur", 3);
  TEST_ASSERT_EQUAL(3, om::current_index(back));
}

void test_each_city_keeps_its_own_cache() {
  om::CityList l;
  om::load_cities(l);
  TEST_ASSERT_TRUE(om::persist(l));  // the list is on the card: saves go per city
  TEST_ASSERT_TRUE(om::cities_on_card());
  // Two cities, two cached forecasts.
  om::Weather a = sample(T0 - 100), b = sample(T0 - 200);
  a.place = l.c[0];
  b.place = l.c[1];
  a.t = 33.0;
  b.t = 11.0;
  TEST_ASSERT_TRUE(om::save_weather(a));
  TEST_ASSERT_TRUE(om::save_weather(b));
  TEST_ASSERT_TRUE(om::cache_path(l.c[0]) != om::cache_path(l.c[1]));
  TEST_ASSERT_TRUE(exists(om::cache_path(l.c[0])));
  TEST_ASSERT_TRUE(exists(om::cache_path(l.c[1])));
  TEST_ASSERT_FALSE(exists("/data/weather.json"));
  om::Weather w;
  TEST_ASSERT_TRUE(om::load_weather_for(l.c[0], w));
  NEAR(33.0, w.t);
  TEST_ASSERT_TRUE(om::load_weather_for(l.c[1], w));
  NEAR(11.0, w.t);
  TEST_ASSERT_FALSE(om::load_weather_for(l.c[2], w));  // never fetched
  // load_weather() / load_place() mean the current city
  sys::settings::set_int("weather.cur", 1);
  TEST_ASSERT_TRUE(om::load_weather(w));
  NEAR(11.0, w.t);
  om::Place pl;
  TEST_ASSERT_TRUE(om::load_place(pl));
  TEST_ASSERT_EQUAL_STRING("Delhi", pl.name);
  // moving a city keeps its cache with it (the cache is keyed by place, not by slot)
  int cur = 1;
  om::move_to_first(l, 1, &cur);
  TEST_ASSERT_TRUE(om::load_weather_for(l.c[0], w));
  NEAR(11.0, w.t);
  // removing deletes it
  om::drop_cache(l.c[0]);
  TEST_ASSERT_FALSE(exists(om::cache_path(l.c[0])));
}

void test_refresh_saves_per_city_when_list_on_card() {
  om::CityList l;
  om::load_cities(l);
  TEST_ASSERT_TRUE(om::persist(l));
  for (int i = 0; i < 2; i++) fx_add(om::forecast_url(l.c[i], false), kForecast);
  fx_flush();
  join_wifi();
  om::Weather w;
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(l.c[0], false, w));
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(l.c[1], false, w));
  TEST_ASSERT_TRUE(exists(om::cache_path(l.c[0])));
  TEST_ASSERT_TRUE(exists(om::cache_path(l.c[1])));
  TEST_ASSERT_FALSE(exists(om::cache_path(l.c[2])));
  TEST_ASSERT_FALSE(exists("/data/weather.json"));
  TEST_ASSERT_EQUAL_STRING("Delhi", w.place.name);
}

void test_old_card_with_place_json_migrates() {
  // An old install: place.json and weather.json for Lisbon, no cities.json.
  TEST_ASSERT_TRUE(om::save_weather(sample(T0 - 600)));  // list not on the card: the old file
  TEST_ASSERT_TRUE(om::save_place(lisbon()));
  TEST_ASSERT_TRUE(exists("/data/weather.json"));
  TEST_ASSERT_TRUE(exists("/data/place.json"));
  om::CityList l;
  om::load_cities(l);
  TEST_ASSERT_EQUAL(5, l.n);
  TEST_ASSERT_EQUAL_STRING("Lisbon", l.c[0].name);  // the old place leads, then the defaults
  TEST_ASSERT_EQUAL_STRING("Dubai", l.c[1].name);
  TEST_ASSERT_EQUAL_STRING("Bengaluru", l.c[4].name);
  om::Weather w;
  TEST_ASSERT_TRUE(om::load_weather(w));  // its forecast is the old weather.json
  TEST_ASSERT_EQUAL_STRING("Lisbon", w.place.name);
  TEST_ASSERT_EQUAL_INT64(T0 - 600, w.fetched);
  om::Place pl;
  TEST_ASSERT_TRUE(om::load_place(pl));
  TEST_ASSERT_EQUAL_STRING("Lisbon", pl.name);
  TEST_ASSERT_FALSE(exists("/data/cities.json"));  // reading migrates in memory only
  // The app opens on it, and the first refresh puts the list on the card with a cache of its own.
  open_screen();
  TEST_ASSERT_TRUE(sh::weather_loaded());
  TEST_ASSERT_EQUAL(0, sh::weather_city_index());
  fx_add(om::forecast_url(lisbon(), false), kForecast);
  fx_flush();
  join_wifi();
  press(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL_STRING("", sh::weather_message());
  TEST_ASSERT_TRUE(exists("/data/cities.json"));
  TEST_ASSERT_TRUE(exists(om::cache_path(lisbon())));
  om::load_cities(l);
  TEST_ASSERT_EQUAL_STRING("Lisbon", l.c[0].name);
  TEST_ASSERT_EQUAL(5, l.n);
}

void test_old_card_with_default_place_keeps_default_order() {
  // The old single place was Delhi: it leads, the other defaults follow once (no duplicate).
  om::Place d = om::default_city(1);
  TEST_ASSERT_TRUE(om::save_place(d));
  om::CityList l;
  om::load_cities(l);
  TEST_ASSERT_EQUAL(5, l.n);
  TEST_ASSERT_EQUAL_STRING("Delhi", l.c[0].name);
  TEST_ASSERT_EQUAL_STRING("Dubai", l.c[1].name);
  TEST_ASSERT_EQUAL_STRING("Bhubaneswar", l.c[2].name);
  TEST_ASSERT_EQUAL_STRING("Ahmedabad", l.c[4].name);
}

void test_newer_pushed_weather_json_wins_for_the_same_place() {
  om::CityList l;
  om::load_cities(l);
  TEST_ASSERT_TRUE(om::persist(l));
  om::Weather cached = sample(T0 - 7200);
  cached.place = l.c[0];
  cached.t = 5.0;
  TEST_ASSERT_TRUE(om::save_weather(cached));
  // Harbor pushes weather.json for the same coordinates, newer.
  om::Weather pushed = cached;
  pushed.fetched = T0 - 60;
  pushed.t = 40.0;
  TEST_ASSERT_TRUE(om::save_weather_file(om::kWeatherPath, pushed));
  om::Weather w;
  TEST_ASSERT_TRUE(om::load_weather_for(l.c[0], w));
  NEAR(40.0, w.t);
  TEST_ASSERT_FALSE(om::load_weather_for(l.c[1], w));  // another city never shows it
}

// ---------------------------------------------------------------- multi-result search
static const char* kSearchSpringfield =
    "{\"results\":[{\"name\":\"Springfield\",\"latitude\":39.8,\"longitude\":-89.64,\"country\":\"United States\",\"admin1\":\"Illinois\"},"
    "{\"name\":\"Springfield\",\"latitude\":37.2,\"longitude\":-93.29,\"country\":\"United States\",\"admin1\":\"Missouri\"},"
    "{\"name\":\"Springfield\",\"latitude\":99,\"longitude\":0,\"country\":\"Nowhere\"},"
    "{\"latitude\":1,\"longitude\":1},"
    "{\"name\":\"Springfield\",\"latitude\":42.1,\"longitude\":-72.59,\"country\":\"United States\"}]}";

void test_search_many_results() {
  om::Hit h[om::kMaxHits];
  TEST_ASSERT_EQUAL(3, om::parse_search_all(kSearchSpringfield, strlen(kSearchSpringfield), h, om::kMaxHits));  // bad rows skipped
  TEST_ASSERT_EQUAL_STRING("Springfield", h[0].place.name);
  TEST_ASSERT_EQUAL_STRING("Illinois, United States", h[0].sub);
  TEST_ASSERT_EQUAL_STRING("United States", h[2].sub);
  NEAR(-93.29, h[1].place.lon);
  TEST_ASSERT_EQUAL(2, om::parse_search_all(kSearchSpringfield, strlen(kSearchSpringfield), h, 2));  // max honoured
  TEST_ASSERT_EQUAL(0, om::parse_search_all("<html>", 6, h, 5));
  TEST_ASSERT_EQUAL(0, om::parse_search_all("{\"generationtime_ms\":1}", 23, h, 5));
  fx_add(om::search_many_url("Springfield", 5), kSearchSpringfield);
  fx_add(om::search_many_url("Nowhereville", 5), "{\"generationtime_ms\":0.3}");
  fx_add(om::search_many_url("Garbled", 5), "<html>");
  fx_flush();
  join_wifi();
  int n = -1, st = 0;
  TEST_ASSERT_EQUAL(om::Err::Ok, om::search_cities("Springfield", h, 5, &n, &st));
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL(200, st);
  TEST_ASSERT_EQUAL(om::Err::NotFound, om::search_cities("Nowhereville", h, 5, &n));
  TEST_ASSERT_EQUAL(0, n);
  TEST_ASSERT_EQUAL(om::Err::BadJson, om::search_cities("Garbled", h, 5, &n));
  TEST_ASSERT_EQUAL(om::Err::NotFound, om::search_cities("", h, 5, &n));
  TEST_ASSERT_EQUAL(om::Err::Offline, om::search_cities("Unknown Town", h, 5, &n));
  TEST_ASSERT_FALSE(exists("/data/cities.json"));
}

// ---------------------------------------------------------------- app: cities
static void hold(Key k) { sh::weather_screen.key(k, true); }

// A shadow keyboard fed the same presses knows where the focus is (see test_tz).
static ui::Keyboard g_shadow;
static void press_both(Key k) {
  press(k);
  g_shadow.key(k);
}
static void type_text(const char* text) {
  g_shadow.open("", "", 40, false);
  for (const char* c = text; *c; c++) {
    const std::string want = std::string(g_shadow.text()) + *c;
    bool found = false;
    for (int dr = 0; dr < 8 && !found; dr++) {
      for (int dc = 0; dc < 16 && !found; dc++) {
        ui::Keyboard t = g_shadow;
        for (int i = 0; i < dr; i++) t.key(Key::Next);
        for (int i = 0; i < dc; i++) t.key(Key::Right);
        t.key(Key::Ok);
        if (want != t.text()) continue;
        for (int i = 0; i < dr; i++) press_both(Key::Next);
        for (int i = 0; i < dc; i++) press_both(Key::Right);
        press_both(Key::Ok);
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
      for (int i = 0; i < dr; i++) t.key(Key::Next);
      for (int i = 0; i < dc; i++) t.key(Key::Right);
      if (t.key(Key::Ok) != ui::Keyboard::Result::Submit) continue;
      for (int i = 0; i < dr; i++) press_both(Key::Next);
      for (int i = 0; i < dc; i++) press_both(Key::Right);
      press_both(Key::Ok);
      return;
    }
  }
  TEST_FAIL_MESSAGE("no OK key on the keyboard");
}

// Seeds a forecast cache for each default city (the list on the card), so every page has data.
static void seed_all_cities() {
  om::CityList l;
  om::load_cities(l);
  TEST_ASSERT_TRUE(om::persist(l));
  for (int i = 0; i < l.n; i++) {
    om::Weather w = sample(T0 - 300 - i * 60);
    w.place = l.c[i];
    w.t = 30.0 - i * 4;
    TEST_ASSERT_TRUE(om::save_weather(w));
  }
}

void test_screen_pages_between_cities() {
  seed_all_cities();
  open_screen();
  TEST_ASSERT_EQUAL(5, sh::weather_city_count());
  TEST_ASSERT_EQUAL(0, sh::weather_city_index());
  TEST_ASSERT_TRUE(sh::weather_loaded());
  sh::weather_screen.draw();
  check_golden("weather_city1");
  press(Key::Right);
  TEST_ASSERT_EQUAL(1, sh::weather_city_index());
  sh::weather_screen.draw();
  check_golden("weather_city2");
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("weather.cur"));  // remembered
  press(Key::Left);
  press(Key::Left);  // wraps to the last
  TEST_ASSERT_EQUAL(4, sh::weather_city_index());
  press(Key::Right);
  TEST_ASSERT_EQUAL(0, sh::weather_city_index());
  press(Key::Next);  // days still scroll with Prev / Next
  TEST_ASSERT_EQUAL(1, sh::weather_top());
  press(Key::Right);
  TEST_ASSERT_EQUAL(0, sh::weather_top());  // a new city starts at day 1
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());  // paging is offline
  // The city comes back after the app is left and entered again.
  press(Key::Right);
  press(Key::Back);
  sh::push(&sh::weather_screen);
  TEST_ASSERT_EQUAL(2, sh::weather_city_index());
}

void test_screen_one_city_has_no_paging_labels() {
  om::CityList l;
  om::load_cities(l);
  int cur = 0;
  while (l.n > 1) om::remove_city(l, l.n - 1, &cur);
  TEST_ASSERT_TRUE(om::save_cities(l));
  om::Weather w = sample(T0 - 300);
  w.place = l.c[0];
  TEST_ASSERT_TRUE(om::save_weather(w));
  open_screen();
  TEST_ASSERT_EQUAL(1, sh::weather_city_count());
  press(Key::Right);
  TEST_ASSERT_EQUAL(0, sh::weather_city_index());
  sh::weather_screen.draw();
  check_golden("weather_city_single");
}

void test_screen_menu_and_remove() {
  seed_all_cities();
  open_screen();
  press(Key::Right);  // Delhi
  hold(Key::Ok);
  TEST_ASSERT_EQUAL(1, sh::weather_phase());
  sh::weather_screen.draw();
  check_golden("weather_menu");
  press(Key::Back);  // cancel
  TEST_ASSERT_EQUAL(0, sh::weather_phase());
  hold(Key::Ok);
  press(Key::Prev);  // Cancel -> Move to first
  press(Key::Prev);  // -> Remove city
  press(Key::Ok);
  TEST_ASSERT_EQUAL(2, sh::weather_phase());
  sh::weather_screen.draw();
  check_golden("weather_confirm_remove");
  press(Key::Back);  // cancelled: nothing changed
  TEST_ASSERT_EQUAL(5, sh::weather_city_count());
  hold(Key::Ok);
  press(Key::Prev);
  press(Key::Prev);
  press(Key::Ok);
  press(Key::Prev);  // Cancel -> Remove
  press(Key::Ok);
  TEST_ASSERT_EQUAL(0, sh::weather_phase());
  TEST_ASSERT_EQUAL(4, sh::weather_city_count());
  TEST_ASSERT_EQUAL_STRING("City removed", sh::weather_message());
  om::CityList l;
  om::load_cities(l);
  TEST_ASSERT_EQUAL(4, l.n);
  TEST_ASSERT_EQUAL_STRING("Bhubaneswar", l.c[1].name);
  TEST_ASSERT_EQUAL(1, sh::weather_city_index());  // the next city took its place on screen
  TEST_ASSERT_FALSE(exists(om::cache_path(om::default_city(1))));  // Delhi's cache is gone
  TEST_ASSERT_TRUE(sh::weather_loaded());  // Bhubaneswar's is there
}

void test_screen_cannot_remove_the_last_city() {
  om::CityList l;
  om::load_cities(l);
  int cur = 0;
  while (l.n > 1) om::remove_city(l, l.n - 1, &cur);
  TEST_ASSERT_TRUE(om::save_cities(l));
  open_screen();
  hold(Key::Ok);
  press(Key::Prev);
  press(Key::Prev);
  press(Key::Ok);  // Remove city
  TEST_ASSERT_EQUAL(0, sh::weather_phase());  // no confirm dialog
  TEST_ASSERT_EQUAL_STRING("Keep at least one city", sh::weather_message());
  TEST_ASSERT_EQUAL(1, sh::weather_city_count());
}

void test_screen_remove_clears_matching_weather_city_setting() {
  seed_all_cities();
  sys::settings::set_str("weather.city", "Dubai");
  open_screen();
  hold(Key::Ok);
  press(Key::Prev);
  press(Key::Prev);
  press(Key::Ok);
  press(Key::Prev);
  press(Key::Ok);  // remove Dubai (current)
  char c[16];
  sys::settings::get_str("weather.city", c, sizeof c);
  TEST_ASSERT_EQUAL_STRING("", c);
  TEST_ASSERT_EQUAL(4, sh::weather_city_count());
}

void test_screen_move_to_first() {
  seed_all_cities();
  open_screen();
  press(Key::Right);
  press(Key::Right);  // Bhubaneswar
  hold(Key::Ok);
  press(Key::Prev);  // Move to first
  press(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("Moved to first", sh::weather_message());
  TEST_ASSERT_EQUAL(0, sh::weather_city_index());
  om::CityList l;
  om::load_cities(l);
  TEST_ASSERT_EQUAL_STRING("Bhubaneswar", l.c[0].name);
  TEST_ASSERT_EQUAL_STRING("Dubai", l.c[1].name);
  TEST_ASSERT_TRUE(sh::weather_loaded());
  // already first
  hold(Key::Ok);
  press(Key::Prev);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("Already the first city", sh::weather_message());
}

void test_screen_add_city_refused_at_five() {
  seed_all_cities();
  open_screen();
  hold(Key::Ok);
  press(Key::Next);  // Add city is the first row; Cancel is the default
  press(Key::Ok);
  TEST_ASSERT_EQUAL(0, sh::weather_phase());  // no keyboard
  TEST_ASSERT_EQUAL_STRING("Limit is 5 cities", sh::weather_message());
}

void test_screen_add_city_search_pick_and_fetch() {
  seed_all_cities();
  om::CityList l;
  om::load_cities(l);
  int cur = 0;
  om::remove_city(l, 4, &cur);  // room for one more
  TEST_ASSERT_TRUE(om::save_cities(l));
  fx_add(om::search_many_url("springfield", 5), kSearchSpringfield);
  om::Hit h[om::kMaxHits];
  TEST_ASSERT_EQUAL(3, om::parse_search_all(kSearchSpringfield, strlen(kSearchSpringfield), h, 5));
  fx_add(om::forecast_url(h[1].place, false), kForecast);
  fx_flush();
  join_wifi();
  open_screen();
  hold(Key::Ok);
  press(Key::Next);  // wrap to Add city
  press(Key::Ok);
  TEST_ASSERT_EQUAL(3, sh::weather_phase());  // keyboard
  sh::weather_screen.draw();
  check_golden("weather_add_keyboard");
  type_text("springfield");
  submit_text();
  TEST_ASSERT_TRUE(sh::weather_busy());
  sh::weather_screen.draw();
  check_golden("weather_searching");
  sh::weather_screen.tick();
  TEST_ASSERT_FALSE(sh::weather_busy());
  TEST_ASSERT_EQUAL(4, sh::weather_phase());
  TEST_ASSERT_EQUAL(3, sh::weather_hits());
  sh::weather_screen.draw();
  check_golden("weather_pick");
  // Back from the picker: nothing was added
  press(Key::Back);
  TEST_ASSERT_EQUAL(4, sh::weather_city_count());
  // search again and pick the second result (Missouri)
  hold(Key::Ok);
  press(Key::Next);
  press(Key::Ok);
  type_text("springfield");
  submit_text();
  settle();
  TEST_ASSERT_EQUAL(4, sh::weather_phase());
  press(Key::Next);
  press(Key::Ok);
  TEST_ASSERT_EQUAL(0, sh::weather_phase());
  TEST_ASSERT_EQUAL(5, sh::weather_city_count());
  TEST_ASSERT_EQUAL(4, sh::weather_city_index());  // on the new city
  TEST_ASSERT_TRUE(sh::weather_busy());              // and its forecast is fetched right away
  settle();
  TEST_ASSERT_FALSE(sh::weather_busy());
  TEST_ASSERT_EQUAL_STRING("", sh::weather_message());
  TEST_ASSERT_TRUE(sh::weather_loaded());
  om::load_cities(l);
  TEST_ASSERT_EQUAL(5, l.n);
  TEST_ASSERT_EQUAL_STRING("Springfield", l.c[4].name);
  NEAR(-93.29, l.c[4].lon);
  TEST_ASSERT_TRUE(exists(om::cache_path(l.c[4])));
  sh::weather_screen.draw();
  check_golden("weather_city_added");
}

void test_screen_add_city_not_found_and_offline() {
  seed_all_cities();
  om::CityList l;
  om::load_cities(l);
  int cur = 0;
  om::remove_city(l, 4, &cur);
  TEST_ASSERT_TRUE(om::save_cities(l));
  fx_add(om::search_many_url("zzzzz", 5), "{\"generationtime_ms\":0.3}");
  fx_flush();
  join_wifi();
  open_screen();
  hold(Key::Ok);
  press(Key::Next);
  press(Key::Ok);
  type_text("zzzzz");
  submit_text();
  settle();
  TEST_ASSERT_EQUAL(0, sh::weather_phase());
  TEST_ASSERT_EQUAL_STRING("No city found for \"zzzzz\"", sh::weather_message());
  TEST_ASSERT_EQUAL(4, sh::weather_city_count());
  // a one-letter name is not searched
  hold(Key::Ok);
  press(Key::Next);
  press(Key::Ok);
  type_text("q");
  submit_text();
  TEST_ASSERT_FALSE(sh::weather_busy());
  TEST_ASSERT_EQUAL_STRING("Type at least two letters", sh::weather_message());
  press(Key::Back);  // cancel the keyboard: back to the Cities menu
  TEST_ASSERT_EQUAL(1, sh::weather_phase());
  press(Key::Back);  // and out of the menu
  TEST_ASSERT_EQUAL(0, sh::weather_phase());
  // Wi-Fi gone
  hal::net::wifi_off();
  hal::host::net_set_wifi_on_ok(false);
  hold(Key::Ok);
  press(Key::Next);
  press(Key::Ok);
  type_text("pune");
  submit_text();
  settle();
  TEST_ASSERT_TRUE(strlen(sh::weather_message()) > 0);
  TEST_ASSERT_EQUAL(4, sh::weather_city_count());
}

void test_screen_refresh_fetches_only_the_city_on_screen() {
  seed_all_cities();
  om::CityList l;
  om::load_cities(l);
  for (int i = 0; i < l.n; i++) fx_add(om::forecast_url(l.c[i], false), kForecast);
  fx_flush();
  join_wifi();
  open_screen();
  press(Key::Right);  // Delhi
  press(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL(2, (int)hal::host::net_calls().size());  // Delhi forecast + air quality
  TEST_ASSERT_TRUE(strstr(hal::host::net_calls()[0].url.c_str(), "latitude=28.6139") != nullptr);
}

void test_screen_moon_shown() {
  seed_all_cities();
  open_screen();
  sh::weather_screen.draw();  // 2026-11-13 09:00 UTC: a waxing crescent, a few days old
  check_golden("weather_moon");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_forecast_to_weather_json);
  RUN_TEST(test_bad_documents_refused);
  RUN_TEST(test_wmo_table);
  RUN_TEST(test_stale_after_12_hours);
  RUN_TEST(test_metric_and_us);
  RUN_TEST(test_json_parsing_under_boost);
  RUN_TEST(test_city_search_saves_nothing);
  RUN_TEST(test_refresh_writes_weather_json_and_handles_errors);
  RUN_TEST(test_screen_six_day_golden_and_scrolling);
  RUN_TEST(test_screen_stale_banner_golden);
  RUN_TEST(test_screen_us_units_golden);
  RUN_TEST(test_screen_works_from_pushed_file_with_wifi_off);
  RUN_TEST(test_screen_no_forecast_default_city);
  RUN_TEST(test_screen_refresh_by_city_search_then_forecast);
  RUN_TEST(test_screen_refresh_error_keeps_saved_forecast);
  RUN_TEST(test_screen_no_card);
  RUN_TEST(test_moon_known_dates);
  RUN_TEST(test_moon_eight_names_in_order);
  RUN_TEST(test_cities_defaults);
  RUN_TEST(test_cities_add_remove_limit_move);
  RUN_TEST(test_cities_file_round_trip_and_bad_file);
  RUN_TEST(test_each_city_keeps_its_own_cache);
  RUN_TEST(test_refresh_saves_per_city_when_list_on_card);
  RUN_TEST(test_old_card_with_place_json_migrates);
  RUN_TEST(test_old_card_with_default_place_keeps_default_order);
  RUN_TEST(test_newer_pushed_weather_json_wins_for_the_same_place);
  RUN_TEST(test_search_many_results);
  RUN_TEST(test_screen_pages_between_cities);
  RUN_TEST(test_screen_one_city_has_no_paging_labels);
  RUN_TEST(test_screen_menu_and_remove);
  RUN_TEST(test_screen_cannot_remove_the_last_city);
  RUN_TEST(test_screen_remove_clears_matching_weather_city_setting);
  RUN_TEST(test_screen_move_to_first);
  RUN_TEST(test_screen_add_city_refused_at_five);
  RUN_TEST(test_screen_add_city_search_pick_and_fetch);
  RUN_TEST(test_screen_add_city_not_found_and_offline);
  RUN_TEST(test_screen_refresh_fetches_only_the_city_on_screen);
  RUN_TEST(test_screen_moon_shown);
  return UNITY_END();
}
