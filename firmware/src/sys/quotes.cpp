#include "sys/quotes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <string>

#include "hal/fs.h"
#include "hal/kv.h"
#include "hal/net.h"
#include "sys/fsutil.h"

namespace sys::quotes {
int builtin_count() { return data::kEntryCount; }

int online_id(const char* text) {
  uint32_t h = 2166136261u;  // FNV-1a
  for (; *text; text++) h = (h ^ (uint8_t)*text) * 16777619u;
  return 1000 + (int)(h % 9000u);
}

bool builtin_at(int i, Quote* out) {
  if (i < 0 || i >= data::kEntryCount || !out) return false;
  *out = Quote();
  snprintf(out->text, sizeof out->text, "%s", data::kEntries[i].text);
  snprintf(out->author, sizeof out->author, "%s", data::kAuthors[data::kEntries[i].author]);
  out->online = false;
  out->id = i;
  return true;
}

static bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
int day_of_year(int y, int m, int d) {
  static const int dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (y < 1 || m < 1 || m > 12 || d < 1) return 0;
  const int len = dim[m - 1] + (m == 2 && leap(y) ? 1 : 0);
  if (d > len) return 0;
  int n = d;
  for (int i = 0; i < m - 1; i++) n += dim[i] + (i == 1 && leap(y) ? 1 : 0);
  return n;
}
int builtin_index(int y, int m, int d) {
  const int doy = day_of_year(y, m, d);
  return doy ? (doy - 1) % data::kEntryCount : -1;
}
int date_key(int y, int m, int d) { return day_of_year(y, m, d) ? y * 10000 + m * 100 + d : 0; }

// ---------------------------------------------------------------- cleaning
namespace {
// Decodes one UTF-8 character at s (n bytes left); returns its length (0 = malformed).
int utf8_next(const char* s, size_t n, uint32_t* cp) {
  const uint8_t c = (uint8_t)s[0];
  if (c < 0x80) {
    *cp = c;
    return 1;
  }
  int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
  if (!len || (size_t)len > n) return 0;
  uint32_t v = c & (0xFFu >> (len + 1));
  for (int i = 1; i < len; i++) {
    if (((uint8_t)s[i] & 0xC0) != 0x80) return 0;
    v = (v << 6) | ((uint8_t)s[i] & 0x3F);
  }
  *cp = v;
  return len;
}
void put_utf8(std::string& o, uint32_t cp) {
  if (cp < 0x80) o += (char)cp;
  else if (cp < 0x800) {
    o += (char)(0xC0 | (cp >> 6));
    o += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    o += (char)(0xE0 | (cp >> 12));
    o += (char)(0x80 | ((cp >> 6) & 0x3F));
    o += (char)(0x80 | (cp & 0x3F));
  } else {
    o += (char)(0xF0 | (cp >> 18));
    o += (char)(0x80 | ((cp >> 12) & 0x3F));
    o += (char)(0x80 | ((cp >> 6) & 0x3F));
    o += (char)(0x80 | (cp & 0x3F));
  }
}
// HTML entity at s (starts with '&'): the code point and the length consumed, 0 when it is not one we know.
int entity(const char* s, size_t n, uint32_t* cp) {
  const char* semi = (const char*)memchr(s, ';', n < 10 ? n : 10);
  if (!semi) return 0;
  const size_t len = (size_t)(semi - s) + 1;
  struct E {
    const char* name;
    uint32_t cp;
  };
  static const E kE[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}, {"&nbsp;", ' '},
                         {"&rsquo;", '\''}, {"&lsquo;", '\''}, {"&ldquo;", '"'}, {"&rdquo;", '"'}, {"&mdash;", '-'}, {"&ndash;", '-'},
                         {"&hellip;", 0x2026}};
  for (const E& e : kE)
    if (strlen(e.name) == len && !memcmp(s, e.name, len)) {
      *cp = e.cp;
      return (int)len;
    }
  if (len > 3 && s[1] == '#') {
    char tmp[12];
    snprintf(tmp, sizeof tmp, "%.*s", (int)(len - 3), s + 2);
    char* end = nullptr;
    const long v = (tmp[0] == 'x' || tmp[0] == 'X') ? strtol(tmp + 1, &end, 16) : strtol(tmp, &end, 10);
    if (end && !*end && v > 0 && v < 0x110000) {
      *cp = (uint32_t)v;
      return (int)len;
    }
  }
  return 0;
}
}  // namespace

