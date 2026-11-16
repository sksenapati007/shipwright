// Weather cities (Phase 9.7): up to five, with five built in. Portable (hal::fs, settings and portable modules only).
//
//  - /data/cities.json {"v":1,"cities":[{"name","lat","lon","q"}, ...]}: the list, in the order the Weather app pages
//    through it. Absent file: the built-in defaults (coordinates compiled in, no lookup needed). An OLD card with only
//    /data/place.json (or only /data/weather.json) migrates in memory: that place becomes city 0, the defaults that are
//    not the same place follow. The list is written to the card when a city is added, removed or moved, and before a
//    refresh stores a forecast (persist()).
//  - Each city keeps its own forecast + air-quality cache /data/wx/<id>.json (the weather.json format, id = crc32 of the
//    rounded coordinates), so moving or removing cities never mixes caches up. Before the list is on the card, saves go
//    to the old /data/weather.json; a forecast in /data/weather.json for the same place that is newer than the cache
//    (a Harbor push) is the one shown.
//  - settings weather.cur: index of the city on screen (the "current" city that load_weather() / load_place() mean).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

#include "net/openmeteo.h"

namespace net {
namespace openmeteo {

constexpr int kMaxCities = 5;
constexpr const char* kCitiesPath = "/data/cities.json";
constexpr const char* kCacheDir = "/data/wx";
constexpr double kSamePlaceDeg = 0.01;  // about 1 km: two places closer than this are one city

struct CityList {
  Place c[kMaxCities];
  int n = 0;
};

constexpr int kDefaultCount = 5;
Place default_city(int i);  // Dubai, Delhi, Bhubaneswar, Bengaluru, Ahmedabad (i clamped)

bool same_place(const Place& a, const Place& b);
// "/data/wx/1a2b3c4d.json"
std::string cache_path(const Place& p);

bool parse_cities_json(const char* json, size_t n, CityList& out);  // false: not a list, or no valid city
std::string cities_json(const CityList& l);

// The list (never empty). No card, no file or a corrupt file: the migration / defaults described above.
void load_cities(CityList& out);
// True when /data/cities.json exists.
bool cities_on_card();
bool save_cities(const CityList& l);
// Writes the list to the card when it is not there yet (so a later cache save is per city). False: no card / write failed.
bool persist(const CityList& l);

// Index of the city on screen, from settings weather.cur, clamped into the list.
int current_index(const CityList& l);
void set_current_index(int i);  // settings weather.cur (saved)

enum class ListErr : uint8_t { Ok, Full, Last, Duplicate, BadIndex };
const char* list_message(ListErr e);
// Pure list edits (the caller saves). *cur is the index on screen and follows its city.
ListErr add_city(CityList& l, const Place& p, int* cur);          // appended; *cur = the new city
ListErr remove_city(CityList& l, int idx, int* cur);              // never the last one
ListErr move_to_first(CityList& l, int idx, int* cur);
// Removes a city's cache file (and the old weather.json when it was that place).
void drop_cache(const Place& p);

}  // namespace openmeteo
}  // namespace net
