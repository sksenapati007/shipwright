#include "net/openmeteo.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "net/cities.h"
#include "net/http_util.h"
#include "sys/fsutil.h"
#include "sys/perf.h"

namespace net {
namespace openmeteo {

namespace {

// ---- a tiny JSON tree ----
// ponytail: a whole-document tree on the heap (documents are 64 KB or less, depth 12), upgrade path: the streaming
// reader in net/jsonfilter if a response ever outgrows that.
struct J {
  enum T : uint8_t { Null, Bool, Num, Str, Arr, Obj } t = Null;
  double n = 0;
  std::string s;
  std::vector<J> a;               // Arr elements, or Obj values
  std::vector<std::string> keys;  // Obj keys, parallel to a

  const J* get(const char* k) const {
    if (t != Obj) return nullptr;
    for (size_t i = 0; i < keys.size(); i++)
      if (keys[i] == k) return &a[i];
    return nullptr;
  }
};

constexpr int kMaxDepth = 12;

struct Parser {
  const char* p;
  const char* end;
  bool ok = true;

  void ws() {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
  }
  bool lit(const char* w) {
    const size_t n = strlen(w);
    if ((size_t)(end - p) >= n && !memcmp(p, w, n)) {
      p += n;
      return true;
    }
    return false;
  }
  static void utf8(std::string& s, uint32_t c) {
    if (c < 0x80) s += (char)c;
    else if (c < 0x800) {
      s += (char)(0xC0 | (c >> 6));
      s += (char)(0x80 | (c & 63));
    } else if (c < 0x10000) {
      s += (char)(0xE0 | (c >> 12));
      s += (char)(0x80 | ((c >> 6) & 63));
      s += (char)(0x80 | (c & 63));
    } else {
      s += (char)(0xF0 | (c >> 18));
      s += (char)(0x80 | ((c >> 12) & 63));
      s += (char)(0x80 | ((c >> 6) & 63));
      s += (char)(0x80 | (c & 63));
    }
  }
  bool hex4(uint32_t* v) {
    if (end - p < 4) return false;
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) {
      const char c = p[i];
      r <<= 4;
      if (c >= '0' && c <= '9') r |= (uint32_t)(c - '0');
      else if (c >= 'a' && c <= 'f') r |= (uint32_t)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') r |= (uint32_t)(c - 'A' + 10);
      else return false;
    }
    p += 4;
    *v = r;
    return true;
  }
  bool str(std::string& out) {
    if (p >= end || *p != '"') return false;
    p++;
    while (p < end) {
      const unsigned char c = (unsigned char)*p++;
      if (c == '"') return true;
      if (c < 0x20) return false;
      if (c != '\\') {
        out += (char)c;
        continue;
      }
      if (p >= end) return false;
      const char e = *p++;
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          uint32_t u;
          if (!hex4(&u)) return false;
          if (u >= 0xD800 && u < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            const char* save = p;
            p += 2;
            uint32_t lo;
            if (hex4(&lo) && lo >= 0xDC00 && lo < 0xE000) u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
            else p = save;
          }
          utf8(out, u);
          break;
        }
        default: return false;
      }
    }
    return false;
  }
  bool value(J& v, int depth) {
    if (depth > kMaxDepth) return false;
    ws();
    if (p >= end) return false;
    const char c = *p;
    if (c == '{') {
      p++;
      v.t = J::Obj;
      ws();
      if (p < end && *p == '}') return p++, true;
      for (;;) {
        ws();
        std::string k;
        if (!str(k)) return false;
        ws();
        if (p >= end || *p != ':') return false;
        p++;
        J child;
        if (!value(child, depth + 1)) return false;
        v.keys.push_back(std::move(k));
        v.a.push_back(std::move(child));
        ws();
        if (p < end && *p == ',') {
          p++;
          continue;
        }
        if (p < end && *p == '}') return p++, true;
        return false;
      }
    }
    if (c == '[') {
      p++;
      v.t = J::Arr;
      ws();
      if (p < end && *p == ']') return p++, true;
      for (;;) {
        J child;
        if (!value(child, depth + 1)) return false;
        v.a.push_back(std::move(child));
        ws();
        if (p < end && *p == ',') {
          p++;
          continue;
        }
        if (p < end && *p == ']') return p++, true;
        return false;
      }
    }
    if (c == '"') {
      v.t = J::Str;
      return str(v.s);
    }
    if (lit("true")) return v.t = J::Bool, v.n = 1, true;
    if (lit("false")) return v.t = J::Bool, v.n = 0, true;
    if (lit("null")) return v.t = J::Null, true;
    if (c == '-' || (c >= '0' && c <= '9')) {
      char buf[40];
      size_t i = 0;
      while (p < end && i < sizeof buf - 1 && (strchr("+-.eE", *p) || (*p >= '0' && *p <= '9'))) buf[i++] = *p++;
      buf[i] = 0;
      char* e = nullptr;
      v.n = strtod(buf, &e);
      if (e == buf || *e) return false;
      v.t = J::Num;
      return true;
    }
    return false;
  }
};

