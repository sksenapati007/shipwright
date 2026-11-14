#include "sys/tzdb.h"

#include <ctype.h>
#include <string.h>

namespace tzdb {

namespace {
constexpr int kMaxWords = 6;

bool contains_ci(const char* hay, const char* w, size_t wl, bool prefix) {
  for (const char* p = hay; *p; p++) {
    size_t i = 0;
    while (i < wl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)w[i])) i++;
    if (i == wl) return true;
    if (prefix) return false;
  }
  return false;
}
}  // namespace

int find(const char* name) {
  for (unsigned i = 0; i < kCityCount; i++)
    if (!strcmp(kCities[i].name, name)) return (int)i;
  return -1;
}

size_t search(const char* query, uint16_t* out, size_t cap) {
  const char* ws[kMaxWords];
  size_t wl[kMaxWords];
  int nw = 0;
  const char* p = query ? query : "";
  while (*p && nw < kMaxWords) {
    while (*p == ' ') p++;
    if (!*p) break;
    ws[nw] = p;
    while (*p && *p != ' ') p++;
    wl[nw] = (size_t)(p - ws[nw]);
    nw++;
  }
  size_t n = 0;
  // Two passes: names starting with the first word, then the other matches.
  for (int pass = 0; pass < 2; pass++) {
    for (unsigned i = 0; i < kCityCount; i++) {
      const char* name = kCities[i].name;
      bool ok = true;
      for (int k = 0; k < nw && ok; k++) ok = contains_ci(name, ws[k], wl[k], false);
      if (!ok) continue;
      const bool first = nw == 0 || contains_ci(name, ws[0], wl[0], true);
      if (first != (pass == 0)) continue;
      if (out && n < cap) out[n] = (uint16_t)i;
      n++;
    }
  }
  return n;
}

}  // namespace tzdb
