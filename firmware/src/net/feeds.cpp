#include "net/feeds.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "hal/power.h"
#include "net/http_util.h"
#include "sys/fsutil.h"
#include "sys/perf.h"
#include "sys/watchdog.h"

namespace net {
namespace feeds {

const char* message(Err e) {
  switch (e) {
    case Err::Ok: return "";
    case Err::NoFeeds: return "No feeds yet";
    case Err::Offline: return "Could not reach the feed";
    case Err::Http: return "The feed returned an error";
    case Err::BadFeed: return "The feed was not understood";
    case Err::TooLarge: return "The feed was too large";
    case Err::Io: return "Could not save the news";
    case Err::NoMemory: return "Low memory";
  }
  return "";
}

namespace {

// ---------------------------------------------------------------------------------------------------------------
// text helpers
// ---------------------------------------------------------------------------------------------------------------
void utf8_put(std::string& s, uint32_t c) {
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

// Copies s into out (cap bytes, NUL included), cutting on a UTF-8 boundary. Returns false when it had to cut.
bool copy_utf8(char* out, size_t cap, const char* s, size_t len) {
  bool whole = true;
  size_t n = len;
  if (n > cap - 1) {
    n = cap - 1;
    whole = false;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
  }
  memcpy(out, s, n);
  out[n] = 0;
  return whole;
}
bool copy_utf8(char* out, size_t cap, const std::string& s) { return copy_utf8(out, cap, s.data(), s.size()); }

bool ieq(const char* a, const char* b) {
  for (; *a && *b; a++, b++)
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
  return *a == *b;
}

// &amp; &lt; &gt; &quot; &apos; &#N; &#xN;. Anything else stays as written.
std::string xml_decode(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); i++) {
    if (in[i] != '&') {
      out += in[i];
      continue;
    }
    size_t semi = in.find(';', i + 1);
    if (semi == std::string::npos || semi - i > 10) {
      out += '&';
      continue;
    }
    const std::string name = in.substr(i + 1, semi - i - 1);
    uint32_t cp = 0;
    bool ok = true;
    if (name == "amp") cp = '&';
    else if (name == "lt") cp = '<';
    else if (name == "gt") cp = '>';
    else if (name == "quot") cp = '"';
    else if (name == "apos") cp = '\'';
    else if (name == "nbsp") cp = ' ';
    else if (name.size() > 1 && name[0] == '#') {
      const bool hex = name[1] == 'x' || name[1] == 'X';
      const char* d = name.c_str() + (hex ? 2 : 1);
      char* end = nullptr;
      const unsigned long v = *d ? strtoul(d, &end, hex ? 16 : 10) : 0;
      ok = *d && end && !*end && v > 0 && v <= 0x10FFFF && !(v >= 0xD800 && v < 0xE000);
      cp = (uint32_t)v;
    } else ok = false;
    if (!ok) {
      out += '&';
      continue;
    }
    utf8_put(out, cp);
    i = semi;
  }
  return out;
}

// Drops <tags>, turns control characters and no-break spaces into spaces, collapses runs, trims.
std::string clean_text(const std::string& in) {
  std::string out;
  bool space = true;  // swallows leading blanks
  for (size_t i = 0; i < in.size(); i++) {
    const unsigned char c = (unsigned char)in[i];
    if (c == '<' && i + 1 < in.size() && (isalpha((unsigned char)in[i + 1]) || in[i + 1] == '/' || in[i + 1] == '!')) {
      const size_t gt = in.find('>', i);
      if (gt != std::string::npos) {
        i = gt;
        if (!space) {
          out += ' ';
          space = true;
        }
        continue;
      }
    }
    bool blank = c < 0x20 || c == 0x7F;
    if (c == 0xC2 && i + 1 < in.size() && (unsigned char)in[i + 1] == 0xA0) {
      blank = true;
      i++;
    }
    if (c == ' ') blank = true;
    if (blank) {
      if (!space) {
        out += ' ';
        space = true;
      }
      continue;
    }
    out += (char)c;
    space = false;
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && isspace((unsigned char)s[a])) a++;
  while (b > a && isspace((unsigned char)s[b - 1])) b--;
  return s.substr(a, b - a);
}

std::string lower(const std::string& s) {
  std::string o = s;
  for (char& c : o) c = (char)tolower((unsigned char)c);
  return o;
}

bool url_ok(const std::string& u, size_t cap) {
  if (u.empty() || u.size() >= cap) return false;
  for (char c : u)
    if ((unsigned char)c <= 0x20 || c == 0x7F) return false;
  return is_http_url(u.c_str());
}

// Attribute value of `want` (case-insensitive name) in the text after an element name.
bool attr_of(const std::string& a, const char* want, std::string& out) {
  size_t i = 0;
  const size_t n = a.size();
  while (i < n) {
    while (i < n && (isspace((unsigned char)a[i]) || a[i] == '/')) i++;
    const size_t ns = i;
    while (i < n && !isspace((unsigned char)a[i]) && a[i] != '=' && a[i] != '/') i++;
    const std::string name = a.substr(ns, i - ns);
    while (i < n && isspace((unsigned char)a[i])) i++;
    std::string val;
    if (i < n && a[i] == '=') {
      i++;
      while (i < n && isspace((unsigned char)a[i])) i++;
      if (i < n && (a[i] == '"' || a[i] == '\'')) {
        const char q = a[i++];
        while (i < n && a[i] != q) val += a[i++];
        if (i < n) i++;
      } else {
        while (i < n && !isspace((unsigned char)a[i])) val += a[i++];
      }
    }
    if (!name.empty() && ieq(name.c_str(), want)) {
      out = val;
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------------------
// a flat JSON reader (feeds.json, news.json): objects of strings and numbers inside one named array
// ---------------------------------------------------------------------------------------------------------------
struct Js {
  const char* p;
  const char* e;

  void ws() {
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
  }
  bool eat(char c) {
    ws();
    if (p < e && *p == c) {
      p++;
      return true;
    }
    return false;
  }
  bool peek(char c) {
    ws();
    return p < e && *p == c;
  }
  static int hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
  }
  bool hex4(uint32_t* v) {
    if (e - p < 4) return false;
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) {
      const int h = hex(p[i]);
      if (h < 0) return false;
      r = r * 16 + (uint32_t)h;
    }
    p += 4;
    *v = r;
    return true;
  }
  // Decodes a string into out (cap bytes; out may be null to skip). *whole = false when it did not fit.
  bool str(char* out, size_t cap, bool* whole = nullptr) {
    ws();
    if (p >= e || *p != '"') return false;
    p++;
    size_t n = 0;
    bool full = false;
    auto put = [&](const char* s, size_t len) {
      if (!out || full) return;
      if (n + len > cap - 1) {
        full = true;
        return;
      }
      memcpy(out + n, s, len);
      n += len;
    };
    while (p < e) {
      const unsigned char c = (unsigned char)*p++;
      if (c == '"') {
        if (out) out[n] = 0;
        if (whole) *whole = !full;
        return true;
      }
      if (c < 0x20) return false;
      if (c != '\\') {
        const char ch = (char)c;
        put(&ch, 1);
        continue;
      }
      if (p >= e) return false;
      const char x = *p++;
      char b = 0;
      switch (x) {
        case '"': b = '"'; break;
        case '\\': b = '\\'; break;
        case '/': b = '/'; break;
        case 'b': b = '\b'; break;
        case 'f': b = '\f'; break;
        case 'n': b = '\n'; break;
        case 'r': b = '\r'; break;
        case 't': b = '\t'; break;
        case 'u': {
          uint32_t u;
          if (!hex4(&u)) return false;
          if (u >= 0xD800 && u < 0xDC00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            const char* save = p;
            p += 2;
            uint32_t lo;
            if (hex4(&lo) && lo >= 0xDC00 && lo < 0xE000) u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
            else p = save;
          }
          std::string t;
          utf8_put(t, u);
          put(t.data(), t.size());
          continue;
        }
        default: return false;
      }
      put(&b, 1);
    }
    return false;
  }
  bool num(double* v) {
    ws();
    char b[40];
    size_t i = 0;
    while (p < e && i < sizeof b - 1 && (strchr("+-.eE", *p) || (*p >= '0' && *p <= '9'))) b[i++] = *p++;
    b[i] = 0;
    char* end = nullptr;
    *v = strtod(b, &end);
    return i > 0 && end && !*end;
  }
  bool lit(const char* w) {
    const size_t n = strlen(w);
    if ((size_t)(e - p) >= n && !memcmp(p, w, n)) {
      p += n;
      return true;
    }
    return false;
  }
  bool skip(int depth) {
    if (depth > 8) return false;
    ws();
    if (p >= e) return false;
    if (*p == '"') return str(nullptr, 1);
    if (*p == '{' || *p == '[') {
      const char close = *p == '{' ? '}' : ']';
      const bool obj = *p == '{';
      p++;
      if (eat(close)) return true;
      for (;;) {
        if (obj) {
          if (!str(nullptr, 1) || !eat(':')) return false;
        }
        if (!skip(depth + 1)) return false;
        if (eat(',')) continue;
        return eat(close);
      }
    }
    if (lit("true") || lit("false") || lit("null")) return true;
    double d;
    return num(&d);
  }
};

// Walks {"v":1, ..., "<array_key>":[ {..}, {..} ], ...}. `member` is called for each member of each element object
// (positioned at its value, must consume it; returns false on a malformed value), `str_elem` for a bare string element,
// `begin` / `end` around every element, `top` for a top-level member other than the array (number members only).
struct Doc {
  const char* array_key;
  void* ctx;
  bool (*begin)(void*) = nullptr;
  bool (*member)(void*, Js&, const char* key) = nullptr;
  bool (*str_elem)(void*, Js&) = nullptr;
  void (*end)(void*) = nullptr;
  void (*top_num)(void*, const char* key, double v) = nullptr;
};

bool walk(const char* json, size_t n, const Doc& d, bool* saw_array) {
  *saw_array = false;
  Js j{json, json + n};
  if (!j.eat('{')) return false;
  if (j.eat('}')) return true;
  for (;;) {
    char key[24];
    bool whole = true;
    if (!j.str(key, sizeof key, &whole) || !j.eat(':')) return false;
    if (whole && !strcmp(key, d.array_key) && j.peek('[')) {
      j.eat('[');
      *saw_array = true;
      if (!j.eat(']')) {
        for (;;) {
          if (j.peek('{')) {
            j.eat('{');
            if (d.begin && !d.begin(d.ctx)) return false;
            if (!j.eat('}')) {
              for (;;) {
                char k[24];
                bool kw = true;
                if (!j.str(k, sizeof k, &kw) || !j.eat(':')) return false;
                if (!kw) k[0] = 0;
                if (!d.member(d.ctx, j, k)) return false;
                if (j.eat(',')) continue;
                if (!j.eat('}')) return false;
                break;
              }
            }
            if (d.end) d.end(d.ctx);
          } else if (j.peek('"') && d.str_elem) {
            if (!d.str_elem(d.ctx, j)) return false;
          } else if (!j.skip(0)) return false;
          if (j.eat(',')) continue;
          if (!j.eat(']')) return false;
          break;
        }
      }
    } else if (j.peek('"') || j.peek('{') || j.peek('[') || j.peek('t') || j.peek('f') || j.peek('n')) {
      if (!j.skip(0)) return false;
    } else {
      double v;
      if (!j.num(&v)) return false;
      if (d.top_num && whole) d.top_num(d.ctx, key, v);
    }
    if (j.eat(',')) continue;
    if (!j.eat('}')) return false;
    break;
  }
  j.ws();
  return j.p == j.e;
}

// Writes JSON text into a bounded buffer.
struct Out {
  char* b;
  size_t cap, n = 0;
  bool over = false;
  void put(const char* s, size_t len) {
    if (over || n + len + 1 > cap) {
      over = true;
      return;
    }
    memcpy(b + n, s, len);
    n += len;
    b[n] = 0;
  }
  void put(const char* s) { put(s, strlen(s)); }
  void esc(const char* s) {
    put("\"");
    for (; *s; s++) {
      const unsigned char c = (unsigned char)*s;
      if (c == '"' || c == '\\') {
        const char t[2] = {'\\', (char)c};
        put(t, 2);
      } else if (c < 0x20) {
        char t[8];
        snprintf(t, sizeof t, "\\u%04x", c);
        put(t);
      } else {
        const char ch = (char)c;
        put(&ch, 1);
      }
    }
    put("\"");
  }
};

// ---------------------------------------------------------------------------------------------------------------
// dates
// ---------------------------------------------------------------------------------------------------------------
int64_t days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t)era * 146097 + doe - 719468;
}

bool digits(const char*& p, int n, int* out) {  // exactly n digits
  int v = 0;
  for (int i = 0; i < n; i++) {
    if (!isdigit((unsigned char)p[i])) return false;
    v = v * 10 + (p[i] - '0');
  }
  p += n;
  *out = v;
  return true;
}
bool upto(const char*& p, int maxn, int* out) {  // 1..maxn digits
  int v = 0, k = 0;
  while (k < maxn && isdigit((unsigned char)*p)) {
    v = v * 10 + (*p++ - '0');
    k++;
  }
  *out = v;
  return k > 0;
}

int64_t finish_date(int y, int mo, int d, int h, int mi, int s, int off_min) {
  if (y < 1971 || y > 2200 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 24 || mi < 0 || mi > 59 || s < 0 || s > 60)
    return 0;
  const int64_t t = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s - (int64_t)off_min * 60;
  return t > 0 ? t : 0;
}

int zone_minutes(const char* p) {
  while (*p == ' ') p++;
  if (*p == '+' || *p == '-') {
    const int sign = *p == '-' ? -1 : 1;
    p++;
    int hh = 0, mm = 0;
    if (isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1])) {
      hh = (p[0] - '0') * 10 + (p[1] - '0');
      p += 2;
      if (*p == ':') p++;
      if (isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1])) mm = (p[0] - '0') * 10 + (p[1] - '0');
    }
    if (hh > 14 || mm > 59) return 0;
    return sign * (hh * 60 + mm);
  }
  struct Z {
    const char* n;
    int m;
  };
  static const Z kZones[] = {{"EST", -300}, {"EDT", -240}, {"CST", -360}, {"CDT", -300}, {"MST", -420}, {"MDT", -360},
                             {"PST", -480}, {"PDT", -420}, {"BST", 60},   {"CET", 60},   {"CEST", 120}, {"EET", 120},
                             {"EEST", 180}, {"JST", 540},  {"IST", 330}};
  char w[8];
  size_t i = 0;
  while (isalpha((unsigned char)p[i]) && i < sizeof w - 1) {
    w[i] = (char)toupper((unsigned char)p[i]);
    i++;
  }
  w[i] = 0;
  for (const Z& z : kZones)
    if (!strcmp(w, z.n)) return z.m;
  return 0;  // Z, UT, UTC, GMT, unknown
}

}  // namespace

