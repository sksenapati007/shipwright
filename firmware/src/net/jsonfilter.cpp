#include "net/jsonfilter.h"

#include <string.h>

#include "hal/power.h"

namespace net::jsonfilter {
namespace {

struct Out {
  char* buf = nullptr;
  size_t n = 0, cap = 0, max = 0;
  uint8_t err = 0;  // 1 too large, 2 no memory
  bool put(const char* p, size_t len) {
    if (err) return false;
    if (n + len + 1 > max) {
      err = 1;
      return false;
    }
    if (n + len + 1 > cap) {
      size_t nc = cap ? cap * 2 : 1024;
      while (nc < n + len + 1) nc *= 2;
      if (nc > max) nc = max;
      // ponytail: alloc-copy-free growth (the HAL has no realloc), upgrade path: hal::power::psram_realloc.
      char* nb = static_cast<char*>(hal::power::psram_alloc(nc));
      if (!nb) {
        err = 2;
        return false;
      }
      if (buf) {
        memcpy(nb, buf, n);
        hal::power::psram_free_block(buf);
      }
      buf = nb;
      cap = nc;
    }
    memcpy(buf + n, p, len);
    n += len;
    buf[n] = 0;
    return true;
  }
  bool putc(char c) { return put(&c, 1); }
  void free_buf() {
    if (buf) hal::power::psram_free_block(buf);
    buf = nullptr;
    n = cap = 0;
  }
};

struct Scan {
  const char* s;
  size_t n, i = 0;
  bool bad = false;
  Out* out = nullptr;