bool parse(const char* json, size_t n, J& out) {
  if (!json || n == 0 || n > kMaxDoc) return false;
  Parser ps{json, json + n};
  if (!ps.value(out, 0)) return false;
  ps.ws();
  return ps.p == ps.end;
}

bool num_of(const J* j, double* v) {
  if (!j || j->t != J::Num) return false;
  *v = j->n;
  return true;
}
int rnd(double v) { return (int)lround(v); }
// Element i of a numeric array; null / missing = fallback.
double at_or(const J* arr, size_t i, double fallback) {
  if (!arr || arr->t != J::Arr || i >= arr->a.size() || arr->a[i].t != J::Num) return fallback;
  return arr->a[i].n;
}
// Copies s into out (cap bytes), cutting on a UTF-8 boundary.
void copy_utf8(char* out, size_t cap, const std::string& s) {
  size_t n = s.size() < cap - 1 ? s.size() : cap - 1;
  while (n > 0 && n < s.size() && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
  memcpy(out, s.data(), n);
  out[n] = 0;
}
// "2026-11-13T06:58" or "06:58" to minutes since midnight; -1 when it is not one.
int hm_minutes(const std::string& s) {
  const size_t t = s.find('T');
  const char* p = s.c_str() + (t == std::string::npos ? 0 : t + 1);
  if (strlen(p) < 5 || p[2] != ':') return -1;
  for (int i : {0, 1, 3, 4})
    if (p[i] < '0' || p[i] > '9') return -1;
  const int h = (p[0] - '0') * 10 + (p[1] - '0'), m = (p[3] - '0') * 10 + (p[4] - '0');
  return h < 24 && m < 60 ? h * 60 + m : -1;
}
int hm_at(const J* arr, size_t i) {
  if (!arr || arr->t != J::Arr || i >= arr->a.size() || arr->a[i].t != J::Str) return -1;
  return hm_minutes(arr->a[i].s);
}
void hm_text(int m, char* out, size_t cap) { snprintf(out, cap, "%02d:%02d", m / 60, m % 60); }
bool date_ok(const std::string& s) {
  if (s.size() != 10) return false;
  for (int i = 0; i < 10; i++) {
    if (i == 4 || i == 7) {
      if (s[i] != '-') return false;
    } else if (s[i] < '0' || s[i] > '9') return false;
  }
  return true;
}
std::string esc(const char* s) {
  std::string o;
  for (; *s; s++) {
    const unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') {
      o += '\\';
      o += (char)c;
    } else if (c < 0x20) {
      char b[8];
      snprintf(b, sizeof b, "\\u%04x", c);
      o += b;
    } else o += (char)c;
  }
  return o;
}
std::string urlenc(const char* s) {
  std::string o;
  for (; *s; s++) {
    const unsigned char c = (unsigned char)*s;
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.' || c == '~') {
      o += (char)c;
    } else {
      char b[4];
      snprintf(b, sizeof b, "%%%02X", c);
      o += b;
    }
  }
  return o;
}

struct Acc {
  std::string body;
  bool over = false;
};
bool acc_sink(void* ctx, const uint8_t* p, size_t n) {
  Acc* a = (Acc*)ctx;
  if (a->body.size() + n > kMaxDoc) {
    a->over = true;
    return false;
  }
  a->body.append((const char*)p, n);
  return true;
}