int64_t parse_date(const char* s) {
  if (!s) return 0;
  while (*s && isspace((unsigned char)*s)) s++;
  const char* p = s;
  int y, mo = 1, d = 1, h = 0, mi = 0, sec = 0;
  if (isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1]) && isdigit((unsigned char)p[2]) && isdigit((unsigned char)p[3]) &&
      p[4] == '-') {
    if (!digits(p, 4, &y) || *p++ != '-' || !digits(p, 2, &mo) || *p++ != '-' || !digits(p, 2, &d)) return 0;
    if (*p == 'T' || *p == 't' || *p == ' ') {
      p++;
      if (!digits(p, 2, &h) || *p++ != ':' || !digits(p, 2, &mi)) return 0;
      if (*p == ':') {
        p++;
        if (!digits(p, 2, &sec)) return 0;
        if (*p == '.' || *p == ',') {
          p++;
          while (isdigit((unsigned char)*p)) p++;
        }
      }
      return finish_date(y, mo, d, h, mi, sec, zone_minutes(p));
    }
    return finish_date(y, mo, d, 0, 0, 0, 0);
  }
  // RFC 822: [Www,] d Mon yyyy [hh:mm[:ss]] [zone]
  if (isalpha((unsigned char)*p)) {
    while (isalpha((unsigned char)*p)) p++;
    if (*p == ',') p++;
    while (*p == ' ') p++;
  }
  if (!upto(p, 2, &d)) return 0;
  while (*p == ' ' || *p == '-') p++;
  static const char* const kMon[12] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
  mo = 0;
  if (isalpha((unsigned char)p[0]) && isalpha((unsigned char)p[1]) && isalpha((unsigned char)p[2])) {
    for (int i = 0; i < 12; i++)
      if (tolower((unsigned char)p[0]) == kMon[i][0] && tolower((unsigned char)p[1]) == kMon[i][1] &&
          tolower((unsigned char)p[2]) == kMon[i][2])
        mo = i + 1;
  }
  if (!mo) return 0;
  while (isalpha((unsigned char)*p)) p++;
  while (*p == ' ' || *p == '-') p++;
  const char* ys = p;
  if (!upto(p, 4, &y)) return 0;
  if (p - ys <= 2) y += y < 50 ? 2000 : 1900;
  while (*p == ' ') p++;
  if (isdigit((unsigned char)p[0])) {
    if (!upto(p, 2, &h) || *p++ != ':' || !upto(p, 2, &mi)) return 0;
    if (*p == ':') {
      p++;
      if (!upto(p, 2, &sec)) return 0;
    }
    return finish_date(y, mo, d, h, mi, sec, zone_minutes(p));
  }
  return finish_date(y, mo, d, 0, 0, 0, 0);
}

