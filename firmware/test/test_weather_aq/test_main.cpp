// test_weather_aq (Phase 9.1 W1): sunrise / sunset and air quality. Open-Meteo forecast + air-quality fixtures, the CPCB
// (Indian) sub-index against the published breakpoints, weather.json round trip and backward compatibility, the scale
// setting, the AQI-failure path, and goldens for the Weather app and the weather lock page (with data, and with AQI /
// sun data missing): weather_sun_aq, weather_sun_noaq, weather_old_file, lock_weather_sun_aq, lock_weather_noaq,
// lock_weather_european. Also: sunrise / sunset follow clock.24h, AQI values are clamped, and AQI is fetched at most once
// an hour.
#include <climits>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/lockscreen.h"
#include "apps/shell.h"
#include "apps/suninfo.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "net/airquality.h"
#include "net/openmeteo.h"
#include "sys/perf.h"
#include "sys/quietwake.h"
#include "sys/radio.h"
#include "sys/settings.h"

namespace apps::shell {
extern const ui::Screen weather_screen;
void weather_reset();
}  // namespace apps::shell

namespace sh = apps::shell;
namespace om = net::openmeteo;
namespace aq = net::airquality;
namespace ls = apps::lockscreen;
namespace Q = sys::quietwake;
typedef std::vector<uint8_t> Bytes;

static const int64_t T0 = 1794560400;  // 2026-11-13 09:00 UTC
static std::string g_tmp;
#define NEAR(want, got, tol) TEST_ASSERT_TRUE_MESSAGE(fabs((double)(want) - (double)(got)) < (tol), #got " is not near " #want)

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

// Open-Meteo forecast with daily sunrise / sunset (timezone=auto: local ISO times).
static const char* kForecast =
    "{\"latitude\":38.72,\"longitude\":-9.14,\"timezone\":\"Europe/Lisbon\","
    "\"current\":{\"time\":\"2026-11-13T09:00\",\"interval\":900,\"temperature_2m\":18.2,\"weather_code\":3},"
    "\"daily_units\":{\"sunrise\":\"iso8601\",\"sunset\":\"iso8601\"},"
    "\"daily\":{\"time\":[\"2026-11-13\",\"2026-11-14\",\"2026-11-15\",\"2026-11-16\",\"2026-11-17\",\"2026-11-18\"],"
    "\"weather_code\":[61,63,0,2,71,95],"
    "\"temperature_2m_max\":[18.6,17.2,20.4,19.5,2.9,15.1],"
    "\"temperature_2m_min\":[12.2,11.8,10.6,9.9,-3.4,8.5],"
    "\"precipitation_probability_max\":[70,90,0,10,null,60],"
    "\"wind_speed_10m_max\":[22.4,31.0,12.7,9.2,18.8,40.1],"
    "\"sunrise\":[\"2026-11-13T06:58\",\"2026-11-14T06:59\",\"2026-11-15T07:00\",\"2026-11-16T07:01\",\"2026-11-17T07:02\",null],"
    "\"sunset\":[\"2026-11-13T17:21\",\"2026-11-14T17:20\",\"2026-11-15T17:19\",\"2026-11-16T17:18\",\"2026-11-17T17:17\",\"2026-11-18T17:16\"]}}";

// Open-Meteo air-quality response (current block), concentrations in ug/m3.
static const char* kAir =
    "{\"latitude\":38.7,\"longitude\":-9.1,\"generationtime_ms\":0.2,\"timezone\":\"Europe/Lisbon\","
    "\"current_units\":{\"time\":\"iso8601\",\"us_aqi\":\"USAQI\",\"european_aqi\":\"EAQI\",\"pm2_5\":\"\xCE\xBCg/m\xC2\xB3\"},"
    "\"current\":{\"time\":\"2026-11-13T09:00\",\"interval\":3600,\"us_aqi\":42,\"european_aqi\":25,\"pm2_5\":10.4,"
    "\"pm10\":18.0,\"ozone\":62.0,\"nitrogen_dioxide\":14.2,\"sulphur_dioxide\":3.1,\"carbon_monoxide\":180.0}}";
