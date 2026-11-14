#include "net/airquality.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "budget.h"
#include "hal/net.h"
#include "net/http_util.h"
#include "sys/perf.h"

namespace net {
namespace airquality {

static_assert(kMaxDoc == budget::AIRQUALITY_MAX_DOC, "airquality document cap matches budget.h");

namespace {

// ponytail: the response is one flat "current" object of numbers, so it is read with a key scan bounded to that object
// instead of a JSON tree; upgrade path: net/jsonfilter or openmeteo's tree if the API ever nests it.
bool find_num(const char* obj, const char* end, const char* key, double* v) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const size_t pl = strlen(pat);
  for (const char* p = obj; p + pl <= end; p++) {
    if (memcmp(p, pat, pl)) continue;
    const char* q = p + pl;
    while (q < end && *q == ' ') q++;
    char buf[32];
    size_t i = 0;
    while (q < end && i < sizeof buf - 1 && (strchr("+-.eE", *q) || (*q >= '0' && *q <= '9'))) buf[i++] = *q++;
    buf[i] = 0;
    if (i == 0) return false;  // null or a string
    char* e = nullptr;
    *v = strtod(buf, &e);
    return e != buf && !*e;
  }
  return false;
}

// Index values are clamped to 0..kMaxAqi (a garbage value must not wrap the int16 or break the line); negative or NaN: not reported.
int16_t clamp_aqi(double v) {
  if (!(v >= 0)) return -1;
  return (int16_t)(v > kMaxAqi ? kMaxAqi : lround(v));
}

struct Bp {
  double c[7];
};
// CPCB breakpoints: concentrations at index 0, 50, 100, 200, 300, 400, 500. The last point is where the scale is capped.
const double kIdx[7] = {0, 50, 100, 200, 300, 400, 500};
const Bp kBp[6] = {
    {{0, 30, 60, 90, 120, 250, 380}},       // PM2.5 (24 h)
    {{0, 50, 100, 250, 350, 430, 510}},     // PM10 (24 h)
    {{0, 40, 80, 180, 280, 400, 520}},      // NO2 (24 h)
    {{0, 50, 100, 168, 208, 748, 1000}},    // O3 (8 h)
    {{0, 40, 80, 380, 800, 1600, 2000}},    // SO2 (24 h)
    {{0, 1, 2, 10, 17, 34, 50}},            // CO (8 h, mg/m3)
};
const char* const kNames[6] = {"PM2.5", "PM10", "NO2", "O3", "SO2", "CO"};

double conc_of(const Reading& r, int i) {  // -1 missing; CO converted to mg/m3
  switch (i) {
    case 0: return r.pm25;
    case 1: return r.pm10;
    case 2: return r.no2;
    case 3: return r.o3;
    case 4: return r.so2;
    default: return r.co < 0 ? -1 : r.co / 1000.0;
  }
}

struct Acc {
  std::string body;
  bool over = false;
};
bool sink(void* ctx, const uint8_t* p, size_t n) {
  Acc* a = (Acc*)ctx;
  if (a->body.size() + n > kMaxDoc) {
    a->over = true;
    return false;
  }
  a->body.append((const char*)p, n);
  return true;
}

}  // namespace

const char* scale_key(Scale s) { return s == Scale::Indian ? "in" : s == Scale::European ? "eu" : "us"; }
Scale scale_from_key(const char* k) {
  if (k && !strcmp(k, "in")) return Scale::Indian;
  if (k && !strcmp(k, "eu")) return Scale::European;
  return Scale::Us;
}
const char* scale_name(Scale s) {
  return s == Scale::Indian ? "Indian AQI (est.)" : s == Scale::European ? "European AQI" : "US AQI";
}

std::string air_url(double lat, double lon) {
  char b[300];
  snprintf(b, sizeof b,
           "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=%.4f&longitude=%.4f"
           "&current=us_aqi,european_aqi,pm2_5,pm10,ozone,nitrogen_dioxide,sulphur_dioxide,carbon_monoxide&timezone=auto",
           lat, lon);
  return b;
}

bool parse_air(const char* json, size_t n, Reading& out) {
  if (!json || n == 0 || n > kMaxDoc) return false;
  sys::perf::Boost boost;
  const char* end = json + n;
  const char* cur = nullptr;
  for (const char* p = json; p + 10 <= end; p++)
    if (!memcmp(p, "\"current\":", 10)) {
      cur = p + 10;
      break;
    }
  if (!cur) return false;
  while (cur < end && *cur == ' ') cur++;
  if (cur >= end || *cur != '{') return false;
  const char* ce = (const char*)memchr(cur, '}', (size_t)(end - cur));
  if (!ce) return false;
  Reading r;
  double v;
  if (find_num(cur, ce, "us_aqi", &v)) r.us = clamp_aqi(v);
  if (find_num(cur, ce, "european_aqi", &v)) r.eu = clamp_aqi(v);
  if (find_num(cur, ce, "pm2_5", &v)) r.pm25 = (float)v;
  if (find_num(cur, ce, "pm10", &v)) r.pm10 = (float)v;
  if (find_num(cur, ce, "ozone", &v)) r.o3 = (float)v;
  if (find_num(cur, ce, "nitrogen_dioxide", &v)) r.no2 = (float)v;
  if (find_num(cur, ce, "sulphur_dioxide", &v)) r.so2 = (float)v;
  if (find_num(cur, ce, "carbon_monoxide", &v)) r.co = (float)v;
  r.have = r.us >= 0 || r.eu >= 0 || r.pm25 >= 0 || r.pm10 >= 0 || r.o3 >= 0 || r.no2 >= 0 || r.so2 >= 0 || r.co >= 0;
  if (!r.have) return false;
  out = r;
  return true;
}

double cpcb_subindex(int pollutant, double conc) {
  if (pollutant < 0 || pollutant > 5 || conc < 0) return -1;
  const double* c = kBp[pollutant].c;
  if (conc >= c[6]) return 500;
  for (int i = 1; i < 7; i++)
    if (conc <= c[i]) return kIdx[i - 1] + (kIdx[i] - kIdx[i - 1]) * (conc - c[i - 1]) / (c[i] - c[i - 1]);
  return 500;
}

// ponytail: CPCB wants 24 h (8 h for O3 / CO) averages and the API only gives the current hour, so this is an estimate from
// the hourly values; upgrade path: request hourly series (past_hours=24) and average them.
int cpcb_index(const Reading& r, const char** dom) {
  int present = 0;
  double best = -1;
  int bi = -1;
  for (int i = 0; i < 6; i++) {
    const double s = cpcb_subindex(i, conc_of(r, i));
    if (s < 0) continue;
    present++;
    if (s > best) best = s, bi = i;
  }
  if (present < 3 || (conc_of(r, 0) < 0 && conc_of(r, 1) < 0)) {
    if (dom) *dom = "";
    return -1;
  }
  if (dom) *dom = kNames[bi];
  return (int)lround(best);
}

// ponytail: the dominant pollutant is always picked by CPCB sub-index, also when the US or European scale is shown (those two
// indices come from the API without a per-pollutant breakdown); upgrade path: request the per-pollutant US / EU sub-indices.
const char* dominant(const Reading& r) {
  double best = -1;
  int bi = -1;
  for (int i = 0; i < 6; i++) {
    const double s = cpcb_subindex(i, conc_of(r, i));
    if (s > best) best = s, bi = i;
  }
  return bi < 0 ? "" : kNames[bi];
}

int value(const Reading& r, Scale s) {
  if (s == Scale::Us) return r.us;
  if (s == Scale::European) return r.eu;
  return cpcb_index(r);
}

const char* category(Scale s, int v) {
  if (v < 0) return "";
  if (s == Scale::Us) {
    if (v <= 50) return "Good";
    if (v <= 100) return "Moderate";
    if (v <= 150) return "Sensitive groups";
    if (v <= 200) return "Unhealthy";
    if (v <= 300) return "Very unhealthy";
    return "Hazardous";
  }
  if (s == Scale::Indian) {
    if (v <= 50) return "Good";
    if (v <= 100) return "Satisfactory";
    if (v <= 200) return "Moderate";
    if (v <= 300) return "Poor";
    if (v <= 400) return "Very poor";
    return "Severe";
  }
  if (v <= 20) return "Good";
  if (v <= 40) return "Fair";
  if (v <= 60) return "Moderate";
  if (v <= 80) return "Poor";
  if (v <= 100) return "Very poor";
  return "Extremely poor";
}

void format_line(const Reading& r, Scale s, char* out, size_t cap) {
  const int v = r.have ? value(r, s) : -1;
  if (v < 0) {
    snprintf(out, cap, "AQI -");
    return;
  }
  const char* dom = dominant(r);
  snprintf(out, cap, "AQI %d%s \xC2\xB7 %s%s%s", v, s == Scale::Indian ? " est." : "", category(s, v), dom[0] ? " \xC2\xB7 " : "", dom);
}

bool fetch(double lat, double lon, Reading& out, int* http_status) {
  if (http_status) *http_status = 0;
  const std::string url = air_url(lat, lon);
  if (!is_http_url(url.c_str())) return false;
  Acc acc;
  hal::net::Req rq = {};
  rq.method = "GET";
  rq.url = url.c_str();
  const int st = hal::net::http(rq, sink, &acc, kMaxDoc + 1);
  if (http_status) *http_status = st;
  if (acc.over || st != 200) return false;
  return parse_air(acc.body.data(), acc.body.size(), out);
}

}  // namespace airquality
}  // namespace net