// ---------------------------------------------------------------------------------------------------------------
// feeds.json
// ---------------------------------------------------------------------------------------------------------------
bool normalise_url(const char* typed, char* out, size_t cap) {
  if (!typed || !out || cap < 2) return false;
  std::string s = trim(typed);
  if (s.empty()) return false;
  if (!is_http_url(s.c_str())) {
    if (s.find("://") != std::string::npos || s.find(':') != std::string::npos) return false;  // mailto:, ftp://, ...
    s = "https://" + s;
  }
  if (!url_ok(s, kUrlCap) || s.size() >= cap) return false;
  memcpy(out, s.c_str(), s.size() + 1);
  return true;
}

void host_name(const char* url, char* out, size_t cap) {
  out[0] = 0;
  if (!url) return;
  const char* p = strstr(url, "://");
  p = p ? p + 3 : url;
  if (!strncasecmp(p, "www.", 4)) p += 4;
  size_t n = 0;
  while (p[n] && p[n] != '/' && p[n] != '?' && p[n] != '#' && p[n] != ':') n++;
  copy_utf8(out, cap < kNameCap ? cap : kNameCap, p, n);
}

namespace {
struct FeedsCtx {
  Feed* out;
  int max, n = 0;
  Feed cur;
  bool cur_ok = true;
  bool has_url = false;
};

void feeds_commit(FeedsCtx* c) {
  if (!c->has_url || !c->cur_ok || c->n >= c->max) return;
  char norm[kUrlCap];
  if (!normalise_url(c->cur.url, norm, sizeof norm)) return;
  for (int i = 0; i < c->n; i++)
    if (ieq(c->out[i].url, norm)) return;
  Feed& f = c->out[c->n++];
  f = Feed();
  memcpy(f.url, norm, strlen(norm) + 1);
  std::string nm = clean_text(c->cur.name);
  copy_utf8(f.name, sizeof f.name, nm);
}
bool feeds_begin(void* ctx) {
  FeedsCtx* c = (FeedsCtx*)ctx;
  c->cur = Feed();
  c->cur_ok = true;
  c->has_url = false;
  return true;
}
bool feeds_member(void* ctx, Js& j, const char* key) {
  FeedsCtx* c = (FeedsCtx*)ctx;
  if (!strcmp(key, "url")) {
    bool whole = true;
    if (!j.str(c->cur.url, sizeof c->cur.url, &whole)) return false;
    c->has_url = true;
    if (!whole) c->cur_ok = false;  // a cut URL is a different URL
    return true;
  }
  if (!strcmp(key, "name")) return j.str(c->cur.name, sizeof c->cur.name);
  return j.skip(0);
}
bool feeds_str(void* ctx, Js& j) {
  FeedsCtx* c = (FeedsCtx*)ctx;
  feeds_begin(c);
  bool whole = true;
  if (!j.str(c->cur.url, sizeof c->cur.url, &whole)) return false;
  c->has_url = true;
  c->cur_ok = whole;
  feeds_commit(c);
  return true;
}
void feeds_end(void* ctx) { feeds_commit((FeedsCtx*)ctx); }
void feeds_top(void*, const char*, double) {}
}  // namespace