// High-pollution example (Delhi-like) for the Indian scale.
static const char* kAirDelhi =
    "{\"current\":{\"time\":\"2026-11-13T09:00\",\"interval\":3600,\"us_aqi\":168,\"european_aqi\":92,\"pm2_5\":75.0,"
    "\"pm10\":175.0,\"ozone\":40.0,\"nitrogen_dioxide\":60.0,\"sulphur_dioxide\":12.0,\"carbon_monoxide\":900.0}}";

static om::Weather full_weather() {
  om::Weather w;
  TEST_ASSERT_TRUE(om::parse_forecast(kForecast, strlen(kForecast), lisbon(), false, T0 - 300, w));
  TEST_ASSERT_TRUE(aq::parse_air(kAir, strlen(kAir), w.aq));
  return w;
}

void setUp() {
  hal::host::reset_all();
  sys::radio::reset();
  sys::settings::reset();
  sys::perf::reset();
  Q::reset();
  sh::weather_reset();
  sh::reset();
  g_fx.clear();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/weatheraq_XXXXXX";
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

// ---- goldens (same convention as test_weather) ----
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
static void open_screen() {
  sh::push(&sh::home_screen);
  sh::push(&sh::weather_screen);
}
static void draw_lock() {
  Q::set_mode(Q::Mode::Weather);
  sys::settings::save();
  ls::draw({false}, T0);
}

// ---------------------------------------------------------------- parsing
void test_forecast_parses_sunrise_sunset() {
  const om::Weather w = full_weather();
  TEST_ASSERT_EQUAL(6 * 60 + 58, w.days[0].sunrise);
  TEST_ASSERT_EQUAL(17 * 60 + 21, w.days[0].sunset);
  TEST_ASSERT_EQUAL(7 * 60 + 2, w.days[4].sunrise);
  TEST_ASSERT_EQUAL(-1, w.days[5].sunrise);  // null in the response
  TEST_ASSERT_EQUAL(17 * 60 + 16, w.days[5].sunset);
  TEST_ASSERT_NOT_NULL(strstr(om::forecast_url(lisbon(), false).c_str(), "sunrise,sunset"));
  TEST_ASSERT_NOT_NULL(strstr(om::forecast_url(lisbon(), false).c_str(), "timezone=auto"));
}

void test_air_response_parses() {
  aq::Reading r;
  TEST_ASSERT_TRUE(aq::parse_air(kAir, strlen(kAir), r));
  TEST_ASSERT_TRUE(r.have);
  TEST_ASSERT_EQUAL(42, r.us);
  TEST_ASSERT_EQUAL(25, r.eu);
  NEAR(10.4, r.pm25, 0.01);
  NEAR(18.0, r.pm10, 0.01);
  NEAR(62.0, r.o3, 0.01);
  NEAR(14.2, r.no2, 0.01);
  NEAR(3.1, r.so2, 0.01);
  NEAR(180.0, r.co, 0.01);
  const std::string u = aq::air_url(38.7167, -9.1333);
  TEST_ASSERT_NOT_NULL(strstr(u.c_str(), "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=38.7167&longitude=-9.1333"));
  TEST_ASSERT_NOT_NULL(strstr(u.c_str(), "current=us_aqi,european_aqi,pm2_5,pm10,ozone,nitrogen_dioxide,sulphur_dioxide,carbon_monoxide"));
  // nulls and absent fields are "not reported"
  const char* partial = "{\"current_units\":{\"us_aqi\":\"USAQI\"},\"current\":{\"us_aqi\":null,\"european_aqi\":31,\"pm2_5\":null}}";
  TEST_ASSERT_TRUE(aq::parse_air(partial, strlen(partial), r));
  TEST_ASSERT_EQUAL(-1, r.us);
  TEST_ASSERT_EQUAL(31, r.eu);
  TEST_ASSERT_TRUE(r.pm25 < 0);
  // garbage
  TEST_ASSERT_FALSE(aq::parse_air("", 0, r));
  TEST_ASSERT_FALSE(aq::parse_air("<html>", 6, r));
  TEST_ASSERT_FALSE(aq::parse_air("{\"error\":true,\"reason\":\"bad\"}", 30, r));
  const char* allnull = "{\"current\":{\"us_aqi\":null}}";
  TEST_ASSERT_FALSE(aq::parse_air(allnull, strlen(allnull), r));
}

void test_cpcb_subindex_against_published_breakpoints() {
  // CPCB National AQI: sub-index is 50 / 100 / 200 / 300 / 400 / 500 at the category limits.
  struct B {
    int pol;
    double c[6];  // concentrations at 50 100 200 300 400 500
  };
  const B tab[] = {
      {0, {30, 60, 90, 120, 250, 380}},        // PM2.5 ug/m3
      {1, {50, 100, 250, 350, 430, 510}},      // PM10 ug/m3
      {2, {40, 80, 180, 280, 400, 520}},       // NO2 ug/m3
      {3, {50, 100, 168, 208, 748, 1000}},     // O3 ug/m3
      {4, {40, 80, 380, 800, 1600, 2000}},     // SO2 ug/m3
      {5, {1, 2, 10, 17, 34, 50}},             // CO mg/m3
  };
  const double idx[6] = {50, 100, 200, 300, 400, 500};
  for (const B& b : tab)
    for (int i = 0; i < 6; i++) NEAR(idx[i], aq::cpcb_subindex(b.pol, b.c[i]), 0.001);
  NEAR(0, aq::cpcb_subindex(0, 0), 0.001);
  // Linear inside a bracket: PM2.5 45 is halfway 30..60 -> 75; PM10 175 is halfway 100..250 -> 150;
  // PM10 305 (CPCB worked example, bracket 251-350) -> 255.
  NEAR(75, aq::cpcb_subindex(0, 45), 0.001);
  NEAR(150, aq::cpcb_subindex(1, 175), 0.001);
  NEAR(255, aq::cpcb_subindex(1, 305), 0.001);
  NEAR(500, aq::cpcb_subindex(0, 900), 0.001);  // capped
  TEST_ASSERT_TRUE(aq::cpcb_subindex(0, -1) < 0);  // not reported

  // Whole index: the worst sub-index, at least 3 pollutants with a PM.
  aq::Reading r;
  TEST_ASSERT_TRUE(aq::parse_air(kAirDelhi, strlen(kAirDelhi), r));
  // PM2.5 75 -> 100 + 100*15/30 = 150; PM10 175 -> 150; NO2 60 -> 75; CO 0.9 mg -> 45  => 150
  const char* dom = nullptr;
  TEST_ASSERT_EQUAL(150, aq::cpcb_index(r, &dom));
  TEST_ASSERT_EQUAL_STRING("PM2.5", dom);  // ties go to the first (PM2.5)
  TEST_ASSERT_EQUAL_STRING("Moderate", aq::category(aq::Scale::Indian, 150));
  TEST_ASSERT_EQUAL(150, aq::value(r, aq::Scale::Indian));
  TEST_ASSERT_EQUAL(168, aq::value(r, aq::Scale::Us));
  TEST_ASSERT_EQUAL(92, aq::value(r, aq::Scale::European));
  // the CPCB data rule
  aq::Reading two;
  two.have = true;
  two.pm25 = 40;
  two.pm10 = 60;
  TEST_ASSERT_EQUAL(-1, aq::cpcb_index(two));  // only two pollutants
  aq::Reading nopm;
  nopm.have = true;
  nopm.no2 = 50;
  nopm.o3 = 60;
  nopm.so2 = 20;
  TEST_ASSERT_EQUAL(-1, aq::cpcb_index(nopm));  // no PM
}

void test_categories_per_scale() {
  using S = aq::Scale;
  TEST_ASSERT_EQUAL_STRING("Good", aq::category(S::Us, 42));
  TEST_ASSERT_EQUAL_STRING("Moderate", aq::category(S::Us, 51));
  TEST_ASSERT_EQUAL_STRING("Sensitive groups", aq::category(S::Us, 101));
  TEST_ASSERT_EQUAL_STRING("Unhealthy", aq::category(S::Us, 151));
  TEST_ASSERT_EQUAL_STRING("Very unhealthy", aq::category(S::Us, 201));
  TEST_ASSERT_EQUAL_STRING("Hazardous", aq::category(S::Us, 301));
  TEST_ASSERT_EQUAL_STRING("Good", aq::category(S::Indian, 50));
  TEST_ASSERT_EQUAL_STRING("Satisfactory", aq::category(S::Indian, 51));
  TEST_ASSERT_EQUAL_STRING("Moderate", aq::category(S::Indian, 101));
  TEST_ASSERT_EQUAL_STRING("Poor", aq::category(S::Indian, 201));
  TEST_ASSERT_EQUAL_STRING("Very poor", aq::category(S::Indian, 301));
  TEST_ASSERT_EQUAL_STRING("Severe", aq::category(S::Indian, 401));
  TEST_ASSERT_EQUAL_STRING("Good", aq::category(S::European, 20));
  TEST_ASSERT_EQUAL_STRING("Fair", aq::category(S::European, 21));
  TEST_ASSERT_EQUAL_STRING("Moderate", aq::category(S::European, 41));
  TEST_ASSERT_EQUAL_STRING("Poor", aq::category(S::European, 61));
  TEST_ASSERT_EQUAL_STRING("Very poor", aq::category(S::European, 81));
  TEST_ASSERT_EQUAL_STRING("Extremely poor", aq::category(S::European, 101));
  TEST_ASSERT_EQUAL(S::Us, aq::scale_from_key(nullptr));
  TEST_ASSERT_EQUAL(S::Us, aq::scale_from_key("zzz"));
  TEST_ASSERT_EQUAL(S::Indian, aq::scale_from_key("in"));
  TEST_ASSERT_EQUAL(S::European, aq::scale_from_key("eu"));
}

void test_format_line() {
  aq::Reading r;
  TEST_ASSERT_TRUE(aq::parse_air(kAir, strlen(kAir), r));
  char b[96];
  aq::format_line(r, aq::Scale::Us, b, sizeof b);
  // dominant = highest CPCB sub-index: O3 62 -> 62 beats PM10 18, NO2 14.2, PM2.5 10.4
  TEST_ASSERT_EQUAL_STRING("AQI 42 \xC2\xB7 Good \xC2\xB7 O3", b);
  aq::format_line(r, aq::Scale::European, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("AQI 25 \xC2\xB7 Fair \xC2\xB7 O3", b);
  aq::format_line(r, aq::Scale::Indian, b, sizeof b);  // estimate: O3 62 -> 62
  TEST_ASSERT_EQUAL_STRING("AQI 62 est. \xC2\xB7 Satisfactory \xC2\xB7 O3", b);
  aq::Reading none;
  aq::format_line(none, aq::Scale::Us, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("AQI -", b);
  aq::Reading eu_only;
  eu_only.have = true;
  eu_only.eu = 30;
  aq::format_line(eu_only, aq::Scale::Us, b, sizeof b);  // US value missing
  TEST_ASSERT_EQUAL_STRING("AQI -", b);
  aq::format_line(eu_only, aq::Scale::Indian, b, sizeof b);  // too few pollutants for CPCB
  TEST_ASSERT_EQUAL_STRING("AQI -", b);
  aq::format_line(eu_only, aq::Scale::European, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("AQI 30 \xC2\xB7 Fair", b);
}

// ---------------------------------------------------------------- file
void test_weather_json_round_trip_and_old_files() {
  const om::Weather w = full_weather();
  TEST_ASSERT_TRUE(om::save_weather(w));
  std::string raw;
  TEST_ASSERT_TRUE(get("/data/weather.json", raw));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "\"sr\":\"06:58\",\"ss\":\"17:21\""));
  TEST_ASSERT_NOT_NULL(strstr(raw.c_str(), "\"aq\":{\"us\":42,\"eu\":25,\"pm25\":10.4,"));
  om::Weather back;
  TEST_ASSERT_TRUE(om::load_weather(back));
  TEST_ASSERT_EQUAL(6 * 60 + 58, back.days[0].sunrise);
  TEST_ASSERT_EQUAL(17 * 60 + 21, back.days[0].sunset);
  TEST_ASSERT_EQUAL(-1, back.days[5].sunrise);
  TEST_ASSERT_EQUAL(17 * 60 + 16, back.days[5].sunset);
  TEST_ASSERT_TRUE(back.aq.have);
  TEST_ASSERT_EQUAL(42, back.aq.us);
  TEST_ASSERT_EQUAL(25, back.aq.eu);
  NEAR(10.4, back.aq.pm25, 0.01);
  NEAR(180.0, back.aq.co, 0.01);
  TEST_ASSERT_EQUAL_STRING(om::weather_json(w).c_str(), om::weather_json(back).c_str());
  // Unit conversion leaves sun and air alone.
  const om::Weather us = om::convert(back, true);
  TEST_ASSERT_EQUAL(6 * 60 + 58, us.days[0].sunrise);
  TEST_ASSERT_EQUAL(42, us.aq.us);
  // An older file (no sr / ss / aq) loads with "unknown".
  put("/data/weather.json",
      "{\"v\":1,\"place\":\"Lisbon\",\"lat\":38.72,\"lon\":-9.14,\"fetched\":1794560100,\"units\":\"metric\","
      "\"now\":{\"t\":18.2,\"code\":3},\"days\":[{\"d\":\"2026-11-13\",\"code\":61,\"hi\":19,\"lo\":12,\"pop\":70,\"wind\":22}]}");
  om::Weather old;
  TEST_ASSERT_TRUE(om::load_weather(old));
  TEST_ASSERT_EQUAL(-1, old.days[0].sunrise);
  TEST_ASSERT_EQUAL(-1, old.days[0].sunset);
  TEST_ASSERT_FALSE(old.aq.have);
  // A Harbor-pushed file with the new fields.
  put("/data/weather.json",
      "{\"v\":1,\"place\":\"Pune\",\"lat\":18.5,\"lon\":73.8,\"fetched\":1794560100,\"units\":\"metric\","
      "\"now\":{\"t\":28.0,\"code\":1},\"days\":[{\"d\":\"2026-11-13\",\"code\":1,\"hi\":31,\"lo\":18,\"pop\":0,\"wind\":9,"
      "\"sr\":\"06:35\",\"ss\":\"18:01\"}],\"aq\":{\"us\":155,\"pm25\":62.5,\"pm10\":120.0}}");
  TEST_ASSERT_TRUE(om::load_weather(old));
  TEST_ASSERT_EQUAL(6 * 60 + 35, old.days[0].sunrise);
  TEST_ASSERT_EQUAL(155, old.aq.us);
  TEST_ASSERT_EQUAL(-1, old.aq.eu);
  TEST_ASSERT_TRUE(old.aq.no2 < 0);
}

// ---------------------------------------------------------------- network
void test_refresh_fetches_air_and_survives_its_failure() {
  const om::Place p = lisbon();
  fx_add(om::forecast_url(p, false), kForecast);
  fx_add(aq::air_url(p.lat, p.lon), kAir);
  fx_flush();
  join_wifi();
  om::Weather w;
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w));
  TEST_ASSERT_TRUE(w.aq.have);
  TEST_ASSERT_EQUAL(42, w.aq.us);
  om::Weather saved;
  TEST_ASSERT_TRUE(om::load_weather(saved));
  TEST_ASSERT_EQUAL(42, saved.aq.us);
  TEST_ASSERT_EQUAL(6 * 60 + 58, saved.days[0].sunrise);
  // AQI answers 500 (an hour later: a younger reading would be reused): weather is still saved, AQI is "-"
  hal::clock::set(T0 + 3601);
  fx_add(aq::air_url(p.lat, p.lon), "oops", 500);
  fx_flush();
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w));
  TEST_ASSERT_FALSE(w.aq.have);
  TEST_ASSERT_TRUE(om::load_weather(saved));
  TEST_ASSERT_FALSE(saved.aq.have);
  TEST_ASSERT_EQUAL(6, saved.n);
  // AQI garbage, and an AQI body over the cap
  fx_add(aq::air_url(p.lat, p.lon), "<html>");
  fx_flush();
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w));
  TEST_ASSERT_FALSE(w.aq.have);
  fx_add(aq::air_url(p.lat, p.lon), std::string(aq::kMaxDoc + 10, ' '));
  fx_flush();
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w));
  TEST_ASSERT_FALSE(w.aq.have);
  // AQI not served at all (offline): same
  g_fx.clear();
  fx_add(om::forecast_url(p, false), kForecast);
  fx_flush();
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w));
  TEST_ASSERT_FALSE(w.aq.have);
  aq::Reading r;
  TEST_ASSERT_FALSE(aq::fetch(p.lat, p.lon, r));
}

