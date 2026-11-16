#include "sys/backup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>

#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/kv.h"
#include "net/cities.h"
#include "sys/fsutil.h"
#include "sys/settings.h"
#include "sys/timeutil.h"

namespace sys {
namespace backup {
namespace {

constexpr const char* kKind = "shipwright-settings";
constexpr const char* kDispNs = "sw_disp";

// ---- the whitelist: what a backup may carry and the value each key accepts ----
enum class T : uint8_t { Bool, Int, Str, Tz };
struct K {
  const char* name;
  T type;
  int32_t lo, hi;                // Int range
  const char* const* choices;    // Str: allowed values (null: free printable text up to `hi` bytes; "url" keys use url_ok)
  bool url;
};
const char* const kFonts[] = {"mono", "serif", nullptr};
const char* const kSpacing[] = {"normal", "roomy", nullptr};
const char* const kOrients[] = {"portrait", "landscape", "landscape-flip", nullptr};
const char* const kLockModes[] = {"ship", "clock", "smart", "timeweather", "thought", "shloka", "todo", "reminders", "github", "weather", "news", "book", nullptr};
const char* const kUnits[] = {"metric", "us", nullptr};
const char* const kAqiScales[] = {"us", "in", "eu", nullptr};
const char* const kLayouts[] = {"default", "swap_sides", "left_handed", nullptr};
// harbor.keep is device-local too: a restore or patch file must not switch the BLE link on or off.
// Device-specific values (clock.drift_ppm, clock.last_sync, disp.faults) and every secret are deliberately absent.
const K kKeys[] = {
    {"disp.fast", T::Bool, 0, 1, nullptr, false},
    {"disp.clean_every", T::Int, 1, 30, nullptr, false},
    {"sleep.idle_s", T::Int, 30, 7200, nullptr, false},
    {"sleep.usb_awake", T::Bool, 0, 1, nullptr, false},
    {"wifi.stay_on", T::Bool, 0, 1, nullptr, false},
    {"text.size", T::Int, 0, 4, nullptr, false},  // 5 sizes (reader/pager.h)
    {"text.justify", T::Bool, 0, 1, nullptr, false},
    {"cal.week_start", T::Int, 0, 6, nullptr, false},
    {"clock.24h", T::Bool, 0, 1, nullptr, false},
    {"display.invert", T::Bool, 0, 1, nullptr, false},
    {"keys.layout", T::Str, 0, 0, kLayouts, false},
    {"reader.font", T::Str, 0, 0, kFonts, false},
    {"reader.spacing", T::Str, 0, 0, kSpacing, false},
    {"reader.orientation", T::Str, 0, 0, kOrients, false},
    {"reader.tilt", T::Bool, 0, 1, nullptr, false},
    {"dock_url", T::Str, 0, 200, nullptr, true},
    {"home.pins", T::Str, 0, 200, nullptr, false},
    {"home.frequent", T::Bool, 0, 1, nullptr, false},  // the usage counts themselves (/data/usage.json) are never backed up
    {"browser.search", T::Str, 0, 200, nullptr, false},
    {"weather.units", T::Str, 0, 0, kUnits, false},
    {"weather.aqi", T::Str, 0, 0, kAqiScales, false},
    {"weather.city", T::Str, 0, 60, nullptr, false},
    {"weather.cur", T::Int, 0, 4, nullptr, false},
    {"lock.mode", T::Str, 0, 0, kLockModes, false},
    {"lock.every", T::Int, -1, 60, nullptr, false},  // -1 = the mode default, 0 = on wake only (ponytail: any value 0..60 accepted, quietwake maps others to default)
    {"lock.quiet", T::Bool, 0, 1, nullptr, false},
    {"tz", T::Tz, 0, 0, nullptr, false},
};
const K* key_of(const std::string& k) {
  for (const K& e : kKeys)
    if (k == e.name) return &e;
  return nullptr;
}

// ---- JSON: a strict syntax pass, then a lenient walk over the already-valid text ----
struct Cur {
  const char* s;
  size_t n, i = 0;
  Cur(const char* t, size_t len) : s(t), n(len) {}
  void ws() {
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
  }
  bool eat(char c) {
    ws();
    if (i < n && s[i] == c) {
      i++;
      return true;
    }
    return false;
  }
  char peek() {
    ws();
    return i < n ? s[i] : 0;
  }
};

bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// Syntax: string at cur.i; `out` (optional) gets the decoded text. \b \f \n \r \t decode to their control byte and \uXXXX to
// 0x01, so the value checks (printable ASCII only) reject them. ponytail: no \u decoding, a backup never needs it.
bool syn_string(Cur& c, std::string* out) {
  if (c.i >= c.n || c.s[c.i] != '"') return false;
  c.i++;
  while (c.i < c.n) {
    const unsigned char ch = (unsigned char)c.s[c.i];
    if (ch == '"') {
      c.i++;
      return true;
    }
    if (ch < 0x20) return false;
    if (ch == '\\') {
      c.i++;
      if (c.i >= c.n) return false;
      const char e = c.s[c.i];
      char dec = 0;
      switch (e) {
        case '"': case '\\': case '/': dec = e; break;
        case 'b': dec = 8; break;
        case 'f': dec = 12; break;
        case 'n': dec = 10; break;
        case 'r': dec = 13; break;
        case 't': dec = 9; break;
        case 'u':
          if (c.i + 4 >= c.n) return false;
          for (int k = 1; k <= 4; k++)
            if (!is_hex(c.s[c.i + k])) return false;
          c.i += 4;
          dec = 1;
          break;
        default: return false;
      }
      if (out) out->push_back(dec);
      c.i++;
      continue;
    }
    if (out) out->push_back((char)ch);
    c.i++;
  }
  return false;
}
bool syn_number(Cur& c) {
  size_t i = c.i;
  if (i < c.n && c.s[i] == '-') i++;
  if (i >= c.n) return false;
  if (c.s[i] == '0') i++;
  else if (c.s[i] >= '1' && c.s[i] <= '9')
    while (i < c.n && c.s[i] >= '0' && c.s[i] <= '9') i++;
  else return false;
  if (i < c.n && c.s[i] == '.') {
    i++;
    const size_t d = i;
    while (i < c.n && c.s[i] >= '0' && c.s[i] <= '9') i++;
    if (i == d) return false;
  }
  if (i < c.n && (c.s[i] == 'e' || c.s[i] == 'E')) {
    i++;
    if (i < c.n && (c.s[i] == '+' || c.s[i] == '-')) i++;
    const size_t d = i;
    while (i < c.n && c.s[i] >= '0' && c.s[i] <= '9') i++;
    if (i == d) return false;
  }
  c.i = i;
  return true;
}
bool syn_lit(Cur& c, const char* w) {
  const size_t l = strlen(w);
  if (c.i + l > c.n || memcmp(c.s + c.i, w, l)) return false;
  c.i += l;
  return true;
}
bool syn_value(Cur& c, int depth) {
  if (depth > 6) return false;
  switch (c.peek()) {
    case '"': return syn_string(c, nullptr);
    case '{': {
      c.i++;
      if (c.eat('}')) return true;
      do {
        c.ws();
        if (!syn_string(c, nullptr) || !c.eat(':') || !syn_value(c, depth + 1)) return false;
      } while (c.eat(','));
      return c.eat('}');
    }
    case '[': {
      c.i++;
      if (c.eat(']')) return true;
      do {
        if (!syn_value(c, depth + 1)) return false;
      } while (c.eat(','));
      return c.eat(']');
    }
    case 't': return syn_lit(c, "true");
    case 'f': return syn_lit(c, "false");
    case 'n': return syn_lit(c, "null");
    default: return syn_number(c);
  }
}

// Walk (text already syntax-checked): value span [b, e) starting at the next token.
void span_value(Cur& c, size_t* b, size_t* e) {
  c.ws();
  *b = c.i;
  syn_value(c, 0);
  *e = c.i;
}

struct Val {  // one typed JSON value, as the checks need it
  enum Kind { Str, Num, Bool, Obj, Other } kind = Other;
  std::string str;   // Str: decoded
  bool is_int = false;
  long long num = 0;  // Num (integers only)
  bool b = false;
  size_t begin = 0, end = 0;  // raw span (Obj walks it again)
};
Val read_val(Cur& c) {
  Val v;
  const char ch = c.peek();
  v.begin = c.i;
  if (ch == '"') {
    v.kind = Val::Str;
    syn_string(c, &v.str);
  } else if (ch == '{') {
    v.kind = Val::Obj;
    syn_value(c, 0);
  } else if (ch == 't' || ch == 'f') {
    v.kind = Val::Bool;
    v.b = ch == 't';
    syn_value(c, 0);
  } else if (ch == '-' || (ch >= '0' && ch <= '9')) {
    v.kind = Val::Num;
    const size_t b = c.i;
    syn_number(c);
    bool plain = true;
    for (size_t k = b; k < c.i; k++)
      if (c.s[k] == '.' || c.s[k] == 'e' || c.s[k] == 'E') plain = false;
    v.is_int = plain && c.i - b <= 11;
    if (v.is_int) v.num = strtoll(std::string(c.s + b, c.i - b).c_str(), nullptr, 10);
  } else {
    syn_value(c, 0);
  }
  v.end = c.i;
  return v;
}

bool printable(const std::string& s) {
  for (unsigned char ch : s)
    if (ch < 0x20 || ch > 0x7E) return false;
  return true;
}
bool url_ok(const std::string& s) {
  if (s.empty()) return true;  // "" = back to the built-in catalogue
  const bool http = s.compare(0, 7, "http://") == 0, https = s.compare(0, 8, "https://") == 0;
  if (!http && !https) return false;
  if (s.size() <= (https ? 8u : 7u)) return false;
  for (unsigned char ch : s)
    if (ch <= 0x20 || ch > 0x7E) return false;
  return true;
}
std::string quote(const std::string& s) {
  std::string o = "\"";
  for (char ch : s) {
    if (ch == '"' || ch == '\\') o += '\\';
    o += ch;
  }
  return o + "\"";
}

// Validates the value of whitelisted key `k` found at the cursor and gives its normalised JSON text.
bool check_value(const K& k, const char* text, size_t n, Cur& c, std::string* norm) {
  (void)text;
  (void)n;
  const Val v = read_val(c);
  switch (k.type) {
    case T::Bool:
      if (v.kind == Val::Bool) *norm = v.b ? "true" : "false";
      else if (v.kind == Val::Num && v.is_int && (v.num == 0 || v.num == 1)) *norm = v.num ? "true" : "false";
      else return false;
      return true;
    case T::Int:
      if (v.kind != Val::Num || !v.is_int || v.num < k.lo || v.num > k.hi) return false;
      *norm = std::to_string(v.num);
      return true;
    case T::Str:
      if (v.kind != Val::Str || !printable(v.str)) return false;
      if (k.choices) {
        bool hit = false;
        for (const char* const* ch = k.choices; *ch; ch++) hit = hit || v.str == *ch;
        if (!hit) return false;
      } else if (v.str.size() > (size_t)k.hi) return false;
      if (k.url && !url_ok(v.str)) return false;
      *norm = quote(v.str);
      return true;
    case T::Tz: {
      if (v.kind != Val::Obj) return false;
      Cur o(c.s, v.end);
      o.i = v.begin + 1;
      long long off = 0, nc = 0, no = 0;
      bool have_off = false, have_nc = false, have_no = false;
      if (!o.eat('}')) {
        do {
          o.ws();
          std::string key;
          syn_string(o, &key);
          o.eat(':');
          const Val x = read_val(o);
          if (x.kind != Val::Num || !x.is_int) return false;
          if (key == "offset_min") off = x.num, have_off = true;
          else if (key == "next_change_unix") nc = x.num, have_nc = true;
          else if (key == "next_offset_min") no = x.num, have_no = true;
          else return false;
        } while (o.eat(','));
      }
      if (!have_off || !have_nc || !have_no) return false;
      if (off < -720 || off > 840 || no < -720 || no > 840 || nc < 0 || nc > 4102444800LL) return false;
      char b[128];
      snprintf(b, sizeof b, "{\"offset_min\":%lld,\"next_change_unix\":%lld,\"next_offset_min\":%lld}", off, nc, no);
      *norm = b;
      return true;
    }
  }
  return false;
}

bool nvs_key_ok(const std::string& k) {
  return k.size() == 4 && k[0] == 'e' && k[1] >= '0' && k[1] <= '3' && k[2] == '_' && k[3] >= '0' && k[3] <= '3';
}
bool digits_ok(const std::string& s) {
  if (s.empty() || s.size() > 10) return false;
  for (char ch : s)
    if (ch < '0' || ch > '9') return false;
  return true;
}

bool name_ok(const char* name) {  // settings-YYYYMMDD-HHMM.json
  if (!name || strlen(name) != 27 || strncmp(name, "settings-", 9) || strcmp(name + 22, ".json")) return false;
  for (int i = 9; i < 22; i++) {
    if (i == 17) {
      if (name[i] != '-') return false;
    } else if (name[i] < '0' || name[i] > '9') return false;
  }
  return true;
}

static_assert(kCityMax == net::openmeteo::kMaxCities, "backup city cap follows the Weather app");

// "cities":[{"name":..,"lat":..,"lon":..}, ...]. The value is at the cursor (read_val saw an array start).
// Errors: not an array -> bad_schema; 0 or more than 5 entries, a non-object entry, a missing or bad field -> bad_value;
// a field other than name/lat/lon -> unknown_key (first problem in document order).
Err read_cities(const char* text, Cur& c, std::vector<City>* out) {
  if (c.peek() != '[') {
    Val skip = read_val(c);
    (void)skip;
    return Err::BadSchema;
  }
  const size_t b = c.i;
  syn_value(c, 0);
  Cur o(text, c.i);
  o.i = b + 1;
  int count = 0;
  if (!o.eat(']')) {
    do {
      if (count >= kCityMax) return Err::BadValue;
      count++;
      if (o.peek() != '{') return Err::BadValue;
      const size_t eb = o.i;
      syn_value(o, 0);
      Cur q(text, o.i);
      q.i = eb + 1;
      City city;
      bool hn = false, ha = false, ho = false;
      if (!q.eat('}')) {
        do {
          q.ws();
          std::string key;
          syn_string(q, &key);
          q.eat(':');
          const bool is_name = key == "name", is_lat = key == "lat", is_lon = key == "lon";
          if (!is_name && !is_lat && !is_lon) return Err::UnknownKey;
          const Val v = read_val(q);
          if (is_name) {
            if (v.kind != Val::Str || v.str.empty() || v.str.size() > kCityNameMax || !printable(v.str)) return Err::BadValue;
            city.name = v.str;
            hn = true;
          } else {
            if (v.kind != Val::Num) return Err::BadValue;
            const double d = strtod(std::string(text + v.begin, v.end - v.begin).c_str(), nullptr);
            const double lim = is_lat ? 90.0 : 180.0;
            if (!(d >= -lim && d <= lim)) return Err::BadValue;
            (is_lat ? city.lat : city.lon) = d;
            (is_lat ? ha : ho) = true;
          }
        } while (q.eat(','));
      }
      if (!hn || !ha || !ho) return Err::BadValue;
      if (out) out->push_back(city);
    } while (o.eat(','));
  }
  return count == 0 ? Err::BadValue : Err::Ok;
}

struct Notice {
  bool pending = false;
  char line[64] = {0};
} g_notice;

}  // namespace

const char* err_name(Err e) {
  switch (e) {
    case Err::Ok: return "ok";
    case Err::NotJson: return "not_json";
    case Err::TooLarge: return "too_large";
    case Err::BadSchema: return "bad_schema";
    case Err::UnknownKey: return "unknown_key";
    case Err::BadValue: return "bad_value";
    case Err::Io: return "io";
  }
  return "io";
}

Err validate(const char* text, size_t n, Parsed* out) {
  if (!text) return Err::NotJson;
  if (n > kMaxBytes) return Err::TooLarge;
  {
    Cur s(text, n);
    if (!syn_value(s, 0)) return Err::NotJson;
    s.ws();
    if (s.i != n) return Err::NotJson;
  }
  Cur c(text, n);
  if (c.peek() != '{') return Err::BadSchema;
  c.i++;
  Parsed res;
  bool have_schema = false, have_kind = false;
  if (!c.eat('}')) {
    do {
      c.ws();
      std::string key;
      syn_string(c, &key);
      c.eat(':');
      if (key == "schema") {
        const Val v = read_val(c);
        if (v.kind != Val::Num || !v.is_int || v.num != 1) return Err::BadSchema;
        have_schema = true;
      } else if (key == "kind") {
        const Val v = read_val(c);
        if (v.kind != Val::Str || v.str != kKind) return Err::BadSchema;
        have_kind = true;
      } else if (key == "created") {
        const Val v = read_val(c);
        if (v.kind != Val::Str || v.str.size() > 32 || !printable(v.str)) return Err::BadSchema;
      } else if (key == "settings") {
        const Val v = read_val(c);
        if (v.kind != Val::Obj) return Err::BadSchema;
        Cur o(text, v.end);
        o.i = v.begin + 1;
        if (!o.eat('}')) {
          do {
            o.ws();
            std::string sk;
            syn_string(o, &sk);
            o.eat(':');
            const K* k = key_of(sk);
            if (!k) return Err::UnknownKey;
            std::string norm;
            if (!check_value(*k, text, n, o, &norm)) return Err::BadValue;
            res.settings.push_back({sk, norm});
          } while (o.eat(','));
        }
      } else if (key == "cities") {
        res.cities.clear();
        const Err e = read_cities(text, c, &res.cities);
        if (e != Err::Ok) return e;
        res.has_cities = true;
      } else if (key == "nvs") {
        const Val v = read_val(c);
        if (v.kind != Val::Obj) return Err::BadSchema;
        Cur o(text, v.end);
        o.i = v.begin + 1;
        if (!o.eat('}')) {
          do {
            o.ws();
            std::string ns;
            syn_string(o, &ns);
            o.eat(':');
            if (ns != kDispNs) return Err::UnknownKey;
            const Val nv = read_val(o);
            if (nv.kind != Val::Obj) return Err::BadSchema;
            Cur q(text, nv.end);
            q.i = nv.begin + 1;
            if (!q.eat('}')) {
              do {
                q.ws();
                std::string nk;
                syn_string(q, &nk);
                q.eat(':');
                if (!nvs_key_ok(nk)) return Err::UnknownKey;
                const Val x = read_val(q);
                if (x.kind != Val::Str || !digits_ok(x.str)) return Err::BadValue;
                res.nvs.push_back({ns, nk, x.str});
              } while (q.eat(','));
            }
          } while (o.eat(','));
        }
      } else {
        return Err::UnknownKey;
      }
    } while (c.eat(','));
  }
  if (!have_schema || !have_kind) return Err::BadSchema;
  if (out) *out = res;
  return Err::Ok;
}

std::string keys_line(const Parsed& p) {
  std::string o;
  for (const Item& it : p.settings) o += (o.empty() ? "" : ",") + it.key;
  for (const NvsItem& it : p.nvs) o += (o.empty() ? "" : ",") + ("nvs:" + it.ns + "." + it.key);
  if (p.has_cities) o += (o.empty() ? "" : ",") + std::string("cities");
  return o;
}

std::string build(const char* created) {
  std::string o = "{\"schema\":1,\"kind\":\"";
  o += kKind;
  o += "\"";
  if (created && created[0]) o += ",\"created\":" + quote(created);
  o += ",\"settings\":{";
  bool first = true;
  for (const K& k : kKeys) {
    std::string raw;
    if (!sys::settings::get_raw(k.name, raw)) continue;
    Cur c(raw.data(), raw.size());
    std::string norm;
    if (!check_value(k, raw.data(), raw.size(), c, &norm)) continue;  // a value an old build wrote badly is left out
    o += (first ? "" : ",") + quote(k.name) + ":" + norm;
    first = false;
  }
  o += "},\"nvs\":{\"";
  o += kDispNs;
  o += "\":{";
  first = true;
  for (int c = 0; c < 4; c++)
    for (int m = 0; m < 4; m++) {
      char key[8], val[16];
      snprintf(key, sizeof key, "e%d_%d", c, m);
      if (!hal::kv::get(kDispNs, key, val, sizeof val) || !digits_ok(val)) continue;
      o += std::string(first ? "" : ",") + "\"" + key + "\":\"" + val + "\"";
      first = false;
    }
  o += "}}";
  net::openmeteo::CityList cl;
  net::openmeteo::load_cities(cl);  // the list on the card, or the built-in five
  o += ",\"cities\":[";
  for (int i = 0; i < cl.n; i++) {
    std::string nm;  // printable ASCII only (UTF-8 bytes dropped), 1..48 chars
    for (const char* ch = cl.c[i].name; *ch && nm.size() < kCityNameMax; ch++)
      if ((unsigned char)*ch >= 0x20 && (unsigned char)*ch <= 0x7E) nm += *ch;
    if (nm.empty()) nm = "City";
    char ll[64];
    snprintf(ll, sizeof ll, "\"lat\":%.4f,\"lon\":%.4f", cl.c[i].lat, cl.c[i].lon);
    o += std::string(i ? "," : "") + "{\"name\":" + quote(nm) + "," + ll + "}";
  }
  o += "]}\n";
  return o;
}

bool apply(const Parsed& p) {
  for (const Item& it : p.settings) sys::settings::set_raw(it.key.c_str(), it.raw.c_str());
  for (const NvsItem& it : p.nvs) hal::kv::set(it.ns.c_str(), it.key.c_str(), it.val.c_str());
  bool cities_ok = true;
  if (p.has_cities && !p.cities.empty()) {
    net::openmeteo::CityList cl;
    for (const City& c : p.cities) {
      if (cl.n >= net::openmeteo::kMaxCities) break;
      net::openmeteo::Place& pl = cl.c[cl.n++];
      snprintf(pl.name, sizeof pl.name, "%s", c.name.c_str());  // ponytail: 47 chars on the device (48 with the NUL), a 48th is cut
      pl.lat = c.lat;
      pl.lon = c.lon;
    }
    cities_ok = net::openmeteo::save_cities(cl);
    if (cities_ok) {
      const int cur = sys::settings::get_int("weather.cur", 0);
      if (cur >= cl.n) sys::settings::set_int("weather.cur", cl.n - 1);
    }
  }
  return sys::settings::save() && cities_ok;
}

void stamp(int64_t local_unix, char* out) {
  if (local_unix <= 0) {
    snprintf(out, 14, "00000000-0000");
    return;
  }
  const timeutil::Civil c = timeutil::civil_from_unix(local_unix);
  snprintf(out, 14, "%04d%02d%02d-%02d%02d", c.year % 10000, c.month, c.day, c.hour, c.minute);
}

bool create(int64_t local_unix, char* name_out, size_t cap) {
  if (!hal::fs::mounted()) return false;
  char st[16];
  stamp(local_unix, st);
  const std::string j = build(st);
  char name[kNameCap], path[96];
  snprintf(name, sizeof name, "settings-%s.json", st);
  snprintf(path, sizeof path, "%s/%s", kDir, name);
  if (!fsutil::path_ok(path) || !fsutil::write_atomic(path, j.data(), j.size())) return false;
  if (name_out && cap) snprintf(name_out, cap, "%s", name);
  return true;
}

namespace {
struct ListCtx {
  char (*names)[kNameCap];
  int n, cap;
};
bool collect(void* ctx, const hal::fs::Ent& e) {
  ListCtx* l = (ListCtx*)ctx;
  if (e.dir || !name_ok(e.name)) return true;
  int pos = 0;
  while (pos < l->n && strcmp(l->names[pos], e.name) > 0) pos++;
  if (pos >= l->cap) return true;
  const int last = l->n < l->cap ? l->n : l->cap - 1;
  for (int i = last; i > pos; i--) memcpy(l->names[i], l->names[i - 1], kNameCap);
  snprintf(l->names[pos], kNameCap, "%s", e.name);
  if (l->n < l->cap) l->n++;
  return true;
}

Err restore_path(const char* path) {
  std::string text;
  if (!fsutil::read_file(path, text, kMaxBytes + 1)) return Err::Io;
  Parsed p;
  const Err e = validate(text.data(), text.size(), &p);
  if (e != Err::Ok) return e;
  return apply(p) ? Err::Ok : Err::Io;
}
}  // namespace

int list(char names[][kNameCap], int max) {
  if (!names || max <= 0 || !hal::fs::mounted()) return 0;
  ListCtx l{names, 0, max};
  if (hal::fs::list(kDir, collect, &l) < 0) return 0;
  return l.n;
}

Err restore(const char* name) {
  if (!name_ok(name)) return Err::Io;  // a plain backup file name only: no paths
  char path[96];
  snprintf(path, sizeof path, "%s/%s", kDir, name);
  if (!hal::fs::mounted() || !hal::fs::exists(path)) return Err::Io;
  return restore_path(path);
}

Boot boot_apply() {
  g_notice.pending = false;
  if (!hal::fs::mounted()) return Boot::None;
  struct F {
    const char* path;
    const char* tag;
  };
  const F files[] = {{kRestorePath, "restore"}, {kPatchPath, "patch"}};
  char st[16];
  stamp(hal::clock::rtc_ok() ? hal::clock::now() : 0, st);
  Boot res = Boot::None;
  for (const F& f : files) {
    if (!hal::fs::exists(f.path)) continue;
    const Err e = restore_path(f.path);
    char to[96];
    snprintf(to, sizeof to, "%s/%s-%s-%s.json", kDir, f.tag, e == Err::Ok ? "applied" : "rejected", st);
    hal::fs::remove(to);  // FAT: rename onto an existing name fails
    if (!hal::fs::rename(f.path, to)) hal::fs::remove(f.path);  // never leave it to run again
    if (e == Err::Ok) {
      res = Boot::Restored;
      snprintf(g_notice.line, sizeof g_notice.line, "Settings restored");
      g_notice.pending = true;
    } else if (res != Boot::Restored) {
      res = Boot::Rejected;
      snprintf(g_notice.line, sizeof g_notice.line, "Settings file rejected: %s", err_name(e));
      g_notice.pending = true;
    }
  }
  return res;
}

bool take_notice(const char** line) {
  if (!g_notice.pending) return false;
  g_notice.pending = false;
  if (line) *line = g_notice.line;
  return true;
}

}  // namespace backup
}  // namespace sys