int parse_feeds_json(const char* json, size_t n, Feed* out, int max) {
  if (!json || n == 0 || n > kMaxFeedsDoc || !out || max <= 0) return -1;
  FeedsCtx c;
  c.out = out;
  c.max = max < kMaxFeeds ? max : kMaxFeeds;
  Doc d;
  d.array_key = "feeds";
  d.ctx = &c;
  d.begin = feeds_begin;
  d.member = feeds_member;
  d.str_elem = feeds_str;
  d.end = feeds_end;
  d.top_num = feeds_top;
  bool saw = false;
  if (!walk(json, n, d, &saw) || !saw) return -1;
  return c.n;
}

std::string feeds_json(const Feed* f, int n) {
  std::string o = "{\"v\":1,\"feeds\":[";
  char buf[2 * kUrlCap + 2 * kNameCap + 48];
  for (int i = 0; i < n; i++) {
    Out w{buf, sizeof buf};
    w.put("{\"name\":");
    w.esc(f[i].name);
    w.put(",\"url\":");
    w.esc(f[i].url);
    w.put("}");
    if (i) o += ',';
    o += buf;
  }
  o += "]}\n";
  return o;
}

bool add_feed(Feed* list, int* n, const char* name, const char* url) {
  if (!list || !n || *n >= kMaxFeeds) return false;
  char norm[kUrlCap];
  if (!normalise_url(url, norm, sizeof norm)) return false;
  for (int i = 0; i < *n; i++)
    if (ieq(list[i].url, norm)) return false;
  Feed& f = list[*n];
  f = Feed();
  memcpy(f.url, norm, strlen(norm) + 1);
  if (name && name[0]) {
    const std::string nm = clean_text(name);
    copy_utf8(f.name, sizeof f.name, nm);
  } else {
    host_name(norm, f.name, sizeof f.name);
  }
  (*n)++;
  return true;
}