// GET into a string. Returns Ok, or the failure.
Err get(const std::string& url, std::string& body, int* http_status) {
  if (http_status) *http_status = 0;
  if (!is_http_url(url.c_str())) return Err::Offline;
  Acc acc;
  hal::net::Req rq = {};
  rq.method = "GET";
  rq.url = url.c_str();
  const int st = hal::net::http(rq, acc_sink, &acc, kMaxDoc + 1);
  if (http_status) *http_status = st;
  if (acc.over || st == -3) return Err::TooLarge;
  if (st < 0) return Err::Offline;
  if (st != 200) return Err::Http;
  body.swap(acc.body);
  return Err::Ok;
}

struct Wmo {
  int code;
  const char* label;
  const char* icon;
};
const Wmo kWmo[] = {
    {0, "Clear sky", "sun"},
    {1, "Mainly clear", "cloud-sun"},
    {2, "Partly cloudy", "cloud-sun"},
    {3, "Overcast", "cloud"},
    {45, "Fog", "fog"},
    {48, "Rime fog", "fog"},
    {51, "Light drizzle", "rain"},
    {53, "Drizzle", "rain"},
    {55, "Heavy drizzle", "rain"},
    {56, "Freezing drizzle", "rain"},
    {57, "Heavy freezing drizzle", "rain"},
    {61, "Light rain", "rain"},
    {63, "Rain", "rain"},
    {65, "Heavy rain", "rain"},
    {66, "Freezing rain", "rain"},
    {67, "Heavy freezing rain", "rain"},
    {71, "Light snow", "snow"},
    {73, "Snow", "snow"},
    {75, "Heavy snow", "snow"},
    {77, "Snow grains", "snow"},
    {80, "Light showers", "rain"},
    {81, "Showers", "rain"},
    {82, "Heavy showers", "rain"},
    {85, "Snow showers", "snow"},
    {86, "Heavy snow showers", "snow"},
    {95, "Thunderstorm", "thunder"},
    {96, "Thunderstorm, hail", "thunder"},
    {99, "Severe thunderstorm", "thunder"},
};
const Wmo* wmo(int code) {
  for (const Wmo& w : kWmo)
    if (w.code == code) return &w;
  return nullptr;
}

}  // namespace

const char* message(Err e) {
  switch (e) {
    case Err::Ok: return "";
    case Err::Offline: return "Could not reach the weather service";
    case Err::Http: return "Weather service error";
    case Err::BadJson: return "The forecast was not understood";
    case Err::TooLarge: return "The forecast was too large";
    case Err::NotFound: return "No place with that name";
    case Err::NoPlace: return "No place set";
    case Err::Io: return "Could not save the forecast";
  }
  return "";
}

const char* wmo_label(int code) {
  const Wmo* w = wmo(code);
  return w ? w->label : "Unknown";
}
const char* wmo_icon(int code) {
  const Wmo* w = wmo(code);
  return w ? w->icon : "cloud";
}

double to_f(double c) { return c * 9.0 / 5.0 + 32.0; }
int to_mph(int kmh) { return rnd(kmh * 0.621371); }

Weather convert(const Weather& w, bool us) {
  Weather o = w;
  if (w.us == us) return o;
  o.us = us;
  if (us) {
    o.t = to_f(w.t);
    for (int i = 0; i < w.n; i++) {
      o.days[i].hi = rnd(to_f(w.days[i].hi));
      o.days[i].lo = rnd(to_f(w.days[i].lo));
      o.days[i].wind = to_mph(w.days[i].wind);
    }
  } else {
    o.t = (w.t - 32.0) * 5.0 / 9.0;
    for (int i = 0; i < w.n; i++) {
      o.days[i].hi = rnd((w.days[i].hi - 32) * 5.0 / 9.0);
      o.days[i].lo = rnd((w.days[i].lo - 32) * 5.0 / 9.0);
      o.days[i].wind = rnd(w.days[i].wind / 0.621371);
    }
  }
  return o;
}

std::string forecast_url(const Place& p, bool us) {
  char b[440];
  snprintf(b, sizeof b,
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,weather_code"
           "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,wind_speed_10m_max,sunrise,sunset"
           "&forecast_days=%d&timezone=auto%s",
           p.lat, p.lon, kDays, us ? "&temperature_unit=fahrenheit&wind_speed_unit=mph" : "");
  return b;
}