void test_aqi_fetched_at_most_once_an_hour() {
  const om::Place p = lisbon();
  fx_add(om::forecast_url(p, false), kForecast);
  fx_add(aq::air_url(p.lat, p.lon), kAir);
  fx_flush();
  join_wifi();
  om::Weather w;
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w));
  TEST_ASSERT_EQUAL(42, w.aq.us);
  TEST_ASSERT_EQUAL(T0, (long)w.aq.at);
  // 30 minutes later the AQI service would answer differently; the cached reading is carried over (quiet-wake path too)
  fx_add(aq::air_url(p.lat, p.lon), kAirDelhi);
  fx_flush();
  hal::clock::set(T0 + 1800);
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w));
  TEST_ASSERT_EQUAL(42, w.aq.us);
  om::Weather saved;
  TEST_ASSERT_TRUE(om::load_weather(saved));
  TEST_ASSERT_EQUAL(42, saved.aq.us);
  TEST_ASSERT_EQUAL(T0, (long)saved.aq.at);  // timestamp survives the file round trip
  // past the hour it is fetched again
  hal::clock::set(T0 + 3601);
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(p, false, w));
  TEST_ASSERT_EQUAL(168, w.aq.us);
  // another place never reuses it
  om::Place other = p;
  other.lat = 48.85;
  other.lon = 2.35;
  fx_add(om::forecast_url(other, false), kForecast);
  fx_add(aq::air_url(other.lat, other.lon), kAir);
  fx_flush();
  TEST_ASSERT_EQUAL(om::Err::Ok, om::refresh(other, false, w));
  TEST_ASSERT_EQUAL(42, w.aq.us);
}