void remove_feed(Feed* list, int* n, int index) {
  if (!list || !n || index < 0 || index >= *n) return;
  for (int i = index; i + 1 < *n; i++) list[i] = list[i + 1];
  (*n)--;
}

namespace {
// Reads a file into a PSRAM buffer (n + 1 bytes, NUL-terminated). Falls back to <path>.tmp like fsutil.
char* slurp_psram(const char* path, size_t max, size_t* len) {
  std::string tmp;
  const char* tries[2] = {path, nullptr};
  tmp = std::string(path) + ".tmp";
  tries[1] = tmp.c_str();
  for (const char* p : tries) {
    hal::fs::File* f = hal::fs::open(p, "r");
    if (!f) continue;
    const uint32_t sz = hal::fs::size(f);
    if (sz > max) {
      hal::fs::close(f);
      return nullptr;
    }
    char* b = (char*)hal::power::psram_alloc((size_t)sz + 1);
    if (!b) {
      hal::fs::close(f);
      return nullptr;
    }
    const size_t got = hal::fs::read(f, b, sz);
    hal::fs::close(f);
    if (got != sz) {
      hal::power::psram_free_block(b);
      return nullptr;
    }
    b[sz] = 0;
    *len = sz;
    return b;
  }
  return nullptr;
}
}  // namespace

int default_feeds(Feed* out, int max) {
  // ponytail: fixed publisher URLs verified 2026-11-14, publishers may move them; Manage feeds or Harbor edits the list.
  static const struct {
    const char* name;
    const char* url;
  } kPreset[] = {
      {"The Hindu", "https://www.thehindu.com/news/national/feeder/default.rss"},
      {"Times of India", "https://timesofindia.indiatimes.com/rssfeeds/-2128936835.cms"},
      {"Hindustan Times", "https://www.hindustantimes.com/feeds/rss/india-news/rssfeed.xml"},
      {"BBC World", "https://feeds.bbci.co.uk/news/world/rss.xml"},
      {"Al Jazeera", "https://www.aljazeera.com/xml/rss/all.xml"},
      {"NYT World", "https://rss.nytimes.com/services/xml/rss/nyt/World.xml"},
      {"Ars Technica", "https://feeds.arstechnica.com/arstechnica/index"},
      {"The Verge", "https://www.theverge.com/rss/index.xml"},
      {"Wired", "https://www.wired.com/feed/rss"},
  };
  int n = 0;
  for (const auto& p : kPreset) {
    if (n >= max || n >= kMaxFeeds) break;
    snprintf(out[n].name, sizeof out[n].name, "%s", p.name);
    snprintf(out[n].url, sizeof out[n].url, "%s", p.url);
    n++;
  }
  return n;
}

int load_feeds(Feed* out, int max) {
  if (!hal::fs::mounted()) return 0;
  if (!hal::fs::exists(kFeedsPath)) {
    Feed d[kMaxFeeds];
    const int n = default_feeds(d, kMaxFeeds);
    (void)save_feeds(d, n);  // best effort: a failed write just means the presets are offered again next time
    const int k = n < max ? n : max;
    for (int i = 0; i < k; i++) out[i] = d[i];
    return k;
  }
  size_t n = 0;
  char* b = slurp_psram(kFeedsPath, kMaxFeedsDoc, &n);
  if (!b) return 0;
  const int r = parse_feeds_json(b, n, out, max);
  hal::power::psram_free_block(b);
  return r > 0 ? r : 0;
}

bool save_feeds(const Feed* f, int n) {
  const std::string j = feeds_json(f, n);
  return sys::fsutil::write_atomic(kFeedsPath, j.data(), j.size());
}