std::string search_url(const char* city) {
  return std::string("https://geocoding-api.open-meteo.com/v1/search?name=") + urlenc(city ? city : "") +
         "&count=1&language=en&format=json";
}

std::string search_many_url(const char* city, int count) {
  if (count < 1) count = 1;
  if (count > kMaxHits) count = kMaxHits;
  char b[16];
  snprintf(b, sizeof b, "%d", count);
  return std::string("https://geocoding-api.open-meteo.com/v1/search?name=") + urlenc(city ? city : "") + "&count=" + b +
         "&language=en&format=json";
}

bool parse_forecast(const char* json, size_t n, const Place& place, bool us, int64_t fetched, Weather& out) {
  sys::perf::Boost boost;
  J root;
  if (!parse(json, n, root) || root.t != J::Obj) return false;
  const J* daily = root.get("daily");
  if (!daily || daily->t != J::Obj) return false;
  const J* time = daily->get("time");
  if (!time || time->t != J::Arr || time->a.empty()) return false;
  Weather w;
  w.place = place;
  w.fetched = fetched;
  w.us = us;
  const J* code = daily->get("weather_code");
  const J* hi = daily->get("temperature_2m_max");
  const J* lo = daily->get("temperature_2m_min");
  const J* pop = daily->get("precipitation_probability_max");
  const J* wind = daily->get("wind_speed_10m_max");
  const J* sunrise = daily->get("sunrise");
  const J* sunset = daily->get("sunset");
  for (size_t i = 0; i < time->a.size() && w.n < kDays; i++) {
    if (time->a[i].t != J::Str || !date_ok(time->a[i].s)) return false;
    double h, l;
    if (!num_of(hi && i < hi->a.size() ? &hi->a[i] : nullptr, &h)) return false;  // a day needs its high and low
    if (!num_of(lo && i < lo->a.size() ? &lo->a[i] : nullptr, &l)) return false;
    Day& d = w.days[w.n++];
    memcpy(d.d, time->a[i].s.c_str(), 11);
    d.code = rnd(at_or(code, i, 0));
    d.hi = rnd(h);
    d.lo = rnd(l);
    d.pop = rnd(at_or(pop, i, 0));
    d.wind = rnd(at_or(wind, i, 0));
    d.sunrise = (int16_t)hm_at(sunrise, i);
    d.sunset = (int16_t)hm_at(sunset, i);
  }
  const J* cur = root.get("current");
  double t;
  if (cur && cur->t == J::Obj && num_of(cur->get("temperature_2m"), &t)) {
    w.t = t;
    double c;
    w.now_code = num_of(cur->get("weather_code"), &c) ? rnd(c) : w.days[0].code;
  } else {
    w.t = w.days[0].hi;  // no current block: today's high stands in
    w.now_code = w.days[0].code;
  }
  out = w;
  return true;
}

bool parse_search(const char* json, size_t n, Place& out) {
  sys::perf::Boost boost;
  J root;
  if (!parse(json, n, root) || root.t != J::Obj) return false;
  const J* res = root.get("results");
  if (!res || res->t != J::Arr || res->a.empty()) return false;
  const J& r = res->a[0];
  double lat, lon;
  const J* name = r.get("name");
  if (r.t != J::Obj || !name || name->t != J::Str || name->s.empty()) return false;
  if (!num_of(r.get("latitude"), &lat) || !num_of(r.get("longitude"), &lon)) return false;
  if (lat < -90 || lat > 90 || lon < -180 || lon > 180) return false;
  Place p;
  copy_utf8(p.name, sizeof p.name, name->s);
  p.lat = lat;
  p.lon = lon;
  out = p;
  return true;
}