bool clean_text(const char* in, size_t n, uint32_t max_cp, char* out, size_t cap) {
  if (!in || !out || cap < 2) return false;
  std::string o;
  bool space = true;  // collapses runs, trims the start
  size_t i = 0;
  while (i < n) {
    uint32_t cp = 0;
    if (in[i] == '<') {  // a tag: dropped up to '>' (an unclosed one drops the rest)
      const char* gt = (const char*)memchr(in + i, '>', n - i);
      if (!gt) break;
      i = (size_t)(gt - in) + 1;
      if (!space) {  // <br> and block tags separate words
        o += ' ';
        space = true;
      }
      continue;
    }
    if (in[i] == '&') {
      const int e = entity(in + i, n - i, &cp);
      if (e) i += (size_t)e;
      else {
        cp = '&';
        i++;
      }
    } else {
      const int l = utf8_next(in + i, n - i, &cp);
      if (!l) return false;
      i += (size_t)l;
    }
    switch (cp) {  // typographic characters become ASCII
      case 0x2018: case 0x2019: case 0x201A: case 0x2032: cp = '\''; break;
      case 0x201C: case 0x201D: case 0x201E: case 0x2033: cp = '"'; break;
      case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212: cp = '-'; break;
      case 0x00A0: case 0x2009: case 0x200A: case 0x202F: case 0x2002: case 0x2003: cp = ' '; break;
      default: break;
    }
    if (cp == 0x2026) {  // ellipsis
      o += "...";
      space = false;
      continue;
    }
    if (cp == '\t' || cp == '\n' || cp == '\r') cp = ' ';
    if (cp == 0xAD || cp == 0x200B || cp == 0x200C || cp == 0x200D || cp == 0xFEFF) continue;  // invisible
    if (cp == ' ') {
      if (!space) o += ' ';
      space = true;
      continue;
    }
    const bool ok = (cp >= 0x21 && cp <= 0x7E) || (cp >= 0xA1 && cp <= max_cp);
    if (!ok) return false;
    put_utf8(o, cp);
    space = false;
  }
  while (!o.empty() && o.back() == ' ') o.pop_back();
  if (o.empty() || o.size() > cap - 1) return false;
  memcpy(out, o.data(), o.size());
  out[o.size()] = 0;
  return true;
}

// ---------------------------------------------------------------- JSON
namespace {
void skip_ws(const char*& p, const char* e) {
  while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
}
int hexv(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
bool hex4(const char* p, const char* e, uint32_t* v) {
  if (e - p < 4) return false;
  uint32_t r = 0;
  for (int i = 0; i < 4; i++) {
    const int h = hexv(p[i]);
    if (h < 0) return false;
    r = r * 16 + (uint32_t)h;
  }
  *v = r;
  return true;
}
// A JSON string at p (on the opening quote) decoded to UTF-8 into `out`; p ends after the closing quote.
bool json_string(const char*& p, const char* e, std::string& out) {
  if (p >= e || *p != '"') return false;
  p++;
  out.clear();
  while (p < e && *p != '"') {
    if (out.size() > 4096) return false;
    if (*p == '\\') {
      p++;
      if (p >= e) return false;
      switch (*p) {
        case 'n': case 't': case 'r': out += ' '; p++; break;
        case 'b': case 'f': p++; break;
        case 'u': {
          uint32_t v;
          if (!hex4(p + 1, e, &v)) return false;
          p += 5;
          if (v >= 0xD800 && v < 0xDC00) {  // surrogate pair
            uint32_t lo;
            if (e - p >= 6 && p[0] == '\\' && p[1] == 'u' && hex4(p + 2, e, &lo) && lo >= 0xDC00 && lo < 0xE000) {
              v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
              p += 6;
            } else {
              return false;
            }
          }
          put_utf8(out, v);
          break;
        }
        default: out += *p; p++; break;  // \" \\ \/
      }
    } else {
      out += *p++;
    }
  }
  if (p >= e) return false;
  p++;
  return true;
}
// Skips one JSON value (string, number, literal, or a nested object / array).
bool skip_value(const char*& p, const char* e) {
  skip_ws(p, e);
  if (p >= e) return false;
  if (*p == '"') {
    std::string tmp;
    return json_string(p, e, tmp);
  }
  if (*p == '{' || *p == '[') {
    int depth = 0;
    while (p < e) {
      if (*p == '"') {
        std::string tmp;
        if (!json_string(p, e, tmp)) return false;
        continue;
      }
      if (*p == '{' || *p == '[') depth++;
      else if (*p == '}' || *p == ']') depth--;
      p++;
      if (depth == 0) return true;
    }
    return false;
  }
  while (p < e && *p != ',' && *p != '}' && *p != ']') p++;
  return true;
}
// Reads the string members "q" and "a" and the number "d" of the first object in json.
struct Fields {
  std::string q, a;
  bool have_q = false, have_a = false;
  long d = 0;
  bool have_d = false;
};
bool read_object(const char* json, size_t n, Fields* f) {
  const char* p = json;
  const char* e = json + n;
  skip_ws(p, e);
  if (p < e && *p == '[') {
    p++;
    skip_ws(p, e);
  }
  if (p >= e || *p != '{') return false;
  p++;
  for (;;) {
    skip_ws(p, e);
    if (p < e && *p == '}') return true;
    std::string key;
    if (!json_string(p, e, key)) return false;
    skip_ws(p, e);
    if (p >= e || *p != ':') return false;
    p++;
    skip_ws(p, e);
    if (key == "q" && p < e && *p == '"') {
      if (!json_string(p, e, f->q)) return false;
      f->have_q = true;
    } else if (key == "a" && p < e && *p == '"') {
      if (!json_string(p, e, f->a)) return false;
      f->have_a = true;
    } else if (key == "d" && p < e && (*p == '-' || (*p >= '0' && *p <= '9'))) {
      char* end = nullptr;
      f->d = strtol(p, &end, 10);
      f->have_d = end != p;
      p = end ? end : p;
    } else if (!skip_value(p, e)) {
      return false;
    }
    skip_ws(p, e);
    if (p < e && *p == ',') p++;
    else if (p < e && *p == '}') return true;
    else return false;
  }
}
bool fill(const Fields& f, Quote* out) {
  if (!f.have_q || !f.have_a) return false;
  Quote q;
  if (!clean_text(f.q.data(), f.q.size(), 0xFF, q.text, sizeof q.text)) return false;
  if (!clean_text(f.a.data(), f.a.size(), 0x17F, q.author, sizeof q.author)) return false;
  if (!strcasecmp(q.author, "zenquotes.io") || !strncasecmp(q.text, "Too many requests", 17)) return false;  // the rate-limit notice
  q.online = true;
  q.id = online_id(q.text);
  *out = q;
  return true;
}
std::string escape(const char* s) {
  std::string o;
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') o += '\\';
    o += *s;
  }
  return o;
}
}  // namespace