// ---------------------------------------------------------------------------------------------------------------
// news.json
// ---------------------------------------------------------------------------------------------------------------
namespace {
struct NewsCtx {
  Headline* out;
  int cap, n = 0;
  int64_t fetched = 0;
  Headline cur;
};
bool news_begin(void* ctx) {
  ((NewsCtx*)ctx)->cur = Headline();
  return true;
}
bool news_member(void* ctx, Js& j, const char* key) {
  NewsCtx* c = (NewsCtx*)ctx;
  Headline& h = c->cur;
  if (!strcmp(key, "title")) return j.str(h.title, sizeof h.title);
  if (!strcmp(key, "source")) return j.str(h.source, sizeof h.source);
  if (!strcmp(key, "link")) {
    bool whole = true;
    if (!j.str(h.link, sizeof h.link, &whole)) return false;
    if (!whole) h.link[0] = 0;
    return true;
  }
  if (!strcmp(key, "time")) {
    double v;
    if (!j.num(&v)) return false;
    h.time = v > 0 && v < 4102444800.0 ? (int64_t)v : 0;
    return true;
  }
  return j.skip(0);
}
void news_end(void* ctx) {
  NewsCtx* c = (NewsCtx*)ctx;
  Headline& h = c->cur;
  if (c->n >= c->cap || !h.title[0]) return;
  if (h.link[0] && !is_http_url(h.link)) h.link[0] = 0;
  c->out[c->n++] = h;
}
void news_top(void* ctx, const char* key, double v) {
  if (!strcmp(key, "fetched") && v > 0 && v < 4102444800.0) ((NewsCtx*)ctx)->fetched = (int64_t)v;
}
}  // namespace

bool parse_news_json(const char* json, size_t n, Headline* out, int cap, int* count, int64_t* fetched) {
  if (!json || n == 0 || n > kMaxNewsDoc || !out || cap <= 0) return false;
  sys::perf::Boost boost;
  NewsCtx c;
  c.out = out;
  c.cap = cap;
  Doc d;
  d.array_key = "items";
  d.ctx = &c;
  d.begin = news_begin;
  d.member = news_member;
  d.end = news_end;
  d.top_num = news_top;
  bool saw = false;
  if (!walk(json, n, d, &saw) || !saw) return false;
  if (count) *count = c.n;
  if (fetched) *fetched = c.fetched;
  return true;
}

size_t news_json(const Headline* h, int n, int64_t fetched, char* buf, size_t cap) {
  Out w{buf, cap};
  char t[48];
  snprintf(t, sizeof t, "{\"v\":1,\"fetched\":%lld,\"items\":[", (long long)fetched);
  w.put(t);
  for (int i = 0; i < n; i++) {
    if (i) w.put(",");
    w.put("{\"title\":");
    w.esc(h[i].title);
    w.put(",\"source\":");
    w.esc(h[i].source);
    snprintf(t, sizeof t, ",\"time\":%lld,\"link\":", (long long)h[i].time);
    w.put(t);
    w.esc(h[i].link);
    w.put("}");
  }
  w.put("]}\n");
  return w.over ? 0 : w.n;
}

bool load_news(Headline* out, int cap, int* count, int64_t* fetched) {
  if (!hal::fs::mounted()) return false;
  size_t n = 0;
  char* b = slurp_psram(kNewsPath, kMaxNewsDoc, &n);
  if (!b) return false;
  const bool ok = parse_news_json(b, n, out, cap, count, fetched);
  hal::power::psram_free_block(b);
  return ok;
}

bool save_news(const Headline* h, int n, int64_t fetched) {
  char* b = (char*)hal::power::psram_alloc(kMaxNewsDoc);
  if (!b) return false;
  const size_t len = news_json(h, n, fetched, b, kMaxNewsDoc);
  const bool ok = len > 0 && sys::fsutil::write_atomic(kNewsPath, b, len);
  hal::power::psram_free_block(b);
  return ok;
}

// ---------------------------------------------------------------------------------------------------------------
// streaming parser
// ---------------------------------------------------------------------------------------------------------------
// ponytail: UTF-8 and ISO-8859-1 only (other declared charsets are read as UTF-8), tags matched by name without namespaces
// resolved, first kMaxItemsPerFeed items taken in document order; upgrade path: vendored expat from FreeInkBook.
Parser::Parser(EmitFn fn, void* ctx, int64_t now) : fn_(fn), ctx_(ctx), now_(now) {
  names_[0][0] = 0;
  title_[0] = link_[0] = guid_[0] = 0;
}

bool Parser::feed(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n && !stopped_; i++) byte(p[i]);
  return !stopped_;
}

void Parser::finish() {
  // An item whose closing tag never came (a truncated download) is lost; everything closed was already delivered.
  st_ = St::Text;
}

void Parser::text_byte(uint8_t c) {
  if (fld_ == Fld::None || text_.size() >= kTextCap) return;
  if (latin1_ && c >= 0x80) {
    text_ += (char)(0xC0 | (c >> 6));
    text_ += (char)(0x80 | (c & 63));
  } else {
    text_ += (char)c;
  }
}

void Parser::cdata_byte(uint8_t c) {
  if (c == '&') {
    for (const char* s = "&amp;"; *s; s++) text_byte((uint8_t)*s);
  } else {
    text_byte(c);
  }
}