int parse_search_all(const char* json, size_t n, Hit* out, int max) {
  sys::perf::Boost boost;
  J root;
  if (!out || max < 1 || !parse(json, n, root) || root.t != J::Obj) return 0;
  const J* res = root.get("results");
  if (!res || res->t != J::Arr) return 0;
  int cnt = 0;
  for (size_t i = 0; i < res->a.size() && cnt < max; i++) {
    const J& r = res->a[i];
    double lat, lon;
    const J* name = r.get("name");
    if (r.t != J::Obj || !name || name->t != J::Str || name->s.empty()) continue;
    if (!num_of(r.get("latitude"), &lat) || !num_of(r.get("longitude"), &lon)) continue;
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180) continue;
    Hit h;
    copy_utf8(h.place.name, sizeof h.place.name, name->s);
    h.place.lat = lat;
    h.place.lon = lon;
    std::string sub;
    const J* a1 = r.get("admin1");
    const J* co = r.get("country");
    if (a1 && a1->t == J::Str) sub = a1->s;
    if (co && co->t == J::Str && !co->s.empty()) sub += (sub.empty() ? "" : ", ") + co->s;
    copy_utf8(h.sub, sizeof h.sub, sub);
    out[cnt++] = h;
  }
  return cnt;
}

bool parse_cities_json(const char* json, size_t n, CityList& out) {
  sys::perf::Boost boost;
  J root;
  if (!parse(json, n, root) || root.t != J::Obj) return false;
  double v;
  if (!num_of(root.get("v"), &v) || rnd(v) != 1) return false;
  const J* arr = root.get("cities");
  if (!arr || arr->t != J::Arr) return false;
  CityList l;
  for (size_t i = 0; i < arr->a.size() && l.n < kMaxCities; i++) {
    const J& c = arr->a[i];
    const J* name = c.get("name");
    Place p;
    if (c.t != J::Obj || !name || name->t != J::Str || name->s.empty()) continue;
    if (!num_of(c.get("lat"), &p.lat) || !num_of(c.get("lon"), &p.lon)) continue;
    if (p.lat < -90 || p.lat > 90 || p.lon < -180 || p.lon > 180) continue;
    copy_utf8(p.name, sizeof p.name, name->s);
    const J* q = c.get("q");
    if (q && q->t == J::Str) copy_utf8(p.q, sizeof p.q, q->s);
    l.c[l.n++] = p;
  }
  if (l.n == 0) return false;
  out = l;
  return true;
}

std::string cities_json(const CityList& l) {
  std::string o = "{\"v\":1,\"cities\":[";
  for (int i = 0; i < l.n; i++) {
    char b[80];
    snprintf(b, sizeof b, "\"lat\":%.4f,\"lon\":%.4f", l.c[i].lat, l.c[i].lon);
    o += std::string(i ? "," : "") + "{\"name\":\"" + esc(l.c[i].name) + "\"," + b + ",\"q\":\"" + esc(l.c[i].q) + "\"}";
  }
  return o + "]}\n";
}

