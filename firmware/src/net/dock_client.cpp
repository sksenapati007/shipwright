#include "net/dock_client.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

extern "C" {
#include "sha256.h"
}

#include "hal/fs.h"
#include "hal/net.h"
#include "hal/power.h"
#include "net/http_util.h"
#include "sys/fsutil.h"
#include "sys/settings.h"
#include "sys/watchdog.h"

namespace net {
namespace dock {

void Catalog::release() {
  if (buf) hal::power::psram_free_block(buf);
  if (items) hal::power::psram_free_block(items);
  if (assets) hal::power::psram_free_block(assets);
  buf = nullptr;
  items = nullptr;
  assets = nullptr;
  n_items = n_assets = skipped = 0;
  base = updated = "";
  fw = Firmware();
  fallback_base[0] = 0;
}

const char* message(Err e) {
  switch (e) {
    case Err::Ok: return "";
    case Err::TooLarge: return "Catalogue too large";
    case Err::BadJson: return "Catalogue is not valid";
    case Err::BadFormat: return "Unsupported catalogue";
    case Err::TooMany: return "Catalogue has too many items";
    case Err::NoMemory: return "Low memory";
    case Err::Offline: return "Cannot reach the Dock";
    case Err::Http: return "Dock server error";
    case Err::NoCache: return "No saved catalogue";
  }
  return "";
}

char* alloc_buffer(size_t n) {
  if (n > kMaxCatalogBytes) return nullptr;
  return (char*)hal::power::psram_alloc(n + 1);
}

namespace {

// ---------------------------------------------------------------------------------------------------------------
// In-place JSON reader. Strings are decoded over their own raw bytes (the decoded form is never longer than the raw
// one), so a returned `const char*` stays valid for the life of the buffer.
// ---------------------------------------------------------------------------------------------------------------
struct Reader {
  char* s;
  size_t n, i = 0;
  bool bad = false;

  bool fail() {
    bad = true;
    return false;
  }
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
  bool peek(char c) {
    ws();
    return i < n && s[i] == c;
  }
  static int hex4(const char* p) {
    int v = 0;
    for (int k = 0; k < 4; k++) {
      const char c = p[k];
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0) return -1;
      v = v * 16 + d;
    }
    return v;
  }
  // At an opening quote. Decodes in place, NUL-terminates, returns the start (nullptr on error).
  char* str() {
    ws();
    if (i >= n || s[i] != '"') {
      fail();
      return nullptr;
    }
    i++;
    char* start = s + i;
    size_t w = i;
    while (i < n) {
      unsigned char c = (unsigned char)s[i];
      if (c == '"') {
        s[w] = 0;
        i++;
        return start;
      }
      if (c < 0x20) break;
      if (c != '\\') {
        s[w++] = (char)c;
        i++;
        continue;
      }
      if (i + 1 >= n) break;
      const char e = s[i + 1];
      i += 2;
      switch (e) {
        case '"': s[w++] = '"'; break;
        case '\\': s[w++] = '\\'; break;
        case '/': s[w++] = '/'; break;
        case 'b': s[w++] = '\b'; break;
        case 'f': s[w++] = '\f'; break;
        case 'n': s[w++] = '\n'; break;
        case 'r': s[w++] = '\r'; break;
        case 't': s[w++] = '\t'; break;
        case 'u': {
          if (i + 4 > n) {
            fail();
            return nullptr;
          }
          int v = hex4(s + i);
          i += 4;
          if (v < 0) {
            fail();
            return nullptr;
          }
          if (v >= 0xD800 && v < 0xDC00 && i + 6 <= n && s[i] == '\\' && s[i + 1] == 'u') {
            const int lo = hex4(s + i + 2);
            if (lo >= 0xDC00 && lo < 0xE000) {
              v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
              i += 6;
            }
          }
          if (v == 0) {
            fail();
            return nullptr;
          }
          if (v < 0x80) s[w++] = (char)v;
          else if (v < 0x800) {
            s[w++] = (char)(0xC0 | (v >> 6));
            s[w++] = (char)(0x80 | (v & 0x3F));
          } else if (v < 0x10000) {
            s[w++] = (char)(0xE0 | (v >> 12));
            s[w++] = (char)(0x80 | ((v >> 6) & 0x3F));
            s[w++] = (char)(0x80 | (v & 0x3F));
          } else {
            s[w++] = (char)(0xF0 | (v >> 18));
            s[w++] = (char)(0x80 | ((v >> 12) & 0x3F));
            s[w++] = (char)(0x80 | ((v >> 6) & 0x3F));
            s[w++] = (char)(0x80 | (v & 0x3F));
          }
          break;
        }
        default: fail(); return nullptr;
      }
    }
    fail();
    return nullptr;
  }
  // Non-negative integer token; false (and `ok` = false) for anything else, token consumed either way.
  bool integer(long long& v) {
    ws();
    const size_t st = i;
    while (i < n && (isdigit((unsigned char)s[i]) || s[i] == '-' || s[i] == '+' || s[i] == '.' || s[i] == 'e' || s[i] == 'E')) i++;
    if (i == st) {
      fail();
      return false;
    }
    if (i - st > 12) return false;
    long long x = 0;
    for (size_t k = st; k < i; k++) {
      if (!isdigit((unsigned char)s[k])) return false;
      x = x * 10 + (s[k] - '0');
    }
    v = x;
    return true;
  }
  // Skips any value. depth bounds the recursion.
  bool skip(int depth = 0) {
    if (depth > 8) return fail();
    ws();
    if (i >= n) return fail();
    const char c = s[i];
    if (c == '"') return str() != nullptr;
    if (c == '{' || c == '[') {
      const char close = c == '{' ? '}' : ']';
      i++;
      if (eat(close)) return true;
      for (;;) {
        if (c == '{') {
          if (!str() || !eat(':')) return fail();
        }
        if (!skip(depth + 1)) return false;
        if (eat(',')) continue;
        if (eat(close)) return true;
        return fail();
      }
    }
    const size_t st = i;
    while (i < n && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ' && s[i] != '\n' && s[i] != '\r' && s[i] != '\t') i++;
    return i > st ? true : fail();
  }
};

bool is_sha(const char* h) {
  if (!h || strlen(h) != 64) return false;
  for (int k = 0; k < 64; k++)
    if (!((h[k] >= '0' && h[k] <= '9') || (h[k] >= 'a' && h[k] <= 'f'))) return false;
  return true;
}

bool id_ok(const char* id) {
  if (!id) return false;
  const size_t n = strlen(id);
  if (n < 1 || n > 32) return false;
  for (size_t k = 0; k < n; k++) {
    const char c = id[k];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
  }
  return true;
}

void lower_sha(char* h) {
  for (; *h; h++) *h = (char)tolower((unsigned char)*h);
}

struct Builder {
  Reader r;
  Catalog& c;
  bool dock_seen = false;
  int dock_ver = 0;
  bool items_seen = false;
  Err err = Err::Ok;
  Builder(char* b, size_t nn, Catalog& cc) : r{b, nn}, c(cc) {}

