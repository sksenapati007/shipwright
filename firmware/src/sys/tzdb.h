// City -> POSIX TZ rule table (Settings > Time > Time zone). The data is generated (tzdb_data.cpp, scripts/gen_tzdb.py,
// IANA tz database, public domain); this file only searches it. Portable.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace tzdb {

struct City {
  const char* name;  // "London, GB"
  uint16_t rule;     // index into kRules
};

extern const char* const kRules[];
extern const unsigned kRuleCount;
extern const City kCities[];  // sorted by name, case-insensitive
extern const unsigned kCityCount;
extern const char kSource[];
constexpr unsigned kCityMax = 400;  // upper bound on the table, for result buffers (checked by test_tz)

inline const char* city_name(size_t i) { return kCities[i].name; }
inline const char* city_rule(size_t i) { return kRules[kCities[i].rule]; }

// Index of the city with exactly this name, or -1.
int find(const char* name);

// Cities matching `query`, as indices into kCities: every space-separated word of the query must appear (any case) in
// the name; names starting with the first word come first, then the rest in table order. An empty query matches all.
// Returns the number of matches; writes at most `cap` of them (out may be null to only count).
size_t search(const char* query, uint16_t* out, size_t cap);

}  // namespace tzdb