void test_aqi_values_are_clamped() {
  const char* big = "{\"current\":{\"us_aqi\":123456,\"european_aqi\":1000.4,\"pm2_5\":10.0}}";
  aq::Reading r;
  TEST_ASSERT_TRUE(aq::parse_air(big, strlen(big), r));
  TEST_ASSERT_EQUAL(999, r.us);
  TEST_ASSERT_EQUAL(999, r.eu);
  const char* neg = "{\"current\":{\"us_aqi\":-5,\"pm2_5\":10.0}}";
  TEST_ASSERT_TRUE(aq::parse_air(neg, strlen(neg), r));
  TEST_ASSERT_EQUAL(-1, r.us);
  const std::string file = std::string("{\"v\":1,\"place\":\"X\",\"lat\":1,\"lon\":2,\"fetched\":5,\"units\":\"metric\",\"now\":{\"t\":1,\"code\":0},"
                                       "\"days\":[{\"d\":\"2026-11-13\",\"code\":0,\"hi\":1,\"lo\":0,\"pop\":0,\"wind\":0}],"
                                       "\"aq\":{\"us\":99999,\"eu\":-3,\"pm25\":4}}");
  om::Weather w;
  TEST_ASSERT_TRUE(om::parse_weather_json(file.data(), file.size(), w));
  TEST_ASSERT_EQUAL(999, w.aq.us);
  TEST_ASSERT_EQUAL(-1, w.aq.eu);
}