  bool put_str(const char*& dst, bool& ok) {
    char* v = r.str();
    if (!v) return false;
    dst = v;
    (void)ok;
    return true;
  }
  // A string field of an object whose value may be any type: wrong type marks the object bad and skips it.
  bool str_field(const char*& dst, bool& ok) {
    r.ws();
    if (r.i < r.n && r.s[r.i] == '"') return put_str(dst, ok);
    ok = false;
    return r.skip();
  }
  bool int_field(long long& v, bool& ok) {
    r.ws();
    if (r.i < r.n && (isdigit((unsigned char)r.s[r.i]) || r.s[r.i] == '-')) {
      if (!r.integer(v)) ok = false;
      return !r.bad;
    }
    ok = false;
    return r.skip();
  }

  bool asset(Asset& a, bool& ok) {
    a.path = "";
    a.size = 0;
    a.sha[0] = 0;
    if (!r.eat('{')) return r.fail();
    bool good = true, have_path = false, have_size = false, have_sha = false;
    if (!r.eat('}')) {
      for (;;) {
        const char* key = r.str();
        if (!key || !r.eat(':')) return r.fail();
        if (!strcmp(key, "path")) {
          if (!str_field(a.path, good)) return false;
          have_path = true;
        } else if (!strcmp(key, "size")) {
          long long v = 0;
          if (!int_field(v, good)) return false;
          if (v <= 0 || v > kMaxAssetBytes) good = false;
          a.size = (uint32_t)v;
          have_size = true;
        } else if (!strcmp(key, "sha256")) {
          const char* h = "";
          if (!str_field(h, good)) return false;
          if (strlen(h) == 64) memcpy(a.sha, h, 65);
          have_sha = true;
        } else if (!r.skip()) return false;
        if (r.eat(',')) continue;
        if (r.eat('}')) break;
        return r.fail();
      }
    }
    lower_sha(a.sha);
    if (!have_path || !have_size || !have_sha || !a.path[0] || !is_sha(a.sha)) good = false;
    if (!good) ok = false;
    return true;
  }

