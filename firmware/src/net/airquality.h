// Air quality (Weather app, weather lock page, /data/weather.json "aq" block). Open-Meteo Air Quality API, no key:
//   https://air-quality-api.open-meteo.com/v1/air-quality?latitude=..&longitude=..&current=us_aqi,european_aqi,pm2_5,...
// One small "current" object is read; the response is capped (kMaxDoc) and the request rides the HAL's 3 s connect /
// read timeout, so a dead AQI service costs one short wait and weather still shows (AQI is "-").
//
// Three scales: US AQI and the European index come straight from the API; the Indian index (CPCB) is computed here from
// the pollutant concentrations with the CPCB breakpoints and is only an ESTIMATE (CPCB wants 24 h / 8 h averages, the
// API gives the current hour). Portable.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

namespace net {
namespace airquality {

constexpr int kMaxAqi = 999;           // US / European values from the API or a file are clamped to 0..kMaxAqi
constexpr int64_t kCacheS = 3600;      // AQI is fetched at most once an hour (openmeteo::refresh reuses a younger reading)
constexpr int64_t kCacheSlackS = 45;  // a reading this much under kCacheS still counts as due: the hourly wake comes a few seconds before the last one finished
constexpr size_t kMaxDoc = 8 * 1024;  // an air-quality response (about 600 bytes) bigger than this is refused

enum class Scale : uint8_t { Us, Indian, European };
const char* scale_key(Scale s);        // "us" | "in" | "eu"  (settings key weather.aqi)
Scale scale_from_key(const char* k);   // anything unknown: Us
const char* scale_name(Scale s);       // "US AQI" | "Indian AQI (est.)" | "European AQI"

// Concentrations in ug/m3 (CO too); negative = not reported. us / eu: -1 = not reported.
struct Reading {
  bool have = false;  // any field present
  int64_t at = 0;     // unix time the reading was fetched (0 = unknown); drives the once-an-hour fetch cache
  int16_t us = -1, eu = -1;
  float pm25 = -1, pm10 = -1, o3 = -1, no2 = -1, so2 = -1, co = -1;
};

std::string air_url(double lat, double lon);
bool parse_air(const char* json, size_t n, Reading& out);  // false: not an Open-Meteo "current" block at all

// CPCB (Indian) index estimate: the worst sub-index over the pollutants present, 0..500. -1 when fewer than three
// pollutants are present or neither PM2.5 nor PM10 is (the CPCB rule). `dominant`, when given, gets the pollutant name.
int cpcb_index(const Reading& r, const char** dominant = nullptr);
// Sub-index of one pollutant for the CPCB scale: id 0 PM2.5, 1 PM10, 2 NO2, 3 O3, 4 SO2, 5 CO (CO in mg/m3). Linear
// between the published breakpoints, capped at 500. Exposed for tests.
double cpcb_subindex(int pollutant, double conc);

// Value on the chosen scale (-1 when unavailable) and its category word, per scale.
int value(const Reading& r, Scale s);
const char* category(Scale s, int v);
// Pollutant with the highest CPCB sub-index among those reported ("PM2.5", "PM10", "NO2", "O3", "SO2", "CO"), or "".
const char* dominant(const Reading& r);
// "AQI 42 \xC2\xB7 Good \xC2\xB7 PM2.5", "AQI 74 est. ...", or "AQI -" when the scale has no value.
void format_line(const Reading& r, Scale s, char* out, size_t cap);

// GET the current air quality. false on any failure (offline, status, garbage, too large); out is left untouched.
bool fetch(double lat, double lon, Reading& out, int* http_status = nullptr);

}  // namespace airquality
}  // namespace net