void test_sun_times_follow_clock_24h() {
  char b[16];
  apps::suninfo::hm(6 * 60 + 58, b, sizeof b);  // clock.24h defaults to off
  TEST_ASSERT_EQUAL_STRING("6:58a", b);
  apps::suninfo::hm(17 * 60 + 21, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("5:21p", b);
  apps::suninfo::hm(0, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("12:00a", b);
  sys::settings::set_bool("clock.24h", true);
  apps::suninfo::hm(6 * 60 + 58, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("06:58", b);
  apps::suninfo::hm(-1, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("-", b);
}

// ---------------------------------------------------------------- screens
void test_weather_app_golden_with_sun_and_air() {
  TEST_ASSERT_TRUE(om::save_weather(full_weather()));
  open_screen();
  sh::weather_screen.draw();
  check_golden("weather_sun_aq");
}

void test_weather_app_golden_air_missing() {
  om::Weather w = full_weather();
  w.aq = aq::Reading();
  TEST_ASSERT_TRUE(om::save_weather(w));
  open_screen();
  sh::weather_screen.draw();
  check_golden("weather_sun_noaq");
}

void test_weather_app_old_file_shows_dashes() {
  put("/data/weather.json",
      "{\"v\":1,\"place\":\"Lisbon\",\"lat\":38.72,\"lon\":-9.14,\"fetched\":1794560100,\"units\":\"metric\","
      "\"now\":{\"t\":18.2,\"code\":3},\"days\":[{\"d\":\"2026-11-13\",\"code\":61,\"hi\":19,\"lo\":12,\"pop\":70,\"wind\":22},"
      "{\"d\":\"2026-11-14\",\"code\":63,\"hi\":17,\"lo\":12,\"pop\":90,\"wind\":31}]}");
  open_screen();
  sh::weather_screen.draw();
  check_golden("weather_old_file");
}

void test_weather_app_indian_scale_golden() {
  om::Weather w = full_weather();
  TEST_ASSERT_TRUE(aq::parse_air(kAirDelhi, strlen(kAirDelhi), w.aq));
  TEST_ASSERT_TRUE(om::save_weather(w));
  sys::settings::set_str("weather.aqi", "in");
  open_screen();
  sh::weather_screen.draw();
  check_golden("weather_aqi_indian");
}

void test_lock_page_goldens() {
  TEST_ASSERT_TRUE(om::save_weather(full_weather()));
  draw_lock();
  check_golden("lock_weather_sun_aq");
  om::Weather w = full_weather();
  w.aq = aq::Reading();
  for (int i = 0; i < w.n; i++) w.days[i].sunrise = w.days[i].sunset = -1;
  TEST_ASSERT_TRUE(om::save_weather(w));
  draw_lock();
  check_golden("lock_weather_noaq");
  w = full_weather();
  TEST_ASSERT_TRUE(aq::parse_air(kAirDelhi, strlen(kAirDelhi), w.aq));
  TEST_ASSERT_TRUE(om::save_weather(w));
  sys::settings::set_str("weather.aqi", "eu");
  draw_lock();
  check_golden("lock_weather_european");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_forecast_parses_sunrise_sunset);
  RUN_TEST(test_air_response_parses);
  RUN_TEST(test_cpcb_subindex_against_published_breakpoints);
  RUN_TEST(test_categories_per_scale);
  RUN_TEST(test_format_line);
  RUN_TEST(test_weather_json_round_trip_and_old_files);
  RUN_TEST(test_refresh_fetches_air_and_survives_its_failure);
  RUN_TEST(test_aqi_fetched_at_most_once_an_hour);
  RUN_TEST(test_aqi_values_are_clamped);
  RUN_TEST(test_sun_times_follow_clock_24h);
  RUN_TEST(test_weather_app_golden_with_sun_and_air);
  RUN_TEST(test_weather_app_golden_air_missing);
  RUN_TEST(test_weather_app_old_file_shows_dashes);
  RUN_TEST(test_weather_app_indian_scale_golden);
  RUN_TEST(test_lock_page_goldens);
  return UNITY_END();
}