  // One entry of "items". Appends to c.items when valid, counts a skip otherwise.
  bool item() {
    r.ws();
    if (!(r.i < r.n && r.s[r.i] == '{')) {
      c.skipped++;
      return r.skip();
    }
    r.i++;
    Item it;
    memset(&it, 0, sizeof it);
    it.id = it.title = it.summary = it.author = it.version = it.path = it.url = "";
    it.tag = "other";
    it.kind = Kind::Ship;
    it.api = 1;
    bool ok = true, have_kind = false, have_size = false;
    const int asset_mark = c.n_assets;
    int nassets = 0;
    if (!r.eat('}')) {
      for (;;) {
        const char* key = r.str();
        if (!key || !r.eat(':')) return r.fail();
        if (!strcmp(key, "id")) { if (!str_field(it.id, ok)) return false; }
        else if (!strcmp(key, "title")) { if (!str_field(it.title, ok)) return false; }
        else if (!strcmp(key, "summary")) { if (!str_field(it.summary, ok)) return false; }
        else if (!strcmp(key, "author")) { if (!str_field(it.author, ok)) return false; }
        else if (!strcmp(key, "version")) { if (!str_field(it.version, ok)) return false; }
        else if (!strcmp(key, "path")) { if (!str_field(it.path, ok)) return false; }
        else if (!strcmp(key, "url")) { if (!str_field(it.url, ok)) return false; }
        else if (!strcmp(key, "kind")) {
          const char* k = "";
          if (!str_field(k, ok)) return false;
          have_kind = true;
          if (!strcmp(k, "ship")) it.kind = Kind::Ship;
          else if (!strcmp(k, "book")) it.kind = Kind::Book;
          else if (!strcmp(k, "art")) it.kind = Kind::Art;
          else ok = false;
        } else if (!strcmp(key, "sha256")) {
          const char* h = "";
          if (!str_field(h, ok)) return false;
          if (strlen(h) == 64) memcpy(it.sha, h, 65);
        } else if (!strcmp(key, "api")) {
          long long v = 1;
          if (!int_field(v, ok)) return false;
          it.api = v > 1000 ? 1000 : (int)v;
        } else if (!strcmp(key, "size")) {
          long long v = 0;
          if (!int_field(v, ok)) return false;
          have_size = true;
          it.size = v > (long long)0xFFFFFFFFu ? 0 : (uint32_t)v;
        } else if (!strcmp(key, "tags")) {
          if (!r.eat('[')) {
            ok = false;
            if (!r.skip()) return false;
          } else if (!r.eat(']')) {
            bool first = true;
            for (;;) {
              r.ws();
              if (r.i < r.n && r.s[r.i] == '"') {
                const char* t = r.str();
                if (!t) return false;
                if (first && t[0]) it.tag = t;
              } else if (!r.skip()) return false;
              first = false;
              if (r.eat(',')) continue;
              if (r.eat(']')) break;
              return r.fail();
            }
          }
        } else if (!strcmp(key, "assets")) {
          if (!r.eat('[')) {
            ok = false;
            if (!r.skip()) return false;
          } else if (!r.eat(']')) {
            for (;;) {
              Asset a;
              if (c.n_assets >= kMaxAssets || nassets >= kMaxAssetsPerItem) {
                ok = false;
                if (!r.skip()) return false;
              } else {
                bool aok = true;
                if (!asset(a, aok)) return false;
                if (aok) {
                  c.assets[c.n_assets++] = a;
                  nassets++;
                } else ok = false;
              }
              if (r.eat(',')) continue;
              if (r.eat(']')) break;
              return r.fail();
            }
          }
        } else if (!r.skip()) return false;
        if (r.eat(',')) continue;
        if (r.eat('}')) break;
        return r.fail();
      }
    }
    lower_sha(it.sha);
    // Validation: the plan 3.3 rules.
    if (!id_ok(it.id) || !have_kind || !it.title[0] || !it.version[0] || !have_size || !is_sha(it.sha)) ok = false;
    const uint32_t cap = it.kind == Kind::Ship ? kMaxShipBytes : it.kind == Kind::Art ? kMaxAssetBytes : kMaxBookBytes;
    if (it.size == 0 || it.size > cap) ok = false;
    if (it.kind == Kind::Ship && !it.path[0] && !it.url[0]) ok = false;
    if (it.kind == Kind::Book && !it.path[0] && !it.url[0]) ok = false;
    if (it.kind == Kind::Art && !it.path[0] && !it.url[0]) ok = false;
    if (it.kind != Kind::Ship && nassets) ok = false;
    for (int k = 0; k < c.n_items && ok; k++)
      if (!strcmp(c.items[k].id, it.id)) ok = false;  // duplicate id: first wins
    if (!ok) {
      c.n_assets = asset_mark;
      c.skipped++;
      return true;
    }
    if (c.n_items >= kMaxItems) {
      err = Err::TooMany;
      return false;
    }
    it.asset_first = asset_mark;
    it.asset_count = nassets;
    c.items[c.n_items++] = it;
    return true;
  }

