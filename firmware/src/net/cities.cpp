#include "net/cities.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "hal/fs.h"
#include "sys/fsutil.h"
#include "sys/settings.h"

namespace net {
namespace openmeteo {

namespace {
struct Def {
  const char* name;
  double lat, lon;
};
const Def kDefaults[kDefaultCount] = {
    {"Dubai", 25.2048, 55.2708},      {"Delhi", 28.6139, 77.2090},     {"Bhubaneswar", 20.2961, 85.8245},
    {"Bengaluru", 12.9716, 77.5946},  {"Ahmedabad", 23.0225, 72.5714},
};

Place make(const Def& d) {
  Place p;
  snprintf(p.name, sizeof p.name, "%s", d.name);
  p.lat = d.lat;
  p.lon = d.lon;
  return p;
}

void defaults_into(CityList& l) {
  l = CityList();
  for (int i = 0; i < kDefaultCount; i++) l.c[l.n++] = make(kDefaults[i]);
}

// The old single place: place.json, else the header of weather.json. False: neither.
bool legacy_place(Place& out) {
  std::string raw;
  if (sys::fsutil::read_file(kPlacePath, raw, 4096) && parse_place_json(raw.data(), raw.size(), out)) return true;
  Weather w;
  if (load_weather_file(kWeatherPath, w) && w.place.name[0]) {
    out = w.place;
    return true;
  }
  return false;
}
}  // namespace

Place default_city(int i) { return make(kDefaults[i < 0 ? 0 : i >= kDefaultCount ? kDefaultCount - 1 : i]); }

bool same_place(const Place& a, const Place& b) { return fabs(a.lat - b.lat) < kSamePlaceDeg && fabs(a.lon - b.lon) < kSamePlaceDeg; }

std::string cache_path(const Place& p) {
  char key[40], id[9];
  snprintf(key, sizeof key, "%.2f,%.2f", p.lat, p.lon);
  sys::fsutil::id8(key, 0, id);
  return std::string(kCacheDir) + "/" + id + ".json";
}

bool cities_on_card() { return hal::fs::mounted() && hal::fs::exists(kCitiesPath); }

void load_cities(CityList& out) {
  std::string raw;
  CityList l;
  if (sys::fsutil::read_file(kCitiesPath, raw, 8192) && parse_cities_json(raw.data(), raw.size(), l)) {
    out = l;
    return;
  }
  defaults_into(l);
  Place old;
  if (legacy_place(old)) {  // an old install: its place first
    CityList m;
    m.c[m.n++] = old;
    for (int i = 0; i < l.n && m.n < kMaxCities; i++)
      if (!same_place(l.c[i], old)) m.c[m.n++] = l.c[i];
    l = m;
  }
  out = l;
}

bool save_cities(const CityList& l) {
  if (l.n < 1) return false;
  const std::string j = cities_json(l);
  return sys::fsutil::write_atomic(kCitiesPath, j.data(), j.size());
}

bool persist(const CityList& l) {
  if (!hal::fs::mounted()) return false;
  if (hal::fs::exists(kCitiesPath)) return true;
  return save_cities(l);
}

int current_index(const CityList& l) {
  const int i = sys::settings::get_int("weather.cur", 0);
  return i < 0 || i >= l.n ? 0 : i;
}
void set_current_index(int i) {
  sys::settings::set_int("weather.cur", i);
  sys::settings::save();
}

const char* list_message(ListErr e) {
  switch (e) {
    case ListErr::Ok: return "";
    case ListErr::Full: return "Limit is 5 cities";
    case ListErr::Last: return "Keep at least one city";
    case ListErr::Duplicate: return "That city is already in the list";
    case ListErr::BadIndex: return "No such city";
  }
  return "";
}

ListErr add_city(CityList& l, const Place& p, int* cur) {
  for (int i = 0; i < l.n; i++)
    if (same_place(l.c[i], p)) return ListErr::Duplicate;
  if (l.n >= kMaxCities) return ListErr::Full;
  l.c[l.n++] = p;
  if (cur) *cur = l.n - 1;
  return ListErr::Ok;
}

ListErr remove_city(CityList& l, int idx, int* cur) {
  if (idx < 0 || idx >= l.n) return ListErr::BadIndex;
  if (l.n <= 1) return ListErr::Last;
  for (int i = idx; i + 1 < l.n; i++) l.c[i] = l.c[i + 1];
  l.c[--l.n] = Place();
  if (cur) {
    if (*cur > idx) (*cur)--;
    if (*cur >= l.n) *cur = l.n - 1;
  }
  return ListErr::Ok;
}

ListErr move_to_first(CityList& l, int idx, int* cur) {
  if (idx < 0 || idx >= l.n) return ListErr::BadIndex;
  const Place p = l.c[idx];
  for (int i = idx; i > 0; i--) l.c[i] = l.c[i - 1];
  l.c[0] = p;
  if (cur) {
    if (*cur == idx) *cur = 0;
    else if (*cur < idx) (*cur)++;
  }
  return ListErr::Ok;
}

void drop_cache(const Place& p) {
  if (!hal::fs::mounted()) return;
  hal::fs::remove(cache_path(p).c_str());
  Weather w;
  if (load_weather_file(kWeatherPath, w) && same_place(w.place, p)) hal::fs::remove(kWeatherPath);
}

// ---- the city-aware card calls declared in openmeteo.h ----
bool load_weather_for(const Place& p, Weather& out) {
  Weather a, b;
  const bool ha = load_weather_file(cache_path(p).c_str(), a);
  // The old file counts for this place when the coordinates agree, or when it carries none (a hand-made file) and the name does.
  bool hb = load_weather_file(kWeatherPath, b) &&
            (same_place(b.place, p) || (b.place.lat == 0 && b.place.lon == 0 && !strcasecmp(b.place.name, p.name)));
  if (hb && ha && b.fetched <= a.fetched) hb = false;  // the cache is newer (or as new): it wins
  if (!ha && !hb) return false;
  out = hb ? b : a;
  return true;
}

bool load_weather(Weather& out) {
  CityList l;
  load_cities(l);
  return load_weather_for(l.c[current_index(l)], out);
}

bool save_weather(const Weather& w) {
  if (!cities_on_card()) return save_weather_file(kWeatherPath, w);  // the list is not on the card yet: the old file
  return save_weather_file(cache_path(w.place).c_str(), w);
}

bool load_place(Place& out) {
  CityList l;
  load_cities(l);
  out = l.c[current_index(l)];
  return true;
}

bool save_place(const Place& p) {
  if (!cities_on_card()) {
    const std::string j = place_json(p);
    return sys::fsutil::write_atomic(kPlacePath, j.data(), j.size());
  }
  CityList l;
  load_cities(l);
  l.c[current_index(l)] = p;
  return save_cities(l);
}

}  // namespace openmeteo
}  // namespace net
