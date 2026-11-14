#include "net/gsnap.h"

#include <stdlib.h>
#include <string.h>

#include "hal/fs.h"
#include "hal/power.h"

namespace net {
namespace gsnap {
namespace {

// A flat JSON reader: one object holding "fetched" and an "items" array of objects of strings and numbers.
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
  // Decodes a string into out (cap bytes, null = skip). Too long: cut at a character boundary, the rest is consumed.
  // Control characters (raw or escaped) become spaces.
  bool str(char* out, size_t cap) {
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
    auto utf8 = [&](uint32_t c) {
      char b[4];
      size_t l;
      if (c < 0x80) {
        b[0] = (char)c;
        l = 1;
      } else if (c < 0x800) {
        b[0] = (char)(0xC0 | (c >> 6));
        b[1] = (char)(0x80 | (c & 63));
        l = 2;
      } else if (c < 0x10000) {
        b[0] = (char)(0xE0 | (c >> 12));
        b[1] = (char)(0x80 | ((c >> 6) & 63));
        b[2] = (char)(0x80 | (c & 63));
        l = 3;
      } else {
        b[0] = (char)(0xF0 | (c >> 18));
        b[1] = (char)(0x80 | ((c >> 12) & 63));
        b[2] = (char)(0x80 | ((c >> 6) & 63));
        b[3] = (char)(0x80 | (c & 63));
        l = 4;
      }
      put(b, l);
    };
    while (p < e) {
      const unsigned char c = (unsigned char)*p++;
      if (c == '"') {
        if (out) out[n] = 0;
        return true;
      }
      if (c < 0x20) return false;
      if (c != '\\') {
        if (c < 0x80) {
          const char ch = (char)c;
          put(&ch, 1);
        } else {  // keep a multi-byte sequence whole
          const char* s = p - 1;
          size_t l = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
          if ((size_t)(e - s) < l) return false;
          put(s, l);
          p = s + l;
        }
        continue;
      }
      if (p >= e) return false;
      const char x = *p++;
      switch (x) {
        case 'n':
        case 'r':
        case 't':
        case 'b':
        case 'f': put(" ", 1); break;
        case '"':
        case '\\':
        case '/': put(&x, 1); break;
        case 'u': {
          uint32_t v;
          if (!hex4(&v)) return false;
          if (v >= 0xD800 && v < 0xDC00) {
            uint32_t lo;
            if (e - p >= 2 && p[0] == '\\' && p[1] == 'u') {
              p += 2;
              if (!hex4(&lo)) return false;
              v = lo >= 0xDC00 && lo < 0xE000 ? 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00) : 0xFFFD;
            } else v = 0xFFFD;
          } else if (v >= 0xDC00 && v < 0xE000) v = 0xFFFD;
          if (v < 0x20) put(" ", 1);
          else utf8(v);
          break;
        }
        default: return false;
      }
    }
    return false;
  }
  bool num(double* v) {
    ws();
    char buf[40];
    size_t n = 0;
    while (p < e && n < sizeof buf - 1 && (*p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E' || (*p >= '0' && *p <= '9')))
      buf[n++] = *p++;
    if (!n) return false;
    buf[n] = 0;
    char* end = nullptr;
    *v = strtod(buf, &end);
    return end && !*end;
  }
  bool skip(int depth) {
    if (depth > 8) return false;
    ws();
    if (p >= e) return false;
    if (*p == '"') return str(nullptr, 1);
    if (*p == '{' || *p == '[') {
      const char close = *p == '{' ? '}' : ']';
      p++;
      if (eat(close)) return true;
      for (;;) {
        if (close == '}' && (!str(nullptr, 1) || !eat(':'))) return false;
        if (!skip(depth + 1)) return false;
        if (eat(',')) continue;
        return eat(close);
      }
    }
    if (!strncmp(p, "true", 4) && e - p >= 4) return p += 4, true;
    if (!strncmp(p, "false", 5) && e - p >= 5) return p += 5, true;
    if (!strncmp(p, "null", 4) && e - p >= 4) return p += 4, true;
    double v;
    return num(&v);
  }
  // A number, or null / anything else skipped (a non-number counts as 0).
  bool num_or_skip(double* v) {
    ws();
    if (p < e && (*p == '-' || (*p >= '0' && *p <= '9'))) return num(v);
    *v = 0;
    return skip(0);
  }
};

struct Walk {
  void* ctx;
  bool (*begin)(void*);
  bool (*member)(void*, Js&, const char*);
  void (*end)(void*);
  int64_t fetched = 0;
};

bool walk(const char* json, size_t n, Walk& w, bool* saw) {
  *saw = false;
  Js j{json, json + n};
  if (!j.eat('{')) return false;
  if (j.eat('}')) return true;
  for (;;) {
    char key[16];
    if (!j.str(key, sizeof key) || !j.eat(':')) return false;
    if (!strcmp(key, "items") && j.peek('[')) {
      j.eat('[');
      *saw = true;
      if (!j.eat(']')) {
        for (;;) {
          if (j.peek('{')) {
            j.eat('{');
            if (!w.begin(w.ctx)) return false;
            if (!j.eat('}')) {
              for (;;) {
                char k[16];
                if (!j.str(k, sizeof k) || !j.eat(':')) return false;
                if (!w.member(w.ctx, j, k)) return false;
                if (j.eat(',')) continue;
                if (!j.eat('}')) return false;
                break;
              }
            }
            w.end(w.ctx);
          } else if (!j.skip(0)) return false;
          if (j.eat(',')) continue;
          if (!j.eat(']')) return false;
          break;
        }
      }
    } else if (!strcmp(key, "fetched")) {
      double v;
      if (!j.num_or_skip(&v)) return false;
      w.fetched = v > 0 && v < 4102444800.0 ? (int64_t)v : 0;
    } else if (!j.skip(0)) return false;
    if (j.eat(',')) continue;
    if (!j.eat('}')) return false;
    break;
  }
  j.ws();
  return j.p == j.e;
}

int64_t to_time(double v) { return v > 0 && v < 4102444800.0 ? (int64_t)v : 0; }

struct MailCtx {
  Mail* out;
  int cap, n = 0;
  Mail cur;
};
bool mail_begin(void* c) {
  ((MailCtx*)c)->cur = Mail();
  return true;
}
bool mail_member(void* ctx, Js& j, const char* k) {
  Mail& m = ((MailCtx*)ctx)->cur;
  if (!strcmp(k, "from")) return j.str(m.from, sizeof m.from);
  if (!strcmp(k, "subject")) return j.str(m.subject, sizeof m.subject);
  if (!strcmp(k, "snippet")) return j.str(m.snippet, sizeof m.snippet);
  if (!strcmp(k, "date")) {
    double v;
    if (!j.num_or_skip(&v)) return false;
    m.date = to_time(v);
    return true;
  }
  return j.skip(0);
}
void mail_end(void* ctx) {
  MailCtx* c = (MailCtx*)ctx;
  if (c->n >= c->cap || !c->cur.subject[0]) return;
  c->out[c->n++] = c->cur;
}

struct FileCtx {
  File* out;
  int cap, n = 0;
  File cur;
};
bool file_begin(void* c) {
  ((FileCtx*)c)->cur = File();
  return true;
}
bool file_member(void* ctx, Js& j, const char* k) {
  File& f = ((FileCtx*)ctx)->cur;
  if (!strcmp(k, "name")) return j.str(f.name, sizeof f.name);
  if (!strcmp(k, "type")) return j.str(f.type, sizeof f.type);
  if (!strcmp(k, "modified")) {
    double v;
    if (!j.num_or_skip(&v)) return false;
    f.modified = to_time(v);
    return true;
  }
  if (!strcmp(k, "size")) {
    double v;
    if (!j.num_or_skip(&v)) return false;
    f.size = v > 0 && v < 1e15 ? (int64_t)v : 0;
    return true;
  }
  return j.skip(0);
}
void file_end(void* ctx) {
  FileCtx* c = (FileCtx*)ctx;
  if (c->n >= c->cap || !c->cur.name[0]) return;
  c->out[c->n++] = c->cur;
}

char* slurp(const char* path, size_t* len) {
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return nullptr;
  const uint32_t sz = hal::fs::size(f);
  if (sz == 0 || sz > kMaxDoc) {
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
}  // namespace

bool parse_mail(const char* json, size_t n, Mail* out, int cap, int* count, int64_t* fetched) {
  if (!json || n == 0 || n > kMaxDoc || !out || cap <= 0) return false;
  MailCtx c;
  c.out = out;
  c.cap = cap;
  Walk w{&c, mail_begin, mail_member, mail_end};
  bool saw = false;
  if (!walk(json, n, w, &saw) || !saw) return false;
  if (count) *count = c.n;
  if (fetched) *fetched = w.fetched;
  return true;
}

bool parse_drive(const char* json, size_t n, File* out, int cap, int* count, int64_t* fetched) {
  if (!json || n == 0 || n > kMaxDoc || !out || cap <= 0) return false;
  FileCtx c;
  c.out = out;
  c.cap = cap;
  Walk w{&c, file_begin, file_member, file_end};
  bool saw = false;
  if (!walk(json, n, w, &saw) || !saw) return false;
  if (count) *count = c.n;
  if (fetched) *fetched = w.fetched;
  return true;
}

bool load_mail(Mail* out, int cap, int* count, int64_t* fetched) {
  if (!hal::fs::mounted()) return false;
  size_t n = 0;
  char* b = slurp(kMailPath, &n);
  if (!b) return false;
  const bool ok = parse_mail(b, n, out, cap, count, fetched);
  hal::power::psram_free_block(b);
  return ok;
}

bool load_drive(File* out, int cap, int* count, int64_t* fetched) {
  if (!hal::fs::mounted()) return false;
  size_t n = 0;
  char* b = slurp(kDrivePath, &n);
  if (!b) return false;
  const bool ok = parse_drive(b, n, out, cap, count, fetched);
  hal::power::psram_free_block(b);
  return ok;
}

}  // namespace gsnap
}  // namespace net