  bool items_array() {
    items_seen = true;
    if (!r.eat('[')) return r.fail();
    if (r.eat(']')) return true;
    for (;;) {
      if (!item()) return false;
      if (r.eat(',')) continue;
      if (r.eat(']')) return true;
      return r.fail();
    }
  }

  bool firmware() {
    r.ws();
    if (!(r.i < r.n && r.s[r.i] == '{')) return r.skip();
    r.i++;
    Firmware f;
    bool ok = true;
    if (!r.eat('}')) {
      for (;;) {
        const char* key = r.str();
        if (!key || !r.eat(':')) return r.fail();
        if (!strcmp(key, "board")) { if (!str_field(f.board, ok)) return false; }
        else if (!strcmp(key, "version")) { if (!str_field(f.version, ok)) return false; }
        else if (!strcmp(key, "path")) { if (!str_field(f.path, ok)) return false; }
        else if (!strcmp(key, "notes")) { if (!str_field(f.notes, ok)) return false; }
        else if (!strcmp(key, "size")) {
          long long v = 0;
          if (!int_field(v, ok)) return false;
          f.size = (uint32_t)v;
        } else if (!strcmp(key, "sha256")) {
          const char* h = "";
          if (!str_field(h, ok)) return false;
          if (strlen(h) == 64) memcpy(f.sha, h, 65);
        } else if (!r.skip()) return false;
        if (r.eat(',')) continue;
        if (r.eat('}')) break;
        return r.fail();
      }
    }
    lower_sha(f.sha);
    f.present = ok && is_sha(f.sha) && f.size > 0 && f.path[0] && !strcmp(f.board, "x4c");
    c.fw = f;
    return true;
  }