void Parser::byte(uint8_t c) {
  switch (st_) {
    case St::Text:
      if (c == '<') {
        st_ = St::Tag;
        tag_.clear();
        quote_ = 0;
        after_eq_ = false;
        tag_over_ = false;
      } else {
        text_byte(c);
      }
      return;
    case St::Comment:
      if (c == '-') dashes_++;
      else if (c == '>' && dashes_ >= 2) st_ = St::Text;
      else dashes_ = 0;
      return;
    case St::CData:
      if (c == ']') {
        brk_++;
        return;
      }
      if (c == '>' && brk_ >= 2) {
        for (int i = 0; i < brk_ - 2; i++) cdata_byte(']');
        brk_ = 0;
        st_ = St::Text;
        return;
      }
      for (int i = 0; i < brk_; i++) cdata_byte(']');
      brk_ = 0;
      cdata_byte(c);
      return;
    case St::Tag:
      break;
  }
  if (!tag_over_) {
    if (tag_.size() < kTagCap) tag_ += (char)c;
    else tag_over_ = true;
  }
  if (!tag_over_ && tag_.size() == 3 && tag_ == "!--") {
    st_ = St::Comment;
    dashes_ = 0;
    return;
  }
  if (!tag_over_ && tag_.size() == 8 && tag_ == "![CDATA[") {
    st_ = St::CData;
    brk_ = 0;
    return;
  }
  if (quote_) {
    if (c == (uint8_t)quote_) quote_ = 0;
  } else if ((c == '"' || c == '\'') && after_eq_) {
    quote_ = (char)c;
    after_eq_ = false;
  } else if (c == '>') {
    st_ = St::Text;
    if (!tag_over_) {
      tag_.pop_back();
      tag_done();
    }
  } else if (c == '=') {
    after_eq_ = true;
  } else if (!isspace(c)) {
    after_eq_ = false;
  }
}

void Parser::tag_done() {
  if (tag_.empty()) return;
  const char c0 = tag_[0];
  if (c0 == '?') {
    const std::string l = lower(tag_);
    if (l.find("encoding") != std::string::npos &&
        (l.find("iso-8859-1") != std::string::npos || l.find("latin1") != std::string::npos ||
         l.find("windows-1252") != std::string::npos || l.find("iso-8859-15") != std::string::npos))
      latin1_ = true;
    return;
  }
  if (c0 == '!') return;
  size_t i = c0 == '/' ? 1 : 0;
  while (i < tag_.size() && isspace((unsigned char)tag_[i])) i++;
  size_t ns = i;
  while (i < tag_.size() && !isspace((unsigned char)tag_[i]) && tag_[i] != '/') i++;
  const std::string name = lower(tag_.substr(ns, i - ns));
  if (name.empty()) return;
  if (c0 == '/') {
    close(name);
    return;
  }
  const bool self = tag_.back() == '/';
  open(name, tag_.substr(i), self);
  if (self && !stopped_) close(name);
}

void Parser::open(const std::string& name, const std::string& attrs, bool self_close) {
  if (depth_ >= kDepth) {
    stopped_ = true;
    return;
  }
  snprintf(names_[depth_], sizeof names_[depth_], "%s", name.c_str());
  depth_++;
  if (depth_ == 1 && (name == "rss" || name == "feed" || name == "rdf:rdf")) root_ = true;
  if (!in_item_ && (name == "item" || name == "entry") && depth_ >= 2) {
    in_item_ = true;
    item_depth_ = depth_;
    title_[0] = link_[0] = guid_[0] = 0;
    pub_ = upd_ = 0;
    fld_ = Fld::None;
    link_from_href_ = link_alt_ = false;
    return;
  }
  Fld f = Fld::None;
  if (in_item_ && depth_ == item_depth_ + 1) {
    if (name == "title") f = Fld::Title;
    else if (name == "link") {
      std::string href;
      if (attr_of(attrs, "href", href)) {
        std::string rel;
        const bool have_rel = attr_of(attrs, "rel", rel);
        const bool alt = !have_rel || ieq(trim(rel).c_str(), "alternate");
        href = trim(xml_decode(href));
        if (alt && url_ok(href, kLinkCap) && (!link_[0] || (have_rel && !link_alt_))) {
          memcpy(link_, href.c_str(), href.size() + 1);
          link_from_href_ = true;
          link_alt_ = have_rel;
        }
      } else {
        f = Fld::Link;
      }
    } else if (name == "guid") f = Fld::Guid;
    else if (name == "pubdate" || name == "dc:date" || name == "published") f = Fld::Pub;
    else if (name == "updated") f = Fld::Upd;
  } else if (!in_item_ && name == "title" && depth_ <= 3 && !feed_title_[0]) {
    f = Fld::FeedTitle;
  }
  if (f != Fld::None && !self_close) {
    fld_ = f;
    fld_depth_ = depth_;
    text_.clear();
  }
}

void Parser::close(const std::string& name) {
  char nm[16];
  snprintf(nm, sizeof nm, "%s", name.c_str());
  int idx = -1;
  for (int i = depth_ - 1; i >= 0; i--)
    if (!strcmp(names_[i], nm)) {
      idx = i;
      break;
    }
  if (idx < 0) return;
  depth_ = idx;
  if (fld_ != Fld::None && depth_ < fld_depth_) {
    end_field();
    fld_ = Fld::None;
  }
  if (in_item_ && depth_ < item_depth_) {
    in_item_ = false;
    end_item();
  }
}

void Parser::end_field() {
  switch (fld_) {
    case Fld::Title: {
      const std::string t = clean_text(xml_decode(text_));
      copy_utf8(title_, sizeof title_, t);
      break;
    }
    case Fld::FeedTitle: {
      const std::string t = clean_text(xml_decode(text_));
      copy_utf8(feed_title_, sizeof feed_title_, t);
      break;
    }
    case Fld::Link: {
      const std::string u = trim(xml_decode(text_));
      if (url_ok(u, kLinkCap) && !link_from_href_) memcpy(link_, u.c_str(), u.size() + 1);
      break;
    }
    case Fld::Guid: {
      const std::string u = trim(xml_decode(text_));
      if (url_ok(u, kLinkCap)) memcpy(guid_, u.c_str(), u.size() + 1);
      break;
    }
    case Fld::Pub:
      if (!pub_) pub_ = parse_date(xml_decode(text_).c_str());
      break;
    case Fld::Upd:
      if (!upd_) upd_ = parse_date(xml_decode(text_).c_str());
      break;
    case Fld::None: break;
  }
  text_.clear();
}