bool parse_weather_json(const char* json, size_t n, Weather& out) {
  sys::perf::Boost boost;
  J root;
  if (!parse(json, n, root) || root.t != J::Obj) return false;
  double v;
  if (!num_of(root.get("v"), &v) || rnd(v) != 1) return false;
  Weather w;
  const J* place = root.get("place");
  if (place && place->t == J::Str) copy_utf8(w.place.name, sizeof w.place.name, place->s);
  num_of(root.get("lat"), &w.place.lat);
  num_of(root.get("lon"), &w.place.lon);
  double f;
  w.fetched = num_of(root.get("fetched"), &f) ? (int64_t)f : 0;
  const J* units = root.get("units");
  w.us = units && units->t == J::Str && units->s == "us";
  const J* now = root.get("now");
  if (now && now->t == J::Obj) {
    num_of(now->get("t"), &w.t);
    double c;
    w.now_code = num_of(now->get("code"), &c) ? rnd(c) : 0;
  }
  const J* days = root.get("days");
  if (!days || days->t != J::Arr || days->a.empty()) return false;
  for (size_t i = 0; i < days->a.size() && w.n < kDays; i++) {
    const J& d = days->a[i];
    const J* ds = d.get("d");
    double hi, lo, c;
    if (d.t != J::Obj || !ds || ds->t != J::Str || !date_ok(ds->s)) return false;
    if (!num_of(d.get("hi"), &hi) || !num_of(d.get("lo"), &lo)) return false;
    Day& o = w.days[w.n++];
    memcpy(o.d, ds->s.c_str(), 11);
    o.code = num_of(d.get("code"), &c) ? rnd(c) : 0;
    o.hi = rnd(hi);
    o.lo = rnd(lo);
    o.pop = num_of(d.get("pop"), &c) ? rnd(c) : 0;
    o.wind = num_of(d.get("wind"), &c) ? rnd(c) : 0;
    const J* sr = d.get("sr");
    const J* ss = d.get("ss");
    o.sunrise = (int16_t)(sr && sr->t == J::Str ? hm_minutes(sr->s) : -1);
    o.sunset = (int16_t)(ss && ss->t == J::Str ? hm_minutes(ss->s) : -1);
  }
  const J* aq = root.get("aq");
  if (aq && aq->t == J::Obj) {
    airquality::Reading& r = w.aq;
    double v;
    auto idx = [](double x) -> int16_t { return !(x >= 0) ? -1 : (int16_t)(x > airquality::kMaxAqi ? airquality::kMaxAqi : rnd(x)); };
    r.us = num_of(aq->get("us"), &v) ? idx(v) : -1;
    r.eu = num_of(aq->get("eu"), &v) ? idx(v) : -1;
    r.at = num_of(aq->get("at"), &v) && v > 0 ? (int64_t)v : 0;
    r.pm25 = num_of(aq->get("pm25"), &v) ? (float)v : -1;
    r.pm10 = num_of(aq->get("pm10"), &v) ? (float)v : -1;
    r.o3 = num_of(aq->get("o3"), &v) ? (float)v : -1;
    r.no2 = num_of(aq->get("no2"), &v) ? (float)v : -1;
    r.so2 = num_of(aq->get("so2"), &v) ? (float)v : -1;
    r.co = num_of(aq->get("co"), &v) ? (float)v : -1;
    r.have = r.us >= 0 || r.eu >= 0 || r.pm25 >= 0 || r.pm10 >= 0 || r.o3 >= 0 || r.no2 >= 0 || r.so2 >= 0 || r.co >= 0;
  }
  out = w;
  return true;
}

bool parse_place_json(const char* json, size_t n, Place& out) {
  sys::perf::Boost boost;
  J root;
  if (!parse(json, n, root) || root.t != J::Obj) return false;
  Place p;
  const J* name = root.get("name");
  if (!name) name = root.get("place");
  if (!name || name->t != J::Str || name->s.empty()) return false;
  copy_utf8(p.name, sizeof p.name, name->s);
  if (!num_of(root.get("lat"), &p.lat) || !num_of(root.get("lon"), &p.lon)) return false;
  if (p.lat < -90 || p.lat > 90 || p.lon < -180 || p.lon > 180) return false;
  const J* q = root.get("q");
  if (q && q->t == J::Str) copy_utf8(p.q, sizeof p.q, q->s);
  out = p;
  return true;
}

std::string weather_json(const Weather& w) {
  char b[200];
  std::string o = "{\"v\":1,\"place\":\"" + esc(w.place.name) + "\",";
  snprintf(b, sizeof b, "\"lat\":%.4f,\"lon\":%.4f,\"fetched\":%lld,\"units\":\"%s\",\"now\":{\"t\":%.1f,\"code\":%d},\"days\":[",
           w.place.lat, w.place.lon, (long long)w.fetched, w.us ? "us" : "metric", w.t, w.now_code);
  o += b;
  for (int i = 0; i < w.n; i++) {
    const Day& d = w.days[i];
    snprintf(b, sizeof b, "%s{\"d\":\"%s\",\"code\":%d,\"hi\":%d,\"lo\":%d,\"pop\":%d,\"wind\":%d}", i ? "," : "", d.d, d.code,
             d.hi, d.lo, d.pop, d.wind);
    o += b;
    if (d.sunrise >= 0 || d.sunset >= 0) {
      o.pop_back();  // the closing brace
      char hm[8];
      if (d.sunrise >= 0) hm_text(d.sunrise, hm, sizeof hm), o += std::string(",\"sr\":\"") + hm + "\"";
      if (d.sunset >= 0) hm_text(d.sunset, hm, sizeof hm), o += std::string(",\"ss\":\"") + hm + "\"";
      o += "}";
    }
  }
  o += "]";
  if (w.aq.have) {
    const airquality::Reading& r = w.aq;
    o += ",\"aq\":{";
    bool first = true;
    if (r.at > 0) {
      snprintf(b, sizeof b, "\"at\":%lld", (long long)r.at);
      o += b;
      first = false;
    }
    auto add = [&](const char* k, double v, bool isint) {
      if (v < 0) return;
      snprintf(b, sizeof b, "%s\"%s\":", first ? "" : ",", k);
      o += b;
      snprintf(b, sizeof b, isint ? "%.0f" : "%.1f", v);
      o += b;
      first = false;
    };
    add("us", r.us, true);
    add("eu", r.eu, true);
    add("pm25", r.pm25, false);
    add("pm10", r.pm10, false);
    add("o3", r.o3, false);
    add("no2", r.no2, false);
    add("so2", r.so2, false);
    add("co", r.co, false);
    o += "}";
  }
  o += "}\n";
  return o;
}