  bool top() {
    if (!r.eat('{')) return r.fail();
    if (r.eat('}')) return true;
    for (;;) {
      const char* key = r.str();
      if (!key || !r.eat(':')) return r.fail();
      if (!strcmp(key, "dock")) {
        long long v = 0;
        r.ws();
        dock_seen = true;
        if (!r.integer(v)) return r.bad ? false : (dock_ver = -1, true);
        dock_ver = (int)v;
      } else if (!strcmp(key, "updated")) {
        bool ok = true;
        if (!str_field(c.updated, ok)) return false;
      } else if (!strcmp(key, "base")) {
        bool ok = true;
        if (!str_field(c.base, ok)) return false;
      } else if (!strcmp(key, "firmware")) {
        if (!firmware()) return false;
      } else if (!strcmp(key, "items")) {
        if (!items_array()) return false;
      } else if (!r.skip()) return false;
      if (r.eat(',')) continue;
      if (r.eat('}')) return true;
      return r.fail();
    }
  }
};

}  // namespace

Err parse_owned(Catalog& out, char* buf, size_t n) {
  out.release();
  out.buf = buf;
  if (!buf) return Err::NoMemory;
  if (n > kMaxCatalogBytes) {
    out.release();
    return Err::TooLarge;
  }
  buf[n] = 0;
  out.items = (Item*)hal::power::psram_alloc(sizeof(Item) * kMaxItems);
  out.assets = (Asset*)hal::power::psram_alloc(sizeof(Asset) * kMaxAssets);
  if (!out.items || !out.assets) {
    out.release();
    return Err::NoMemory;
  }
  Builder b(buf, n, out);
  const bool ok = b.top();
  Err e = Err::Ok;
  if (!ok) e = b.err != Err::Ok ? b.err : Err::BadJson;
  else {
    b.r.ws();
    if (b.r.i != b.r.n) e = Err::BadJson;  // trailing garbage
    else if (!b.dock_seen || b.dock_ver != 1 || !b.items_seen) e = Err::BadFormat;
  }
  if (e != Err::Ok) {
    out.release();
    return e;
  }
  return Err::Ok;
}

Err parse_copy(Catalog& out, const char* json, size_t n) {
  if (n > kMaxCatalogBytes) return Err::TooLarge;
  char* b = alloc_buffer(n);
  if (!b) return Err::NoMemory;
  memcpy(b, json, n);
  return parse_owned(out, b, n);
}

void catalog_url(char* out, size_t cap) {
  char base[300];
  if (!sys::settings::get_str("dock_url", base, sizeof base) || !base[0]) snprintf(base, sizeof base, "%s", SHIPWRIGHT_DOCK_URL);
  const size_t n = strlen(base);
  const bool json = n > 5 && !strcmp(base + n - 5, ".json");
  if (json) snprintf(out, cap, "%s", base);
  else snprintf(out, cap, "%s%scatalog.json", base, n && base[n - 1] == '/' ? "" : "/");
}

namespace {

struct Acc {
  char* buf;
  size_t n = 0;
  bool over = false;
};
bool acc_sink(void* ctx, const uint8_t* p, size_t len) {
  Acc* a = (Acc*)ctx;
  if (a->n + len > kMaxCatalogBytes) {
    a->over = true;
    return false;
  }
  memcpy(a->buf + a->n, p, len);
  a->n += len;
  sys::watchdog::feed();
  return true;
}

void set_fallback(Catalog& c, const char* url) {
  snprintf(c.fallback_base, sizeof c.fallback_base, "%s", url);
  char* sl = strrchr(c.fallback_base, '/');
  // keep the scheme's "//" intact: only cut at a slash that follows the host
  const char* host = strstr(c.fallback_base, "://");
  if (sl && host && sl > host + 2) sl[1] = 0;
  else {
    const size_t n = strlen(c.fallback_base);
    if (n + 1 < sizeof c.fallback_base) {
      c.fallback_base[n] = '/';
      c.fallback_base[n + 1] = 0;
    }
  }
}

}  // namespace

Err fetch(const char* url, Catalog& out, int* http_status) {
  out.release();
  if (http_status) *http_status = 0;
  if (!is_http_url(url)) return Err::Offline;
  char* buf = alloc_buffer(kMaxCatalogBytes);
  if (!buf) return Err::NoMemory;
  Acc acc;
  acc.buf = buf;
  hal::net::Req rq = {};
  rq.method = "GET";
  rq.url = url;
  const int st = hal::net::http(rq, acc_sink, &acc, kMaxCatalogBytes + 1);
  if (http_status) *http_status = st;
  if (acc.over || st == -3) {
    hal::power::psram_free_block(buf);
    return Err::TooLarge;
  }
  if (st < 0) {
    hal::power::psram_free_block(buf);
    return Err::Offline;
  }
  if (st != 200) {
    hal::power::psram_free_block(buf);
    return Err::Http;
  }
  const size_t n = acc.n;
  // Cache the raw text under a .part name (the parse rewrites the buffer), promote it once it parsed.
  const char* kPart = "/cache/dock/catalog.part";
  bool cached = false;
  if (hal::fs::mounted() && hal::fs::mkdirs("/cache/dock")) {
    hal::fs::remove(kPart);
    if (hal::fs::File* f = hal::fs::open(kPart, "w")) {
      cached = hal::fs::write(f, buf, n) == n;
      hal::fs::close(f);
    }
  }
  const Err e = parse_owned(out, buf, n);
  if (cached) {
    if (e == Err::Ok) {
      hal::fs::remove(kCachePath);
      if (!hal::fs::rename(kPart, kCachePath)) hal::fs::remove(kPart);
    } else hal::fs::remove(kPart);
  }
  if (e == Err::Ok) set_fallback(out, url);
  return e;
}

Err load_cached(Catalog& out) {
  out.release();
  if (!hal::fs::mounted() || !hal::fs::exists(kCachePath)) return Err::NoCache;
  hal::fs::File* f = hal::fs::open(kCachePath, "r");
  if (!f) return Err::NoCache;
  const uint32_t n = hal::fs::size(f);
  if (n > kMaxCatalogBytes) {
    hal::fs::close(f);
    return Err::TooLarge;
  }
  char* buf = alloc_buffer(n);
  if (!buf) {
    hal::fs::close(f);
    return Err::NoMemory;
  }
  const size_t got = hal::fs::read(f, buf, n);
  hal::fs::close(f);
  if (got != n) {
    hal::power::psram_free_block(buf);
    return Err::NoCache;
  }
  const Err e = parse_owned(out, buf, n);
  if (e == Err::Ok) {
    char url[512];
    catalog_url(url, sizeof url);
    set_fallback(out, url);
  }
  return e;
}

// ---------------------------------------------------------------------------------------------------------------
// item state
// ---------------------------------------------------------------------------------------------------------------
namespace {

// Last path component of `p` (query and fragment cut) when it is a plain file name: [A-Za-z0-9._-], 1..48 bytes, no
// leading dot. Copies into out.
bool safe_name(const char* p, char* out, size_t cap) {
  const char* sl = strrchr(p, '/');
  const char* b = sl ? sl + 1 : p;
  size_t n = 0;
  while (b[n] && b[n] != '?' && b[n] != '#') n++;
  if (n < 1 || n > 48 || n + 1 > cap || b[0] == '.') return false;
  for (size_t k = 0; k < n; k++) {
    const char c = b[k];
    if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
  }
  memcpy(out, b, n);
  out[n] = 0;
  return true;
}

bool ends_with_ci(const char* s, const char* suf) {
  const size_t n = strlen(s), m = strlen(suf);
  if (n < m) return false;
  for (size_t k = 0; k < m; k++)
    if (tolower((unsigned char)s[n - m + k]) != suf[k]) return false;
  return true;
}

constexpr int kMaxTargets = 1 + kMaxAssetsPerItem;
struct Target {
  char url[kMaxUrl];
  char dest[sys::fsutil::PATH_MAX_LEN + 1];
  uint32_t size;
  const char* sha;
};

// base with a guaranteed trailing slash
bool base_url(const Catalog& c, char* out, size_t cap) {
  const char* b = is_http_url(c.base) ? c.base : c.fallback_base;
  if (!is_http_url(b)) return false;
  size_t n = strlen(b);
  if (n + 2 > cap) return false;
  memcpy(out, b, n);
  if (b[n - 1] != '/') out[n++] = '/';
  out[n] = 0;
  return true;
}

bool item_url(const Catalog& c, const Item& it, char* out, size_t cap) {
  if (it.url[0]) {
    if (!is_http_url(it.url) || strlen(it.url) >= cap) return false;
    memcpy(out, it.url, strlen(it.url) + 1);
    return true;
  }
  char base[kMaxUrl];
  return base_url(c, base, sizeof base) && resolve_url(base, it.path, out, cap);
}

}  // namespace

bool main_dest(const Item& it, char* out, size_t cap) {
  if (!id_ok(it.id)) return false;
  char name[64];
  switch (it.kind) {
    case Kind::Ship: snprintf(out, cap, "/ships/%s.lua", it.id); break;
    case Kind::Book: {
      const char* src = it.url[0] ? it.url : it.path;
      char b[64];
      if (!safe_name(src, b, sizeof b)) return false;
      const char* ext = ends_with_ci(b, ".epub") ? "epub" : ends_with_ci(b, ".txt") ? "txt" : nullptr;
      if (!ext) return false;
      snprintf(out, cap, "/books/%s.%s", it.id, ext);
      break;
    }
    case Kind::Art: {
      if (!safe_name(it.url[0] ? it.url : it.path, name, sizeof name) || !ends_with_ci(name, ".sbm")) return false;
      snprintf(out, cap, "/ships/art/%s", name);
      break;
    }
  }
  return sys::fsutil::path_ok(out) && strlen(out) + 5 <= sys::fsutil::PATH_MAX_LEN;  // room for ".part"
}

bool installed_version(const char* id, char* out, size_t cap) {
  std::string txt;
  if (!sys::fsutil::read_file(kMarkerPath, txt, 64 * 1024)) return false;
  const size_t il = strlen(id);
  size_t p = 0;
  while (p < txt.size()) {
    size_t e = txt.find('\n', p);
    if (e == std::string::npos) e = txt.size();
    if (e - p > il && txt.compare(p, il, id) == 0 && txt[p + il] == ' ') {
      std::string v = txt.substr(p + il + 1, e - p - il - 1);
      while (!v.empty() && v.back() == '\r') v.pop_back();
      snprintf(out, cap, "%s", v.c_str());
      return true;
    }
    p = e + 1;
  }
  return false;
}

bool set_installed(const char* id, const char* version) {
  if (!id_ok(id) || !version || strpbrk(version, "\r\n")) return false;
  std::string txt, o;
  sys::fsutil::read_file(kMarkerPath, txt, 64 * 1024);
  const size_t il = strlen(id);
  size_t p = 0;
  while (p < txt.size()) {
    size_t e = txt.find('\n', p);
    const size_t end = e == std::string::npos ? txt.size() : e;
    const bool mine = end - p > il && txt.compare(p, il, id) == 0 && txt[p + il] == ' ';
    if (!mine && end > p) o += txt.substr(p, end - p) + "\n";
    p = end + 1;
  }
  o += std::string(id) + " " + version + "\n";
  return sys::fsutil::write_atomic(kMarkerPath, o.data(), o.size());
}

int version_cmp(const char* a, const char* b) {
  while (*a || *b) {
    if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
      char *ea, *eb;
      const unsigned long x = strtoul(a, &ea, 10), y = strtoul(b, &eb, 10);
      if (x != y) return x < y ? -1 : 1;
      a = ea;
      b = eb;
      continue;
    }
    if (*a != *b) return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
    if (!*a) break;
    a++;
    b++;
  }
  return 0;
}

State state_of(const Item& it) {
  char dest[sys::fsutil::PATH_MAX_LEN + 1], have[32];
  if (!main_dest(it, dest, sizeof dest) || !hal::fs::mounted() || !hal::fs::exists(dest)) return State::New;
  if (!installed_version(it.id, have, sizeof have)) return State::New;  // a file we did not install: treat as new
  return version_cmp(it.version, have) > 0 ? State::Update : State::Installed;
}

const char* state_label(State s) { return s == State::Installed ? "installed" : s == State::Update ? "update" : ""; }

bool needs_newer_os(const Item& it) { return it.api > kApi; }

void size_label(uint32_t b, char* out, size_t cap) {
  if (b < 1024) snprintf(out, cap, "%u B", (unsigned)b);
  else if (b < 1024 * 1024) snprintf(out, cap, "%u KB", (unsigned)((b + 1023) >> 10));
  else snprintf(out, cap, "%u.%u MB", (unsigned)(b >> 20), (unsigned)((b >> 10) % 1024 * 10 / 1024));
}

// ---------------------------------------------------------------------------------------------------------------
// install
// ---------------------------------------------------------------------------------------------------------------
const char* message(InstallErr e) {
  switch (e) {
    case InstallErr::Ok: return "";
    case InstallErr::ApiTooNew: return "Needs a newer Shipwright";
    case InstallErr::BadItem: return "Item is not valid";
    case InstallErr::NoSpace: return "Not enough space on the card";
    case InstallErr::Network: return "Download failed";
    case InstallErr::SizeMismatch: return "Download size is wrong";
    case InstallErr::HashMismatch: return "Download is corrupt";
    case InstallErr::Io: return "Cannot write to the card";
  }
  return "";
}

namespace {

struct Dl {
  hal::fs::File* f;
  SHA256_CTX sha;
  uint32_t got = 0, size = 0;
  bool io_fail = false, over = false;
  Progress cb;
  void* ctx;
  int file, nfiles;
  uint32_t last_cb = 0;
};

bool dl_sink(void* c, const uint8_t* p, size_t n) {
  Dl* d = (Dl*)c;
  if ((uint64_t)d->got + n > d->size) {
    d->over = true;
    return false;
  }
  if (hal::fs::write(d->f, p, n) != n) {
    d->io_fail = true;
    return false;
  }
  sha256_update(&d->sha, p, n);
  d->got += (uint32_t)n;
  sys::watchdog::feed();
  if (d->cb && (d->got - d->last_cb >= 16384 || d->got == d->size)) {
    d->last_cb = d->got;
    d->cb(d->ctx, d->file, d->nfiles, d->got, d->size);
  }
  return true;
}

void hex_of(const uint8_t h[32], char out[65]) {
  static const char* x = "0123456789abcdef";
  for (int k = 0; k < 32; k++) {
    out[2 * k] = x[h[k] >> 4];
    out[2 * k + 1] = x[h[k] & 15];
  }
  out[64] = 0;
}

InstallErr download(const Target& t, const char* part, Progress cb, void* ctx, int file, int nfiles, int* http_status) {
  hal::fs::remove(part);
  hal::fs::File* f = hal::fs::open(part, "w");
  if (!f) return InstallErr::Io;
  Dl d;
  d.f = f;
  sha256_init(&d.sha);
  d.size = t.size;
  d.cb = cb;
  d.ctx = ctx;
  d.file = file;
  d.nfiles = nfiles;
  hal::net::Req rq = {};
  rq.method = "GET";
  rq.url = t.url;
  const int st = hal::net::http(rq, dl_sink, &d, t.size);
  hal::fs::close(f);
  if (http_status) *http_status = st;
  InstallErr e = InstallErr::Ok;
  if (d.io_fail) e = InstallErr::Io;
  else if (d.over || st == -3) e = InstallErr::SizeMismatch;
  else if (st != 200) e = InstallErr::Network;
  else if (d.got != t.size) e = InstallErr::SizeMismatch;
  else {
    uint8_t h[32];
    char hex[65];
    sha256_final(&d.sha, h);
    hex_of(h, hex);
    if (strcmp(hex, t.sha) != 0) e = InstallErr::HashMismatch;
  }
  if (e != InstallErr::Ok) hal::fs::remove(part);
  return e;
}

}  // namespace

static InstallErr install_with(Target* tg, const Catalog& cat, const Item& it, Progress cb, void* ctx, int* http_status) {
  int nt = 0;
  uint64_t total = 0;
  if (!main_dest(it, tg[0].dest, sizeof tg[0].dest) || !item_url(cat, it, tg[0].url, sizeof tg[0].url)) return InstallErr::BadItem;
  tg[0].size = it.size;
  tg[0].sha = it.sha;
  total += it.size;
  nt = 1;
  if (it.kind == Kind::Ship) {
    char base[kMaxUrl];
    if (it.asset_count && !base_url(cat, base, sizeof base)) return InstallErr::BadItem;
    for (int k = 0; k < it.asset_count; k++) {
      const Asset& a = cat.assets[it.asset_first + k];
      char name[64];
      Target& t = tg[nt];
      if (!safe_name(a.path, name, sizeof name) || !ends_with_ci(name, ".sbm")) return InstallErr::BadItem;
      snprintf(t.dest, sizeof t.dest, "/ships/art/%s", name);
      if (!sys::fsutil::path_ok(t.dest) || strlen(t.dest) + 5 > sys::fsutil::PATH_MAX_LEN) return InstallErr::BadItem;
      if (!resolve_url(base, a.path, t.url, sizeof t.url)) return InstallErr::BadItem;
      t.size = a.size;
      t.sha = a.sha;
      total += a.size;
      nt++;
    }
  }
  if (hal::fs::free_bytes() < total + budget::DOCK_INSTALL_FREE_MARGIN) return InstallErr::NoSpace;
  // Stage 1: download and verify everything into .part files.
  char part[kMaxTargets][sys::fsutil::PATH_MAX_LEN + 8];
  for (int k = 0; k < kMaxTargets; k++) part[k][0] = 0;  // cleanup below walks every target, even unreached ones
  int staged = 0;
  InstallErr e = InstallErr::Ok;
  for (int k = 0; k < nt && e == InstallErr::Ok; k++) {
    snprintf(part[k], sizeof part[k], "%s.part", tg[k].dest);
    // parent directory (ships/art is not created by anything else)
    char dir[sys::fsutil::PATH_MAX_LEN + 1];
    snprintf(dir, sizeof dir, "%s", tg[k].dest);
    *strrchr(dir, '/') = 0;
    if (!hal::fs::mkdirs(dir)) {
      e = InstallErr::Io;
      break;
    }
    e = download(tg[k], part[k], cb, ctx, k + 1, nt, http_status);
    if (e == InstallErr::Ok) staged = k + 1;
  }
  if (e != InstallErr::Ok) {
    for (int k = 0; k < nt; k++) hal::fs::remove(part[k]);  // leaves no file behind
    return e;
  }
  // Stage 2: replace. Assets first, the main file last, so a ship never lands without its art.
  for (int n = 1; n <= staged; n++) {
    const int idx = n % nt;  // 1..nt-1, then 0
    hal::fs::remove(tg[idx].dest);
    if (!hal::fs::rename(part[idx], tg[idx].dest)) e = InstallErr::Io;
  }
  if (e != InstallErr::Ok) {
    for (int k = 0; k < nt; k++) hal::fs::remove(part[k]);
    return e;
  }
  if (!set_installed(it.id, it.version)) return InstallErr::Io;
  return InstallErr::Ok;
}

// The target table (9 x ~640 B) lives in PSRAM for the call: it was a 5.8 KB static in internal DRAM (size gate).
InstallErr install(const Catalog& cat, const Item& it, Progress cb, void* ctx, int* http_status) {
  if (http_status) *http_status = 0;
  if (needs_newer_os(it)) return InstallErr::ApiTooNew;
  if (!hal::fs::mounted()) return InstallErr::Io;
  Target* tg = (Target*)hal::power::psram_alloc(sizeof(Target) * kMaxTargets);
  if (!tg) return InstallErr::Io;
  const InstallErr e = install_with(tg, cat, it, cb, ctx, http_status);
  hal::power::psram_free_block(tg);
  return e;
}

}  // namespace dock
}  // namespace net