bool parse_zenquotes(const char* json, size_t n, Quote* out) {
  Fields f;
  if (!json || !out || !read_object(json, n, &f)) return false;
  return fill(f, out);
}

bool save_online(int key, const Quote& q) {
  if (!key || !hal::fs::mounted()) return false;
  char head[40];
  snprintf(head, sizeof head, "{\"v\":1,\"d\":%d,\"q\":\"", key);
  std::string j = head;
  j += escape(q.text);
  j += "\",\"a\":\"";
  j += escape(q.author);
  j += "\"}";
  return sys::fsutil::write_atomic(kPath, j.data(), j.size());
}

bool load_online(int key, Quote* out) {
  if (!key || !hal::fs::mounted()) return false;
  std::string t;
  if (!sys::fsutil::read_file(kPath, t, 4096)) return false;
  Fields f;
  if (!read_object(t.data(), t.size(), &f) || !f.have_d || f.d != key) return false;
  return fill(f, out);  // validated again: the card may hold anything
}

bool today(int y, int m, int d, Quote* out) {
  const int key = date_key(y, m, d);
  if (!key || !out) return false;
  if (load_online(key, out)) return true;
  return builtin_at(builtin_index(y, m, d), out);
}

// ---------------------------------------------------------------- fetching
namespace {
struct Body {
  std::string s;
  bool over = false;
};
bool sink(void* ctx, const uint8_t* p, size_t n) {
  Body* b = static_cast<Body*>(ctx);
  if (b->s.size() + n > 4096) {
    b->over = true;
    return false;
  }
  b->s.append(reinterpret_cast<const char*>(p), n);
  return true;
}
}  // namespace

bool fetch_due(int key) {
  if (!key) return false;
  char v[16];
  return !(hal::kv::get("sw", "lk_qd", v, sizeof v) && atoi(v) == key);
}

Fetch fetch_if_due(int key) {
  if (!key || !hal::fs::mounted() || !fetch_due(key)) return Fetch::NotDue;
  if (!hal::net::joined()) return Fetch::NoWifi;
  char v[16];
  snprintf(v, sizeof v, "%d", key);
  hal::kv::set("sw", "lk_qd", v);  // recorded first: a crash or a failure never causes a second request that day
  Body b;
  hal::net::Req rq = {};
  rq.method = "GET";
  rq.url = kUrl;
  rq.hdr[0] = "User-Agent: Shipwright/1";
  rq.hdr[1] = "Accept: application/json";
  const int st = hal::net::http(rq, sink, &b, 4097);
  if (st != 200 || b.over) return Fetch::Failed;
  Quote q;
  if (!parse_zenquotes(b.s.data(), b.s.size(), &q)) return Fetch::Failed;
  return save_online(key, q) ? Fetch::Ok : Fetch::Failed;
}

}  // namespace sys::quotes
