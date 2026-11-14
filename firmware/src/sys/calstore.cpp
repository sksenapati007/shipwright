#include "budget.h"
#include "sys/calstore.h"

#include <stdlib.h>
#include <string.h>

#include <algorithm>

#include "hal/fs.h"
#include "hal/power.h"

namespace sys::calstore {
namespace {

struct Entry {
  uint32_t s, e;
  int32_t d0, d1;
  uint32_t off;
  uint16_t len;
  uint8_t all;
  uint8_t pad;
};
static_assert(sizeof(Entry) == 24, "index entries are 24 bytes");

constexpr size_t BLOCK = sizeof(Entry) * MAX_EVENTS + LINE_CAP + 1 + CHUNK;
static_assert(MAX_EVENTS == budget::CALSTORE_MAX_EVENTS && LINE_CAP == budget::CALSTORE_LINE_CAP && CHUNK == budget::CALSTORE_CHUNK &&
                  BLOCK == budget::CALSTORE_BLOCK,
              "calstore sizes match budget.h");

uint8_t* g_block = nullptr;
Entry* g_ev = nullptr;
char* g_line = nullptr;   // LINE_CAP + 1 scratch
uint8_t* g_chunk = nullptr;
int g_n = 0;
bool g_trunc = false;
int g_skipped = 0;
int64_t g_synced = 0;
char g_source[8] = "";
State g_state = State::NoFile;
timeutil::Tz g_tz;

int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// ---- flat JSON object scanner (one line) ----
struct Fields {
  bool has_s = false, has_e = false, has_v = false;
  int64_t s = 0, e = 0, synced = 0;
  bool all = false;
  char source[8] = "";
};
// Where a wanted string goes (nullptr cap 0 = skip it).
struct Str {
  const char* key;
  char* out;
  size_t cap;
};

const char* skip_ws(const char* p, const char* end) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
  return p;
}

// Appends UTF-8 for code point c.
size_t put_utf8(char* o, uint32_t c) {
  if (c < 0x80) { o[0] = (char)c; return 1; }
  if (c < 0x800) { o[0] = (char)(0xC0 | (c >> 6)); o[1] = (char)(0x80 | (c & 63)); return 2; }
  if (c < 0x10000) { o[0] = (char)(0xE0 | (c >> 12)); o[1] = (char)(0x80 | ((c >> 6) & 63)); o[2] = (char)(0x80 | (c & 63)); return 3; }
  o[0] = (char)(0xF0 | (c >> 18)); o[1] = (char)(0x80 | ((c >> 12) & 63)); o[2] = (char)(0x80 | ((c >> 6) & 63)); o[3] = (char)(0x80 | (c & 63));
  return 4;
}
int hex4(const char* p, const char* end, uint32_t* v) {
  if (end - p < 4) return 0;
  uint32_t x = 0;
  for (int i = 0; i < 4; i++) {
    const char c = p[i];
    x <<= 4;
    if (c >= '0' && c <= '9') x |= (uint32_t)(c - '0');
    else if (c >= 'a' && c <= 'f') x |= (uint32_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') x |= (uint32_t)(c - 'A' + 10);
    else return 0;
  }
  *v = x;
  return 4;
}

// Parses the string starting at the opening quote p; copies at most cap-1 bytes (never half a character) into out when
// out is set. Returns the pointer after the closing quote, or nullptr when the string is unterminated.
const char* read_string(const char* p, const char* end, char* out, size_t cap) {
  size_t n = 0;
  char* const dst = out;
  p++;
  while (p < end && *p != '"') {
    char tmp[4];
    size_t k = 0;
    if (*p == '\\' && p + 1 < end) {
      p++;
      switch (*p) {
        case 'n': case 't': case 'r': tmp[0] = ' '; k = 1; p++; break;
        case 'u': {
          uint32_t v;
          if (!hex4(p + 1, end, &v)) { tmp[0] = '?'; k = 1; p++; break; }
          p += 5;
          if (v >= 0xD800 && v < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            uint32_t lo;
            if (hex4(p + 2, end, &lo) && lo >= 0xDC00 && lo < 0xE000) {
              v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
              p += 6;
            }
          }
          k = put_utf8(tmp, v);
          break;
        }
        default: tmp[0] = *p; k = 1; p++; break;
      }
    } else {
      tmp[0] = *p++;
      k = 1;
    }
    if (out && n + k + 1 <= cap) {
      memcpy(out + n, tmp, k);
      n += k;
    } else if (out) {
      out = nullptr;  // full: keep scanning to the closing quote, write nothing more
    }
  }
  if (p >= end) return nullptr;
  if (dst && cap) dst[n] = 0;
  return p + 1;
}

// Skips a value of any type; returns the pointer after it (nullptr on malformed input).
const char* skip_value(const char* p, const char* end) {
  if (p >= end) return nullptr;
  if (*p == '"') return read_string(p, end, nullptr, 0);
  if (*p == '{' || *p == '[') {
    int depth = 0;
    while (p < end) {
      if (*p == '"') {
        p = read_string(p, end, nullptr, 0);
        if (!p) return nullptr;
        continue;
      }
      if (*p == '{' || *p == '[') depth++;
      if (*p == '}' || *p == ']') {
        depth--;
        if (depth == 0) return p + 1;
      }
      p++;
    }
    return nullptr;
  }
  while (p < end && *p != ',' && *p != '}') p++;
  return p;
}

// Walks the top-level members of `line`. Numbers/booleans fill `f`; strings named in `strs` are copied.
bool scan(const char* line, size_t n, Fields* f, Str* strs, int nstr) {
  const char* p = line;
  const char* end = line + n;
  p = skip_ws(p, end);
  if (p >= end || *p != '{') return false;
  p++;
  for (;;) {
    p = skip_ws(p, end);
    if (p >= end) return false;
    if (*p == '}') return true;
    if (*p == ',') { p++; continue; }
    if (*p != '"') return false;
    char key[8];
    const char* kp = read_string(p, end, key, sizeof key);
    if (!kp) return false;
    p = skip_ws(kp, end);
    if (p >= end || *p != ':') return false;
    p = skip_ws(p + 1, end);
    if (p >= end) return false;
    if (*p == '"') {
      Str* want = nullptr;
      for (int i = 0; i < nstr; i++)
        if (!strcmp(strs[i].key, key)) want = &strs[i];
      char* o = want ? want->out : nullptr;
      if (!strcmp(key, "source") && !o) o = f->source;
      const size_t cap = want ? want->cap : (o ? sizeof f->source : 0);
      p = read_string(p, end, o, cap);
      if (!p) return false;
      continue;
    }
    const char* vstart = p;
    p = skip_value(p, end);
    if (!p) return false;
    const size_t vl = (size_t)(p - vstart);
    char num[24];
    const size_t k = vl < sizeof num - 1 ? vl : sizeof num - 1;
    memcpy(num, vstart, k);
    num[k] = 0;
    if (!strcmp(key, "s")) { f->has_s = true; f->s = (int64_t)strtoll(num, nullptr, 10); }
    else if (!strcmp(key, "e")) { f->has_e = true; f->e = (int64_t)strtoll(num, nullptr, 10); }
    else if (!strcmp(key, "v")) f->has_v = true;
    else if (!strcmp(key, "synced")) f->synced = (int64_t)strtoll(num, nullptr, 10);
    else if (!strcmp(key, "all")) f->all = vl >= 4 && !strncmp(num, "true", 4);
  }
}

// read_string leaves out untouched for an empty string: callers pre-clear their buffers.
void clear_str(Str* s, int n) {
  for (int i = 0; i < n; i++)
    if (s[i].out && s[i].cap) s[i].out[0] = 0;
}

void add(const Fields& f, uint32_t off, size_t len) {
  if (g_n >= MAX_EVENTS) {
    g_trunc = true;
    return;
  }
  Entry& e = g_ev[g_n++];
  int64_t s = f.s < 0 ? 0 : f.s;
  int64_t en = f.has_e ? f.e : s;
  if (en < s) en = s;
  e.s = (uint32_t)s;
  e.e = (uint32_t)en;
  e.all = f.all ? 1 : 0;
  e.d0 = local_day(g_tz, s);
  e.d1 = en > s ? local_day(g_tz, en - 1) : e.d0;  // the end is exclusive
  if (e.d1 < e.d0) e.d1 = e.d0;
  e.off = off;
  e.len = (uint16_t)len;
  e.pad = 0;
}

void on_line(const char* line, size_t n, uint32_t off, bool first, bool* any) {
  if (n == 0) return;
  Fields f;
  if (!scan(line, n, &f, nullptr, 0)) {
    g_skipped++;
    return;
  }
  if (f.has_s) {
    add(f, off, n);
    *any = true;
  } else if (first && f.has_v) {
    g_synced = f.synced;
    memcpy(g_source, f.source, sizeof g_source);
    g_source[sizeof g_source - 1] = 0;
    *any = true;
  } else {
    g_skipped++;
  }
}

bool read_line_at(const Entry& e, char* buf) {
  hal::fs::File* fh = hal::fs::open(PATH, "r");
  if (!fh) return false;
  bool ok = hal::fs::seek(fh, e.off) && hal::fs::read(fh, buf, e.len) == e.len;
  hal::fs::close(fh);
  if (ok) buf[e.len] = 0;
  return ok;
}

}  // namespace

// ---- arithmetic ----
int32_t days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int32_t)(era * 146097 + (int)doe - 719468);
}
void civil_from_days(int32_t days, int* y, int* m, int* d) {
  const timeutil::Civil c = timeutil::civil_from_unix((int64_t)days * 86400);
  *y = c.year;
  *m = c.month;
  *d = c.day;
}
int weekday_of_days(int32_t days) { return (int)(((days % 7) + 11) % 7); }  // 1970-01-01 was a Thursday
int days_in_month(int y, int m) {
  static const uint8_t k[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
  return (m >= 1 && m <= 12) ? k[m - 1] : 30;
}
int32_t local_day(const timeutil::Tz& tz, int64_t utc) {
  return (int32_t)floor_div(timeutil::local_time(tz, utc), 86400);
}

// ---- loading ----
void unload() {
  if (g_block) hal::power::psram_free_block(g_block);
  g_block = nullptr;
  g_ev = nullptr;
  g_line = nullptr;
  g_chunk = nullptr;
  g_n = 0;
  g_trunc = false;
  g_skipped = 0;
  g_synced = 0;
  g_source[0] = 0;
  g_state = State::NoFile;
}

State load(const timeutil::Tz& tz) {
  unload();
  g_tz = tz;
  if (!hal::fs::mounted()) return g_state;
  hal::fs::File* fh = hal::fs::open(PATH, "r");
  if (!fh) return g_state;
  g_block = (uint8_t*)hal::power::psram_alloc(BLOCK);
  if (!g_block) {
    hal::fs::close(fh);
    g_state = State::Unreadable;
    return g_state;
  }
  g_ev = (Entry*)g_block;
  g_line = (char*)(g_block + sizeof(Entry) * MAX_EVENTS);
  g_chunk = g_block + sizeof(Entry) * MAX_EVENTS + LINE_CAP + 1;  // g_line has room for the NUL at LINE_CAP
  size_t ll = 0;          // bytes in the current line
  bool over = false;      // the current line passed LINE_CAP
  bool first = true;      // no complete line seen yet
  bool any = false;
  uint32_t pos = 0, line_off = 0;
  for (;;) {
    const size_t got = hal::fs::read(fh, g_chunk, CHUNK);
    if (got == 0) break;
    for (size_t i = 0; i < got; i++) {
      const char c = (char)g_chunk[i];
      if (c == '\n') {
        if (over) g_skipped++;
        else {
          if (ll && g_line[ll - 1] == '\r') ll--;
          on_line(g_line, ll, line_off, first, &any);
        }
        if (ll || over) first = false;
        ll = 0;
        over = false;
        line_off = pos + (uint32_t)i + 1;
      } else if (!over) {
        if (ll < LINE_CAP) g_line[ll++] = c;
        else over = true;
      }
    }
    pos += (uint32_t)got;
  }
  if (ll || over) {  // last line without a newline
    if (over) g_skipped++;
    else {
      if (g_line[ll - 1] == '\r') ll--;
      on_line(g_line, ll, line_off, first, &any);
    }
  }
  hal::fs::close(fh);
  g_state = any || pos == 0 ? State::Ok : State::Unreadable;
  return g_state;
}

State state() { return g_state; }
bool loaded() { return g_block != nullptr; }
int count() { return g_n; }
bool truncated() { return g_trunc; }
int skipped() { return g_skipped; }
int64_t synced() { return g_synced; }
const char* source() { return g_source; }

Info info(int i) {
  Info r = {};
  if (i < 0 || i >= g_n) return r;
  const Entry& e = g_ev[i];
  r.s = e.s;
  r.e = e.e;
  r.all = e.all != 0;
  r.day0 = e.d0;
  r.day1 = e.d1;
  return r;
}

void day_counts(int32_t first_day, int ndays, uint8_t* out) {
  memset(out, 0, (size_t)ndays);
  for (int i = 0; i < g_n; i++) {
    const Entry& e = g_ev[i];
    int32_t a = e.d0 < first_day ? first_day : e.d0;
    int32_t b = e.d1 >= first_day + ndays ? first_day + ndays - 1 : e.d1;
    for (int32_t d = a; d <= b; d++)
      if (out[d - first_day] < 255) out[d - first_day]++;
  }
}

int events_on(int32_t day, int* out, int max) {
  int n = 0;
  for (int i = 0; i < g_n && n < max; i++)
    if (g_ev[i].d0 <= day && day <= g_ev[i].d1) out[n++] = i;
  std::stable_sort(out, out + n, [](int a, int b) {
    if (g_ev[a].all != g_ev[b].all) return g_ev[a].all > g_ev[b].all;
    return g_ev[a].s < g_ev[b].s;
  });
  return n;
}

bool title(int i, char* out, size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = 0;
  if (i < 0 || i >= g_n || !g_block) return false;
  if (!read_line_at(g_ev[i], g_line)) return false;
  Fields f;
  Str s[1] = {{"t", out, cap}};
  clear_str(s, 1);
  return scan(g_line, g_ev[i].len, &f, s, 1);
}

bool detail(int i, Detail* out) {
  if (!out) return false;
  out->title[0] = out->loc[0] = out->desc[0] = 0;
  if (i < 0 || i >= g_n || !g_block) return false;
  if (!read_line_at(g_ev[i], g_line)) return false;
  Fields f;
  Str s[3] = {{"t", out->title, sizeof out->title}, {"loc", out->loc, sizeof out->loc}, {"d", out->desc, sizeof out->desc}};
  clear_str(s, 3);
  return scan(g_line, g_ev[i].len, &f, s, 3);
}

}  // namespace sys::calstore
