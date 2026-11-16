// Open-Meteo client (plan 3.2 weather.json / place.json, Phase 7 task 7C). No API key: the forecast and geocoding
// endpoints are public. Everything here is portable: hal::net, hal::fs, hal::clock and portable modules only.
//
//  - /data/weather.json (schema in plan 3.2) is both what a refresh writes and what Harbor pushes over BLE, so the
//    Weather app reads one format and works with Wi-Fi off.
//  - Several cities (up to 5): net/cities.h. /data/cities.json holds the list, each city has its own forecast cache;
//    weather.json / place.json are the old single-city files, still read (migration) and still what Harbor writes.
//  - /data/place.json {"v":1,"name":"Lisbon","lat":38.72,"lon":-9.14,"q":"lisbon"}: the chosen place. Harbor writes
//    name/lat/lon (the key "place" is accepted for "name"); "q" is the city text a search was made for.
//  - All JSON parsing holds a sys::perf::Boost (CPU 240 MHz while it runs).
//  - Newer files also carry per-day "sr"/"ss" ("06:58" local) and an "aq" block (airquality.h); older files without
//    them still load and show "-".
//  - Units: "metric" (C, km/h) or "us" (F, mph). The file records the units it was fetched in; the app converts
//    for display when the setting changed since.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

#include "net/airquality.h"

namespace net {
namespace openmeteo {

constexpr int kDays = 6;
constexpr size_t kMaxDoc = 64 * 1024;           // responses and files bigger than this are refused
constexpr int64_t kStaleAfterS = 12 * 3600;     // plan: stale banner after 12 h
constexpr const char* kWeatherPath = "/data/weather.json";
constexpr const char* kPlacePath = "/data/place.json";

struct Place {
  char name[48] = {0};
  double lat = 0, lon = 0;
  char q[48] = {0};  // the search text this place came from ("" when pushed from Harbor)
};

struct Day {
  char d[11] = {0};  // "YYYY-MM-DD"
  int code = 0;      // WMO
  int hi = 0, lo = 0, pop = 0, wind = 0;
  int16_t sunrise = -1, sunset = -1;  // local minutes since midnight; -1 = not known (older file, or not reported)
};

struct Weather {
  Place place;
  int64_t fetched = 0;  // unix seconds, 0 = unknown
  bool us = false;      // units the numbers are in
  double t = 0;         // current temperature
  int now_code = 0;
  int n = 0;
  Day days[kDays];
  airquality::Reading aq;  // aq.have == false: not known ("AQI -")
};

enum class Err : uint8_t { Ok, Offline, Http, BadJson, TooLarge, NotFound, NoPlace, Io };
const char* message(Err e);  // user-facing line

// ---- WMO weather codes ----
const char* wmo_label(int code);  // "Light rain"; "Unknown" for a code outside the table
const char* wmo_icon(int code);   // gfx icon name from the weather set (sun, cloud-sun, cloud, fog, rain, snow, thunder)

// ---- units ----
double to_f(double c);
int to_mph(int kmh);
// Copies w and converts its numbers to the requested units (no-op when already there).
Weather convert(const Weather& w, bool us);

// ---- URLs ----
std::string forecast_url(const Place& p, bool us);
std::string search_url(const char* city);  // geocoding, one result
std::string search_many_url(const char* city, int count);  // geocoding, up to `count` results (Weather > Add city)

// One geocoding result for the "Add city" picker: the place and a second line ("Maharashtra, India").
constexpr int kMaxHits = 5;
struct Hit {
  Place place;
  char sub[56] = {0};
};

// ---- parsing / (de)serialisation; every one holds a perf::Boost ----
bool parse_forecast(const char* json, size_t n, const Place& place, bool us, int64_t fetched, Weather& out);
bool parse_search(const char* json, size_t n, Place& out);  // first result
bool parse_weather_json(const char* json, size_t n, Weather& out);  // /data/weather.json
bool parse_place_json(const char* json, size_t n, Place& out);
int parse_search_all(const char* json, size_t n, Hit* out, int max);  // results found (0: none / not a geocoding answer)
std::string weather_json(const Weather& w);
std::string place_json(const Place& p);

// ---- card files ----
// One forecast file by path (the primitives under the city-aware calls in net/cities.h).
bool load_weather_file(const char* path, Weather& out);
bool save_weather_file(const char* path, const Weather& w);
// The CURRENT city's forecast / place (net/cities.h: the city list, the per-city caches and the old single-city files).
// Defined in net/cities.cpp.
bool load_weather(Weather& out);  // false: missing, corrupt or wrong version
bool save_weather(const Weather& w);
bool load_place(Place& out);
bool save_place(const Place& p);
// The cached forecast of one place (its own cache file, or the old /data/weather.json when that is the same place and newer).
bool load_weather_for(const Place& p, Weather& out);

// True when the forecast is older than 12 h. now <= 0 (clock unset) or fetched <= 0: not stale (unknown).
bool stale(const Weather& w, int64_t now);

// ---- network (the caller holds the radio and has joined) ----
// City search: GET the geocoding API, first result. Saves nothing. NotFound when there are no results.
Err search_city(const char* city, Place& out, int* http_status = nullptr);
// Same, up to `max` (<= kMaxHits) results into `hits`; *count gets the number found. Saves nothing.
Err search_cities(const char* city, Hit* hits, int max, int* count, int* http_status = nullptr);
// GET the forecast for `place` (plus air quality, at most hourly), save it as that place's forecast (save_weather).
Err refresh(const Place& place, bool us, Weather& out, int* http_status = nullptr);

}  // namespace openmeteo
}  // namespace net