std::string place_json(const Place& p) {
  char b[80];
  snprintf(b, sizeof b, "\"lat\":%.4f,\"lon\":%.4f", p.lat, p.lon);
  return "{\"v\":1,\"name\":\"" + esc(p.name) + "\"," + b + ",\"q\":\"" + esc(p.q) + "\"}\n";
}

bool load_weather_file(const char* path, Weather& out) {
  std::string raw;
  if (!sys::fsutil::read_file(path, raw, kMaxDoc)) return false;
  return parse_weather_json(raw.data(), raw.size(), out);
}
bool save_weather_file(const char* path, const Weather& w) {
  const std::string j = weather_json(w);
  return sys::fsutil::write_atomic(path, j.data(), j.size());
}

bool stale(const Weather& w, int64_t now) {
  if (now <= 0 || w.fetched <= 0) return false;
  return now - w.fetched > kStaleAfterS;
}

Err search_city(const char* city, Place& out, int* http_status) {
  if (!city || !city[0]) return Err::NotFound;
  std::string body;
  const Err e = get(search_url(city), body, http_status);
  if (e != Err::Ok) return e;
  Place p;
  if (!parse_search(body.data(), body.size(), p)) {
    // A well-formed answer with no "results" is a miss; anything else is garbage.
    sys::perf::Boost boost;
    J root;
    return parse(body.data(), body.size(), root) && root.t == J::Obj ? Err::NotFound : Err::BadJson;
  }
  copy_utf8(p.q, sizeof p.q, city);
  out = p;
  return Err::Ok;
}

Err search_cities(const char* city, Hit* hits, int max, int* count, int* http_status) {
  if (count) *count = 0;
  if (!city || !city[0] || !hits || max < 1) return Err::NotFound;
  if (max > kMaxHits) max = kMaxHits;
  std::string body;
  const Err e = get(search_many_url(city, max), body, http_status);
  if (e != Err::Ok) return e;
  const int n = parse_search_all(body.data(), body.size(), hits, max);
  if (n == 0) {
    sys::perf::Boost boost;
    J root;
    return parse(body.data(), body.size(), root) && root.t == J::Obj ? Err::NotFound : Err::BadJson;
  }
  if (count) *count = n;
  return Err::Ok;
}

Err refresh(const Place& place, bool us, Weather& out, int* http_status) {
  std::string body;
  const Err e = get(forecast_url(place, us), body, http_status);
  if (e != Err::Ok) return e;
  const int64_t now = hal::clock::rtc_ok() ? hal::clock::now() : 0;
  Weather w;
  if (!parse_forecast(body.data(), body.size(), place, us, now, w)) return Err::BadJson;
  // Air quality rides the same refresh but is fetched at most once an hour: a saved reading for this place that is younger
  // than that is carried over. It is optional: any failure leaves aq.have false ("AQI -").
  Weather prev;
  if (now > 0 && load_weather_for(place, prev) && prev.aq.have && prev.aq.at > 0 && now >= prev.aq.at && now - prev.aq.at < airquality::kCacheS - airquality::kCacheSlackS &&
      fabs(prev.place.lat - place.lat) < 0.01 && fabs(prev.place.lon - place.lon) < 0.01) {
    w.aq = prev.aq;
  } else if (airquality::fetch(place.lat, place.lon, w.aq)) {
    w.aq.at = now;
  }
  if (!save_weather(w)) return Err::Io;
  out = w;
  return Err::Ok;
}

}  // namespace openmeteo
}  // namespace net