void Parser::end_item() {
  link_from_href_ = false;
  link_alt_ = false;
  if (!title_[0]) {
    link_[0] = 0;
    return;
  }
  Headline h;
  memcpy(h.title, title_, sizeof h.title);
  memcpy(h.link, link_[0] ? link_ : guid_, sizeof h.link);
  memcpy(h.source, feed_title_, sizeof h.source);
  int64_t t = pub_ ? pub_ : upd_;
  if (now_ > 0 && t > now_ + 86400) t = now_;  // a date in the future is a feed bug: show it as now
  h.time = t;
  link_[0] = 0;
  items_++;
  if (fn_) fn_(ctx_, h);
  if (items_ >= kMaxItemsPerFeed) stopped_ = true;
}

// ---------------------------------------------------------------------------------------------------------------
// merging
// ---------------------------------------------------------------------------------------------------------------
void Collector::add(const Headline& h) {
  for (int i = 0; i < n_; i++) {
    if (h.link[0] || h_[i].link[0]) {
      if (!strcmp(h.link, h_[i].link)) return;
    } else if (!strcmp(h.title, h_[i].title) && !strcmp(h.source, h_[i].source)) {
      return;
    }
  }
  // ponytail: undated items (time 0) sort after every dated one; upgrade path: stamp them with the fetch time.
  int pos = 0;
  while (pos < n_ && h_[pos].time >= h.time) pos++;
  if (pos >= cap_) return;
  const int last = n_ < cap_ ? n_ : cap_ - 1;  // the entry that falls off the end when full
  for (int i = last; i > pos; i--) h_[i] = h_[i - 1];
  h_[pos] = h;
  if (n_ < cap_) n_++;
}

// ---------------------------------------------------------------------------------------------------------------
// network
// ---------------------------------------------------------------------------------------------------------------
namespace {
struct FetchCtx {
  Collector* col;
  const Feed* feed;
  Parser* parser;
  size_t bytes = 0;
  bool capped = false, aborted = false;
};
void emit_cb(void* ctx, const Headline& h) {
  FetchCtx* c = (FetchCtx*)ctx;
  Headline o = h;
  if (c->feed->name[0]) snprintf(o.source, sizeof o.source, "%s", c->feed->name);
  else if (!o.source[0]) host_name(c->feed->url, o.source, sizeof o.source);
  c->col->add(o);
}
bool body_sink(void* ctx, const uint8_t* p, size_t n) {
  FetchCtx* c = (FetchCtx*)ctx;
  if (c->bytes + n > kMaxFeedBytes) {
    n = kMaxFeedBytes - c->bytes;
    c->capped = true;
  }
  c->bytes += n;
  const bool more = c->parser->feed(p, n) && !c->capped;
  if (!more) c->aborted = true;  // the HAL reports an abort with its own code (-2 on the host, -4 on the device)
  return more;
}
}  // namespace

Err fetch_feed(const Feed& f, Collector& out, int* http_status) {
  if (http_status) *http_status = 0;
  if (!is_http_url(f.url)) return Err::BadFeed;
  sys::perf::Boost boost;
  const int64_t now = hal::clock::rtc_ok() ? hal::clock::now() : 0;
  FetchCtx ctx;
  ctx.col = &out;
  ctx.feed = &f;
  Parser parser(emit_cb, &ctx, now);
  ctx.parser = &parser;
  hal::net::Req rq = {};
  rq.method = "GET";
  rq.url = f.url;
  rq.hdr[0] = "Accept: application/rss+xml, application/atom+xml, application/xml;q=0.9, text/xml;q=0.8, */*;q=0.5";
  // max_bytes is only a backstop: the sink enforces kMaxFeedBytes itself so a longer feed is cut, not refused.
  const int st = hal::net::http(rq, body_sink, &ctx, 16u * 1024 * 1024);
  parser.finish();
  if (http_status) *http_status = st;
  if (!ctx.aborted) {
    if (st < 0) return Err::Offline;
    if (st != 200) return Err::Http;
  }
  if (!parser.recognised() || parser.items() == 0) return ctx.capped ? Err::TooLarge : Err::BadFeed;
  return Err::Ok;
}

Err refresh(const Feed* feeds, int n, Headline* out, int cap, int* out_n, int64_t* fetched, Report* rep) {
  Report local;
  Report& r = rep ? *rep : local;
  r = Report();
  if (out_n) *out_n = 0;
  if (!feeds || n <= 0) return Err::NoFeeds;
  Collector col(out, cap);
  for (int i = 0; i < n; i++) {
    sys::watchdog::feed();
    const Err e = fetch_feed(feeds[i], col);
    if (e == Err::Ok) {
      r.ok++;
    } else {
      if (!r.failed) {
        r.first_error = e;
        snprintf(r.failed_name, sizeof r.failed_name, "%s", feeds[i].name[0] ? feeds[i].name : feeds[i].url);
      }
      r.failed++;
    }
  }
  if (r.ok == 0) return r.first_error;
  const int64_t now = hal::clock::rtc_ok() ? hal::clock::now() : 0;
  if (out_n) *out_n = col.count();
  if (fetched) *fetched = now;
  if (!save_news(out, col.count(), now)) return Err::Io;
  return Err::Ok;
}

}  // namespace feeds
}  // namespace net