  void ws() {
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
  }
  bool fail() {
    bad = true;
    return false;
  }
  // string at s[i] == '"'; *b/*len span the raw text between the quotes.
  bool str(const char** b, size_t* len) {
    if (i >= n || s[i] != '"') return fail();
    const size_t st = ++i;
    while (i < n) {
      const unsigned char c = (unsigned char)s[i];
      if (c == '"') {
        *b = s + st;
        *len = i - st;
        i++;
        return true;
      }
      if (c < 0x20) return fail();
      if (c == '\\') {
        i++;
        if (i >= n) return fail();
        const char e = s[i];
        if (e == 'u') {
          if (i + 4 >= n) return fail();
          for (int k = 1; k <= 4; k++) {
            const char h = s[i + k];
            if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F'))) return fail();
          }
          i += 4;
        } else if (!strchr("\"\\/bfnrt", e) || e == 0) {
          return fail();
        }
      }
      i++;
    }
    return fail();
  }
  bool digits() {
    const size_t st = i;
    while (i < n && s[i] >= '0' && s[i] <= '9') i++;
    return i > st;
  }
  bool num() {
    if (i < n && s[i] == '-') i++;
    if (i >= n) return fail();
    if (s[i] == '0') i++;
    else if (!digits()) return fail();
    if (i < n && s[i] == '.') {
      i++;
      if (!digits()) return fail();
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
      i++;
      if (i < n && (s[i] == '+' || s[i] == '-')) i++;
      if (!digits()) return fail();
    }
    return true;
  }
  bool lit(const char* w) {
    const size_t l = strlen(w);
    if (i + l > n || memcmp(s + i, w, l) != 0) return fail();
    i += l;
    return true;
  }
  bool skip(int depth) {
    ws();
    if (i >= n) return fail();
    switch (s[i]) {
      case '{': {
        if (depth >= MAX_DEPTH) return fail();
        i++;
        ws();
        if (i < n && s[i] == '}') return i++, true;
        for (;;) {
          ws();
          const char* kb;
          size_t kl;
          if (!str(&kb, &kl)) return false;
          ws();
          if (i >= n || s[i] != ':') return fail();
          i++;
          if (!skip(depth + 1)) return false;
          ws();
          if (i < n && s[i] == ',') {
            i++;
            continue;
          }
          if (i < n && s[i] == '}') return i++, true;
          return fail();
        }
      }
      case '[': {
        if (depth >= MAX_DEPTH) return fail();
        i++;
        ws();
        if (i < n && s[i] == ']') return i++, true;
        for (;;) {
          if (!skip(depth + 1)) return false;
          ws();
          if (i < n && s[i] == ',') {
            i++;
            continue;
          }
          if (i < n && s[i] == ']') return i++, true;
          return fail();
        }
      }
      case '"': {
        const char* b;
        size_t l;
        return str(&b, &l);
      }
      case 't': return lit("true");
      case 'f': return lit("false");
      case 'n': return lit("null");
      default: return num();
    }
  }
};

// Does the raw (escaped) key equal the segment? Only ASCII escapes are decoded; picked names are ASCII.
bool key_eq(const char* raw, size_t rl, const char* seg, size_t sl) {
  if (!memchr(raw, '\\', rl)) return rl == sl && memcmp(raw, seg, sl) == 0;
  char tmp[72];
  size_t k = 0;
  for (size_t j = 0; j < rl; j++) {
    char c = raw[j];
    if (c == '\\') {
      if (++j >= rl) return false;
      c = raw[j];
      if (c == 'u') {
        if (j + 4 >= rl) return false;
        unsigned v = 0;
        for (int q = 1; q <= 4; q++) {
          const char h = raw[j + q];
          v = v * 16 + (unsigned)(h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
        }
        j += 4;
        if (v >= 0x80) return false;
        c = (char)v;
      } else if (c == 'n') c = '\n';
      else if (c == 't') c = '\t';
      else if (c == 'r') c = '\r';
      else if (c == 'b') c = '\b';
      else if (c == 'f') c = '\f';
    }
    if (k >= sizeof tmp) return false;
    tmp[k++] = c;
  }
  return k == sl && memcmp(tmp, seg, sl) == 0;
}

const char* seg_end(const char* p) {
  while (*p && *p != '.') p++;
  return p;
}

// Emits value at s[i] filtered by the active path suffixes. Scalars with a path still pending are dropped
// (*kept false); the root and array elements decide what to do about that.
bool emit(Scan& sc, const char* const* suf, int nsuf, int depth, bool* kept) {
  sc.ws();
  if (sc.i >= sc.n) return sc.fail();
  Out& out = *sc.out;
  const char c = sc.s[sc.i];
  if (c != '{' && c != '[') {
    *kept = false;
    return sc.skip(depth);
  }
  *kept = true;
  if (depth >= MAX_DEPTH) return sc.fail();
  const bool obj = c == '{';
  const char close = obj ? '}' : ']';
  sc.i++;
  if (!out.putc(c)) return false;
  bool first = true;
  sc.ws();
  if (sc.i < sc.n && sc.s[sc.i] == close) {
    sc.i++;
    return out.putc(close);
  }
  for (;;) {
    const size_t mark = out.n;
    if (!first && !out.putc(',')) return false;
    bool wrote = false;
    if (obj) {
      sc.ws();
      const char* kb;
      size_t kl;
      const size_t kstart = sc.i;
      if (!sc.str(&kb, &kl)) return false;
      sc.ws();
      if (sc.i >= sc.n || sc.s[sc.i] != ':') return sc.fail();
      sc.i++;
      bool full = false;
      const char* sub[MAX_PICKS];
      int nsub = 0;
      for (int k = 0; k < nsuf; k++) {
        const char* e = seg_end(suf[k]);
        if (!key_eq(kb, kl, suf[k], (size_t)(e - suf[k]))) continue;
        if (!*e) full = true;
        else sub[nsub++] = e + 1;
      }
      if (full) {
        sc.ws();
        const size_t vs = sc.i;
        if (!sc.skip(depth + 1)) return false;
        if (!out.put(sc.s + kstart, (size_t)(kb + kl + 1 - (sc.s + kstart))) || !out.putc(':') ||
            !out.put(sc.s + vs, sc.i - vs))
          return false;
        wrote = true;
      } else if (nsub > 0) {
        if (!out.put(sc.s + kstart, (size_t)(kb + kl + 1 - (sc.s + kstart))) || !out.putc(':')) return false;
        bool k2;
        if (!emit(sc, sub, nsub, depth + 1, &k2)) return false;
        wrote = k2;  // a scalar where a path continued: the key is rolled back below
      } else if (!sc.skip(depth + 1)) {
        return false;
      }
    } else {
      bool k2;
      if (!emit(sc, suf, nsuf, depth + 1, &k2)) return false;
      wrote = k2;
    }
    if (wrote) {
      first = false;
    } else {
      out.n = mark;
      if (out.buf) out.buf[out.n] = 0;
    }
    sc.ws();
    if (sc.i < sc.n && sc.s[sc.i] == ',') {
      sc.i++;
      continue;
    }
    if (sc.i < sc.n && sc.s[sc.i] == close) {
      sc.i++;
      return out.putc(close);
    }
    return sc.fail();
  }
}

bool begin_picks(const Picks& p, const char** suf) {
  for (int k = 0; k < p.n; k++) suf[k] = p.path[k];
  return true;
}

Result finish(const Scan& sc, const Out& out) {
  if (out.err == 1) return Result::TooLarge;
  if (out.err == 2) return Result::NoMemory;
  return sc.bad ? Result::BadJson : Result::Ok;
}

}  // namespace

bool path_ok(const char* p) {
  if (!p || !*p) return false;
  const size_t n = strlen(p);
  if (n > 64) return false;
  if (p[0] == '.' || p[n - 1] == '.') return false;
  for (size_t i = 1; i < n; i++)
    if (p[i] == '.' && p[i - 1] == '.') return false;
  return true;
}

Result pick(const char* in, size_t n, const Picks& picks, char** out, size_t* out_n) {
  *out = nullptr;
  *out_n = 0;
  Out o;
  o.max = PICK_OUT_MAX;
  Scan sc{in, n};
  sc.out = &o;
  const char* suf[MAX_PICKS];
  begin_picks(picks, suf);
  bool kept = false;
  bool ok = emit(sc, suf, picks.n, 0, &kept);
  if (ok) {
    sc.ws();
    if (sc.i != sc.n) ok = sc.fail();
  }
  if (ok && !kept) ok = o.put("null", 4);  // a scalar document has no fields to keep
  if (!ok) {
    const Result r = finish(sc, o);
    o.free_buf();
    return r == Result::Ok ? Result::BadJson : r;
  }
  *out = o.buf;
  *out_n = o.n;
  return Result::Ok;
}

void free_out(char* out) {
  if (out) hal::power::psram_free_block(out);
}

Result rows(const char* in, size_t n, const char* rows_path, const Picks* picks, RowFn fn, void* ctx, size_t* count) {
  *count = 0;
  Out o;
  o.max = ROW_MAX;
  Scan sc{in, n};
  sc.out = &o;
  const char* suf[MAX_PICKS];
  if (picks) begin_picks(*picks, suf);
  const bool root = !rows_path || !*rows_path || !strcmp(rows_path, ".");

  // Walk to the array.
  const char* seg = rows_path;
  bool ok = true;
  int depth = 0;
  if (!root) {
    for (;;) {
      sc.ws();
      if (sc.i >= sc.n || sc.s[sc.i] != '{' || depth >= MAX_DEPTH) {
        ok = sc.fail();
        break;
      }
      sc.i++;
      const char* e = seg_end(seg);
      bool found = false;
      sc.ws();
      if (sc.i < sc.n && sc.s[sc.i] == '}') {
        ok = sc.fail();  // path not present
        break;
      }
      for (;;) {
        sc.ws();
        const char* kb;
        size_t kl;
        if (!sc.str(&kb, &kl)) {
          ok = false;
          break;
        }
        sc.ws();
        if (sc.i >= sc.n || sc.s[sc.i] != ':') {
          ok = sc.fail();
          break;
        }
        sc.i++;
        if (key_eq(kb, kl, seg, (size_t)(e - seg))) {
          found = true;
          break;
        }
        if (!sc.skip(depth + 1)) {
          ok = false;
          break;
        }
        sc.ws();
        if (sc.i < sc.n && sc.s[sc.i] == ',') {
          sc.i++;
          continue;
        }
        ok = sc.fail();  // object ended without the key
        break;
      }
      if (!ok || !found) break;
      depth++;
      if (!*e) break;
      seg = e + 1;
    }
    if (!ok) return Result::BadJson;
  }
  sc.ws();
  if (sc.i >= sc.n || sc.s[sc.i] != '[' || depth >= MAX_DEPTH) return Result::BadJson;
  sc.i++;
  sc.ws();
  if (sc.i < sc.n && sc.s[sc.i] == ']') return Result::Ok;
  for (;;) {
    sc.ws();
    const size_t vs = sc.i;
    const char* json;
    size_t jl;
    if (picks) {
      o.n = 0;
      if (o.buf) o.buf[0] = 0;
      bool kept = false;
      if (!emit(sc, suf, picks->n, depth + 1, &kept)) {
        const Result r = finish(sc, o);
        o.free_buf();
        return r == Result::Ok ? Result::BadJson : r;
      }
      if (!kept && !o.put("null", 4)) {
        const Result r = finish(sc, o);
        o.free_buf();
        return r;
      }
      json = o.buf;
      jl = o.n;
    } else {
      if (!sc.skip(depth + 1)) return Result::BadJson;
      json = sc.s + vs;
      jl = sc.i - vs;
    }
    (*count)++;
    const bool more = fn(ctx, json, jl);
    if (!more) {
      o.free_buf();
      return Result::Ok;
    }
    sc.ws();
    if (sc.i < sc.n && sc.s[sc.i] == ',') {
      sc.i++;
      continue;
    }
    if (sc.i < sc.n && sc.s[sc.i] == ']') break;
    o.free_buf();
    return Result::BadJson;
  }
  o.free_buf();
  return Result::Ok;
}

}  // namespace net::jsonfilter
