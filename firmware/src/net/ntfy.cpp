#include "net/ntfy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>
#include <string>

#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/kv.h"
#include "hal/net.h"
#include "hal/power.h"
#include "hal/rng_dev.h"
#include "net/http_util.h"
#include "sys/fsutil.h"
#include "sys/perf.h"

namespace net {
namespace ntfy {

namespace {

// ---------------------------------------------------------------- small JSON reader
// Enough JSON for ntfy lines, page bodies and the inbox file: top-level object fields, strings with escapes, numbers,
// booleans, arrays of strings. Nested values are skipped, never matched, so a key inside a nested object cannot be
// mistaken for a top-level one.
struct Cur {
  const char* p;
  const char* e;
};
constexpr int kMaxDepth = 8;
constexpr size_t kMaxDecoded = 8192;  // a decoded string is cut here (ntfy messages are 4096 bytes or less)

void ws(Cur& c) {
  while (c.p < c.e && (*c.p == ' ' || *c.p == '\t' || *c.p == '\n' || *c.p == '\r')) c.p++;
}

void put_utf8(std::string& s, uint32_t u) {
  if (u < 0x80) s += (char)u;
  else if (u < 0x800) {
    s += (char)(0xC0 | (u >> 6));
    s += (char)(0x80 | (u & 0x3F));
  } else if (u < 0x10000) {
    s += (char)(0xE0 | (u >> 12));
    s += (char)(0x80 | ((u >> 6) & 0x3F));
    s += (char)(0x80 | (u & 0x3F));
  } else {
    s += (char)(0xF0 | (u >> 18));
    s += (char)(0x80 | ((u >> 12) & 0x3F));
    s += (char)(0x80 | ((u >> 6) & 0x3F));
    s += (char)(0x80 | (u & 0x3F));
  }
}
bool hex4(const char* p, const char* e, uint32_t* v) {
  if (e - p < 4) return false;
  uint32_t r = 0;
  for (int i = 0; i < 4; i++) {
    const char c = p[i];
    r <<= 4;
    if (c >= '0' && c <= '9') r |= (uint32_t)(c - '0');
    else if (c >= 'a' && c <= 'f') r |= (uint32_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') r |= (uint32_t)(c - 'A' + 10);
    else return false;
  }
  *v = r;
  return true;
}

// Cursor at the opening quote. Decodes into *out (may be null: skip). Leaves the cursor after the closing quote.
bool read_str(Cur& c, std::string* out) {
  if (c.p >= c.e || *c.p != '"') return false;
  c.p++;
  while (c.p < c.e) {
    const char ch = *c.p++;
    if (ch == '"') return true;
    if ((unsigned char)ch < 0x20) return false;
    if (ch != '\\') {
      if (out && out->size() < kMaxDecoded) *out += ch;
      continue;
    }
    if (c.p >= c.e) return false;
    const char e = *c.p++;
    uint32_t u = 0;
    switch (e) {
      case '"': case '\\': case '/': u = (uint32_t)e; break;
      case 'b': u = 8; break;
      case 'f': u = 12; break;
      case 'n': u = 10; break;
      case 'r': u = 13; break;
      case 't': u = 9; break;
      case 'u': {
        if (!hex4(c.p, c.e, &u)) return false;
        c.p += 4;
        if (u >= 0xD800 && u < 0xDC00) {  // a high surrogate wants its low half
          uint32_t lo = 0;
          if (c.e - c.p >= 6 && c.p[0] == '\\' && c.p[1] == 'u' && hex4(c.p + 2, c.e, &lo) && lo >= 0xDC00 && lo < 0xE000) {
            u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
            c.p += 6;
          } else u = '?';
        } else if (u >= 0xDC00 && u < 0xE000) u = '?';
        break;
      }
      default: return false;
    }
    if (out && out->size() < kMaxDecoded) put_utf8(*out, u);
  }
  return false;
}

bool skip_value(Cur& c, int depth) {
  ws(c);
  if (c.p >= c.e || depth > kMaxDepth) return false;
  const char ch = *c.p;
  if (ch == '"') return read_str(c, nullptr);
  if (ch == '{' || ch == '[') {
    const char close = ch == '{' ? '}' : ']';
    c.p++;
    ws(c);
    if (c.p < c.e && *c.p == close) {
      c.p++;
      return true;
    }
    for (;;) {
      ws(c);
      if (ch == '{') {
        if (!read_str(c, nullptr)) return false;
        ws(c);
        if (c.p >= c.e || *c.p != ':') return false;
        c.p++;
      }
      if (!skip_value(c, depth + 1)) return false;
      ws(c);
      if (c.p >= c.e) return false;
      if (*c.p == ',') {
        c.p++;
        continue;
      }
      if (*c.p == close) {
        c.p++;
        return true;
      }
      return false;
    }
  }
  const char* s = c.p;  // number, true, false, null
  while (c.p < c.e && *c.p != ',' && *c.p != '}' && *c.p != ']' && *c.p != ' ' && *c.p != '\n' && *c.p != '\r' && *c.p != '\t') c.p++;
  return c.p > s;
}

// Finds a top-level field of the object in [s, s+n); `val` is left at the start of its value.
bool find_field(const char* s, size_t n, const char* key, Cur& val) {
  Cur c = {s, s + n};
  ws(c);
  if (c.p >= c.e || *c.p != '{') return false;
  c.p++;
  for (;;) {
    ws(c);
    if (c.p < c.e && *c.p == '}') return false;
    std::string k;
    if (!read_str(c, &k)) return false;
    ws(c);
    if (c.p >= c.e || *c.p != ':') return false;
    c.p++;
    ws(c);
    if (k == key) {
      val = c;
      return true;
    }
    if (!skip_value(c, 0)) return false;
    ws(c);
    if (c.p < c.e && *c.p == ',') {
      c.p++;
      continue;
    }
    return false;
  }
}

bool get_str(const char* s, size_t n, const char* key, std::string& out) {
  Cur v;
  out.clear();
  if (!find_field(s, n, key, v)) return false;
  return read_str(v, &out);
}
bool get_num(const char* s, size_t n, const char* key, long long* out) {
  Cur v;
  if (!find_field(s, n, key, v)) return false;
  char buf[24];
  size_t i = 0;
  while (v.p < v.e && i < sizeof buf - 1 && ((*v.p >= '0' && *v.p <= '9') || *v.p == '-' || *v.p == '+')) buf[i++] = *v.p++;
  buf[i] = 0;
  if (!i) return false;
  *out = strtoll(buf, nullptr, 10);
  return true;
}
// 1 true, 0 false, -1 absent / not a boolean. Numbers 0 / 1 count too (the inbox file stores flags as numbers).
int get_flag(const char* s, size_t n, const char* key) {
  Cur v;
  if (!find_field(s, n, key, v) || v.p >= v.e) return -1;
  if (v.e - v.p >= 4 && !strncmp(v.p, "true", 4)) return 1;
  if (v.e - v.p >= 5 && !strncmp(v.p, "false", 5)) return 0;
  if (*v.p == '1') return 1;
  if (*v.p == '0') return 0;
  return -1;
}

// ---------------------------------------------------------------- text helpers
// Copies src into dst (cap bytes) cut on a UTF-8 boundary. one_line: control characters become spaces.
void trim_to(char* dst, size_t cap, const std::string& src, bool one_line) {
  size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
  while (n > 0 && n < src.size() && ((unsigned char)src[n] & 0xC0) == 0x80) n--;  // do not split a sequence
  for (size_t i = 0; i < n; i++) {
    const unsigned char ch = (unsigned char)src[i];
    dst[i] = one_line && ch < 0x20 ? ' ' : (char)ch;
  }
  dst[n] = 0;
}
void trim_str(std::string& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\n' || s[b] == '\r' || s[b] == '\t')) b++;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\n' || s[e - 1] == '\r' || s[e - 1] == '\t')) e--;
  s = s.substr(b, e - b);
}

void esc(std::string& out, const char* s) {
  out += '"';
  for (; *s; s++) {
    const unsigned char ch = (unsigned char)*s;
    if (ch == '"' || ch == '\\') {
      out += '\\';
      out += (char)ch;
    } else if (ch == '\n') out += "\\n";
    else if (ch == '\r') out += "\\r";
    else if (ch == '\t') out += "\\t";
    else if (ch < 0x20) {
      char b[8];
      snprintf(b, sizeof b, "\\u%04x", ch);
      out += b;
    } else out += (char)ch;
  }
  out += '"';
}

bool id_ok(const char* id) {
  const size_t n = strlen(id);
  if (n == 0 || n >= kIdCap) return false;
  for (size_t i = 0; i < n; i++) {
    const char c = id[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-')) return false;
  }
  return true;
}

// ---------------------------------------------------------------- store state
Page* g_pages = nullptr;  // PSRAM, kMaxPages entries, oldest first
int g_n = 0;
bool g_loaded = false;
char g_since[kIdCap] = "";
void (*g_observer)(const char*, const char*) = nullptr;

Page* find_mut(const char* id) {
  if (!g_pages || !id) return nullptr;
  for (int i = 0; i < g_n; i++)
    if (!strcmp(g_pages[i].id, id)) return &g_pages[i];
  return nullptr;
}

void put_page(std::string& out, const Page& p) {
  char b[48];
  out += "{\"id\":";
  esc(out, p.id);
  snprintf(b, sizeof b, ",\"t\":%lld,\"ti\":", (long long)p.time);
  out += b;
  esc(out, p.title);
  out += ",\"fr\":";
  esc(out, p.from);
  out += ",\"th\":";
  esc(out, p.thread);
  out += ",\"b\":";
  esc(out, p.body);
  out += ",\"c\":[";
  for (int i = 0; i < p.n_choices; i++) {
    if (i) out += ',';
    esc(out, p.choice[i]);
  }
  snprintf(b, sizeof b, "],\"f\":%d,\"e\":%d,\"r\":%d,\"a\":%d,\"p\":%d,\"ai\":%d,\"at\":", p.free_text, p.encrypted, p.read,
           p.answered, p.pending, p.ans_i);
  out += b;
  esc(out, p.answer);
  out += "}\n";
}

bool save() {
  std::string out = "{\"v\":1,\"since\":";
  esc(out, g_since);
  out += "}\n";
  for (int i = 0; i < g_n; i++) put_page(out, g_pages[i]);
  return sys::fsutil::write_atomic(kPath, out.data(), out.size());
}

// A saved line (the inbox file format). Not the ntfy format.
bool parse_saved(const char* s, size_t n, Page& p) {
  std::string t;
  p = Page();
  if (!get_str(s, n, "id", t) || !id_ok(t.c_str())) return false;
  snprintf(p.id, sizeof p.id, "%s", t.c_str());
  long long v = 0;
  if (get_num(s, n, "t", &v)) p.time = v;
  if (get_str(s, n, "ti", t)) trim_to(p.title, sizeof p.title, t, true);
  if (get_str(s, n, "b", t)) trim_to(p.body, sizeof p.body, t, false);
  if (get_str(s, n, "fr", t)) trim_to(p.from, sizeof p.from, t, true);
  if (get_str(s, n, "th", t)) trim_to(p.thread, sizeof p.thread, t, true);
  p.n_choices = 0;
  Cur a;
  if (find_field(s, n, "c", a) && a.p < a.e && *a.p == '[') {
    a.p++;
    while (p.n_choices < kMaxChoices) {
      ws(a);
      if (a.p >= a.e || *a.p == ']') break;
      std::string ch;
      if (!read_str(a, &ch)) break;
      trim_to(p.choice[p.n_choices++], kChoiceCap, ch, true);
      ws(a);
      if (a.p < a.e && *a.p == ',') a.p++;
    }
  }
  if (p.n_choices == 0) {
    snprintf(p.choice[0], kChoiceCap, "OK");
    p.n_choices = 1;
  }
  p.free_text = get_flag(s, n, "f") == 1;
  p.encrypted = get_flag(s, n, "e") == 1;
  p.read = get_flag(s, n, "r") == 1;
  p.answered = get_flag(s, n, "a") == 1;
  p.pending = p.answered && get_flag(s, n, "p") == 1;
  if (get_num(s, n, "ai", &v) && v >= -1 && v < kMaxChoices) p.ans_i = (int8_t)v;
  if (get_str(s, n, "at", t)) trim_to(p.answer, sizeof p.answer, t, true);
  return true;
}

// Drops the oldest page that has no undelivered answer (the oldest of all when every one is pending).
void drop_one() {
  int victim = 0;
  for (int i = 0; i < g_n; i++)
    if (!g_pages[i].pending) {
      victim = i;
      break;
    }
  for (int i = victim; i + 1 < g_n; i++) g_pages[i] = g_pages[i + 1];
  g_n--;
}

void add_page(const Page& p) {
  if (g_n >= kMaxPages) drop_one();
  g_pages[g_n++] = p;
}

struct Acc {
  std::string body;
  bool over = false;
};
bool acc_sink(void* ctx, const uint8_t* p, size_t n) {
  Acc* a = static_cast<Acc*>(ctx);
  if (a->body.size() + n > kMaxPoll) {
    const size_t room = kMaxPoll > a->body.size() ? kMaxPoll - a->body.size() : 0;
    a->body.append((const char*)p, room);
    a->over = true;
    return false;
  }
  a->body.append((const char*)p, n);
  return true;
}
bool null_sink(void*, const uint8_t*, size_t) { return true; }

void wipe(void* p, size_t n) {
  volatile uint8_t* v = static_cast<volatile uint8_t*>(p);
  while (n--) *v++ = 0;
}

struct CfgWipe {  // clears the key copy in a Config when the scope ends
  Config& c;
  ~CfgWipe() { wipe(c.key, sizeof c.key); }
};

// Random 12-byte nonce from the unseedable entropy source (never the seeded ship.random generator: GCM nonce reuse is fatal).
void fresh_nonce(uint8_t n[aesgcm::kNonceBytes]) { hal::rng::secure_fill(n, aesgcm::kNonceBytes); }


Err send_one(const Config& cfg, const Page& p) {
  std::string url = std::string(cfg.base) + "/" + cfg.topic + "-r";
  char plain[kAnswerCap * 2 + 120];
  reply_body(p.id, p.ans_i, p.answer, plain, sizeof plain, p.thread);
  std::string body = plain;
  if (cfg.has_key) {  // end-to-end: the relay sees only the envelope
    uint8_t nonce[aesgcm::kNonceBytes];
    fresh_nonce(nonce);
    body = seal_envelope(cfg.key, nonce, kAadReply, plain, strlen(plain));
  }
  if (g_observer) g_observer(url.c_str(), body.c_str());
  hal::net::Req rq = {};
  rq.method = "POST";
  rq.url = url.c_str();
  rq.body = (const uint8_t*)body.data();
  rq.body_len = body.size();
  const int st = hal::net::http(rq, null_sink, nullptr, 4096);
  if (st < 0) return Err::Offline;
  return st >= 200 && st < 300 ? Err::Ok : Err::Http;
}

}  // namespace

// ---------------------------------------------------------------- public: basics
const char* message(Err e) {
  switch (e) {
    case Err::Ok: return "";
    case Err::NotConfigured: return "Pages are not set up. Use Harbor.";
    case Err::Offline: return "Offline";
    case Err::Http: return "The server refused the request";
    case Err::Io: return "Could not save";
    case Err::NoMemory: return "Not enough memory";
    case Err::NotFound: return "No such page";
    case Err::Already: return "Already answered";
    case Err::Bad: return "Invalid answer";
  }
  return "";
}

bool topic_ok(const char* t) {
  if (!t) return false;
  const size_t n = strlen(t);
  if (n < 1 || n > 64) return false;
  for (size_t i = 0; i < n; i++) {
    const char c = t[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-')) return false;
  }
  return true;
}

bool config(Config& out) {
  out = Config();
  char raw[400];
  if (!hal::kv::get(kSecretNs, kSecretKey, raw, sizeof raw)) return false;
  std::string t, b;
  const size_t n = strlen(raw);
  if (!get_str(raw, n, "topic", t) || !topic_ok(t.c_str())) return false;
  if (!get_str(raw, n, "base", b) || b.empty()) b = kDefaultBase;
  while (!b.empty() && b.back() == '/') b.pop_back();
  if (b.size() >= sizeof out.base || !is_http_url(b.c_str())) return false;
  std::string k;
  if (get_str(raw, n, "key", k)) {  // present means valid: a broken key must not silently turn encryption off
    if (!key_parse(k.c_str(), out.key)) {
      wipe(out.key, sizeof out.key);
      return false;
    }
    out.has_key = true;
  }
  snprintf(out.base, sizeof out.base, "%s", b.c_str());
  snprintf(out.topic, sizeof out.topic, "%s", t.c_str());
  return true;
}
bool configured() {
  Config c;
  const bool ok = config(c);
  wipe(c.key, sizeof c.key);
  return ok;
}
bool secret_valid(const char* json, size_t n) {
  if (!json || n == 0 || n > budget::NVS_ACCOUNT_BYTES) return false;
  std::string t, b, k;
  if (!get_str(json, n, "topic", t) || !topic_ok(t.c_str())) return false;
  if (get_str(json, n, "base", b) && !b.empty()) {
    while (!b.empty() && b.back() == '/') b.pop_back();
    if (b.size() >= sizeof(Config::base) || !is_http_url(b.c_str())) return false;
  }
  Cur v;
  if (find_field(json, n, "key", v)) {
    uint8_t key[aesgcm::kKeyBytes];
    const bool ok = get_str(json, n, "key", k) && key_parse(k.c_str(), key);
    wipe(key, sizeof key);
    if (!ok) return false;
  }
  return true;
}
bool key_parse(const char* s, uint8_t key[aesgcm::kKeyBytes]) {
  if (!s) return false;
  std::string raw;
  if (!aesgcm::b64_decode(s, strlen(s), raw) || raw.size() != aesgcm::kKeyBytes) {
    wipe(&raw[0], raw.size());
    return false;
  }
  memcpy(key, raw.data(), aesgcm::kKeyBytes);
  wipe(&raw[0], raw.size());
  return true;
}

// ---------------------------------------------------------------- encryption
std::string seal_envelope(const uint8_t key[aesgcm::kKeyBytes], const uint8_t nonce[aesgcm::kNonceBytes], const char* aad,
                          const char* plain, size_t n) {
  std::string ct(n + aesgcm::kTagBytes, '\0');
  aesgcm::seal(key, nonce, (const uint8_t*)aad, strlen(aad), (const uint8_t*)plain, n, (uint8_t*)&ct[0]);
  return "{\"v\":2,\"n\":\"" + aesgcm::b64_encode(nonce, aesgcm::kNonceBytes) + "\",\"c\":\"" +
         aesgcm::b64_encode((const uint8_t*)ct.data(), ct.size()) + "\"}";
}

bool open_envelope(const uint8_t key[aesgcm::kKeyBytes], const char* aad, const char* env, size_t n, std::string& plain) {
  plain.clear();
  long long ver = 0;
  if (!get_num(env, n, "v", &ver) || ver != 2) return false;
  std::string nb, cb, nonce, ct;
  if (!get_str(env, n, "n", nb) || !get_str(env, n, "c", cb)) return false;
  if (!aesgcm::b64_decode(nb.data(), nb.size(), nonce) || nonce.size() != aesgcm::kNonceBytes) return false;
  if (!aesgcm::b64_decode(cb.data(), cb.size(), ct) || ct.size() < aesgcm::kTagBytes) return false;
  std::string out(ct.size() - aesgcm::kTagBytes, '\0');
  const bool ok = aesgcm::open(key, (const uint8_t*)nonce.data(), (const uint8_t*)aad, strlen(aad), (const uint8_t*)ct.data(), ct.size(),
                               out.empty() ? nullptr : (uint8_t*)&out[0]);
  if (ok) plain = out;
  wipe(out.empty() ? nullptr : &out[0], out.size());
  return ok;
}

// ---------------------------------------------------------------- parsing
bool parse_line(const char* line, size_t n, Page& out, const uint8_t* key) {
  std::string ev, id, title, msg;
  if (!get_str(line, n, "event", ev) || ev != "message") return false;
  if (!get_str(line, n, "id", id) || !id_ok(id.c_str())) return false;
  get_str(line, n, "title", title);
  get_str(line, n, "message", msg);
  long long tm = 0;
  get_num(line, n, "time", &tm);
  out = Page();
  snprintf(out.id, sizeof out.id, "%s", id.c_str());
  out.time = tm;
  std::string body = msg;
  trim_str(body);
  long long ver = 0;
  const bool is_json = !body.empty() && body[0] == '{' && get_num(body.data(), body.size(), "v", &ver);
  if (is_json && ver == 2) {  // an envelope: opens with the key or is dropped
    std::string plain;
    if (!key || !open_envelope(key, kAadPage, body.data(), body.size(), plain)) return false;
    trim_str(plain);
    if (plain.empty() || plain[0] != '{' || !get_num(plain.data(), plain.size(), "v", &ver) || ver != 1) return false;
    body = plain;
    title.clear();  // the ntfy Title header is plaintext metadata (the relay can set it): never used for an encrypted page
    out.encrypted = true;
  } else if (key) {
    return false;  // a key is set: a plaintext page could have been forged by anyone who can post to the topic
  }
  if (!body.empty() && body[0] == '{' && (out.encrypted || (is_json && ver == 1))) {
    std::string pt, pb;
    get_str(body.data(), body.size(), "title", pt);
    get_str(body.data(), body.size(), "body", pb);
    trim_to(out.title, sizeof out.title, pt.empty() ? title : pt, true);
    trim_to(out.body, sizeof out.body, pb, false);
    std::string pf, pth;
    if (get_str(body.data(), body.size(), "from", pf)) trim_to(out.from, sizeof out.from, pf, true);
    if (get_str(body.data(), body.size(), "thread", pth)) trim_to(out.thread, sizeof out.thread, pth, true);
    out.n_choices = 0;
    Cur a;
    if (find_field(body.data(), body.size(), "choices", a) && a.p < a.e && *a.p == '[') {
      a.p++;
      while (out.n_choices < kMaxChoices) {
        ws(a);
        if (a.p >= a.e || *a.p == ']') break;
        std::string ch;
        if (!read_str(a, &ch)) break;  // not a string: stop reading choices
        trim_str(ch);
        if (!ch.empty()) trim_to(out.choice[out.n_choices++], kChoiceCap, ch, true);
        ws(a);
        if (a.p < a.e && *a.p == ',') a.p++;
      }
    }
    out.free_text = get_flag(body.data(), body.size(), "text") == 1;
  } else {
    trim_to(out.title, sizeof out.title, title, true);
    trim_to(out.body, sizeof out.body, msg, false);
    out.n_choices = 0;
  }
  if (out.n_choices == 0) {
    snprintf(out.choice[0], kChoiceCap, "OK");
    out.n_choices = 1;
  }
  if (!out.title[0]) snprintf(out.title, sizeof out.title, "Page");
  return true;
}

void reply_body(const char* id, int choice_i, const char* choice_or_text, char* out, size_t cap, const char* thread) {
  std::string s = "{\"v\":1,\"re\":";
  esc(s, id ? id : "");
  if (thread && thread[0]) {
    s += ",\"thread\":";
    esc(s, thread);
  }
  if (choice_i >= 0) {
    s += ",\"choice\":";
    esc(s, choice_or_text ? choice_or_text : "");
    char b[24];
    snprintf(b, sizeof b, ",\"i\":%d}", choice_i);
    s += b;
  } else {
    s += ",\"text\":";
    esc(s, choice_or_text ? choice_or_text : "");
    s += "}";
  }
  snprintf(out, cap, "%s", s.c_str());
}

// ---------------------------------------------------------------- store
void reset() {
  if (g_pages) hal::power::psram_free_block(g_pages);
  g_pages = nullptr;
  g_n = 0;
  g_loaded = false;
  g_since[0] = 0;
}
bool loaded() { return g_loaded; }

bool load() {
  g_n = 0;
  g_since[0] = 0;
  g_loaded = false;
  if (!g_pages) {
    static_assert(sizeof(Page) * kMaxPages <= budget::PAGES_TABLE_PSRAM, "the Pages table fits its budget entry");
    void* m = hal::power::psram_alloc(sizeof(Page) * kMaxPages);
    if (!m) return false;
    g_pages = new (m) Page[kMaxPages];
  }
  if (!hal::fs::mounted()) return false;
  std::string text;
  if (hal::fs::exists(kPath) || hal::fs::exists("/data/pages/inbox.jsonl.tmp")) {
    if (!sys::fsutil::read_file(kPath, text, budget::PAGES_INBOX_FILE_MAX)) return false;
  }
  size_t pos = 0;
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const char* s = text.data() + pos;
    const size_t len = nl - pos;
    pos = nl + 1;
    Page p;
    if (parse_saved(s, len, p)) {
      if (!find_mut(p.id)) add_page(p);
    } else {
      std::string sn;
      if (get_str(s, len, "since", sn) && id_ok(sn.c_str())) snprintf(g_since, sizeof g_since, "%s", sn.c_str());
    }
  }
  g_loaded = true;
  return true;
}
bool ensure_loaded() { return g_loaded || load(); }

int count() { return ensure_loaded() ? g_n : 0; }
const Page* at(int i) { return ensure_loaded() && i >= 0 && i < g_n ? &g_pages[g_n - 1 - i] : nullptr; }
const Page* find(const char* id) { return ensure_loaded() ? find_mut(id) : nullptr; }
int unread() {
  if (!ensure_loaded()) return 0;
  int u = 0;
  for (int i = 0; i < g_n; i++) u += !g_pages[i].read;
  return u;
}
int pending_count() {
  if (!ensure_loaded()) return 0;
  int u = 0;
  for (int i = 0; i < g_n; i++) u += g_pages[i].pending;
  return u;
}
const char* since() { return ensure_loaded() ? g_since : ""; }

bool mark_read(const char* id) {
  if (!ensure_loaded()) return false;
  Page* p = find_mut(id);
  if (!p) return false;
  if (p->read) return true;
  p->read = true;
  return save();
}
bool remove(const char* id) {
  if (!ensure_loaded()) return false;
  Page* p = find_mut(id);
  if (!p) return false;
  for (Page* q = p; q + 1 < g_pages + g_n; q++) *q = *(q + 1);
  g_n--;
  return save();
}
bool clear() {
  if (!ensure_loaded()) return false;
  g_n = 0;
  return save();
}

int ingest(const char* data, size_t n) {
  if (!ensure_loaded()) return 0;
  sys::perf::Boost boost;
  Config cfg;
  const bool have_cfg = config(cfg);
  const uint8_t* key = have_cfg && cfg.has_key ? cfg.key : nullptr;
  int added = 0;
  bool changed = false;
  size_t pos = 0;
  while (pos < n) {
    const char* nlp = (const char*)memchr(data + pos, '\n', n - pos);
    if (!nlp) break;  // a partial last line waits for the next poll
    const char* s = data + pos;
    const size_t len = (size_t)(nlp - s);
    pos = (size_t)(nlp - data) + 1;
    Page p;
    const bool ok = parse_line(s, len, p, key);
    if (!ok) {  // a message we refuse (forged plaintext, wrong key) still moves the mark, or it would come back every poll
      std::string ev, mid;
      if (!get_str(s, len, "event", ev) || ev != "message" || !get_str(s, len, "id", mid) || !id_ok(mid.c_str())) continue;
      snprintf(p.id, sizeof p.id, "%s", mid.c_str());
    }
    if (strcmp(g_since, p.id) != 0) {
      snprintf(g_since, sizeof g_since, "%s", p.id);
      changed = true;
    }
    if (!ok || find_mut(p.id)) continue;
    add_page(p);
    added++;
    changed = true;
  }
  wipe(cfg.key, sizeof cfg.key);
  if (changed) save();
  return added;
}

// ---------------------------------------------------------------- answering
Err reply(const char* id, int choice_i, const char* text) {
  if (!ensure_loaded()) return Err::Io;
  Page* p = find_mut(id);
  if (!p) return Err::NotFound;
  if (p->answered) return Err::Already;
  if (choice_i >= 0) {
    if (choice_i >= p->n_choices) return Err::Bad;
    snprintf(p->answer, sizeof p->answer, "%s", p->choice[choice_i]);
    p->ans_i = (int8_t)choice_i;
  } else {
    if (!text || !text[0] || strlen(text) >= kAnswerCap) return Err::Bad;
    snprintf(p->answer, sizeof p->answer, "%s", text);
    p->ans_i = -1;
  }
  p->answered = true;
  p->pending = true;
  p->read = true;
  if (!save()) return Err::Io;
  Config cfg;
  CfgWipe wipe_cfg{cfg};
  if (!hal::net::joined() || !config(cfg)) return Err::Offline;
  const Err e = send_one(cfg, *p);
  if (e == Err::Ok) {
    p->pending = false;
    if (!save()) return Err::Io;
  }
  return e;
}

// ---------------------------------------------------------------- network
Err send_pending(int* sent, int max_n) {
  if (sent) *sent = 0;
  if (!ensure_loaded()) return Err::Io;
  Config cfg;
  if (!config(cfg)) return Err::NotConfigured;
  CfgWipe wipe_cfg{cfg};
  int done = 0;
  for (int i = 0; i < g_n && done < max_n; i++) {
    if (!g_pages[i].pending) continue;
    const Err e = send_one(cfg, g_pages[i]);
    if (e != Err::Ok) {
      if (done) save();
      return e;
    }
    g_pages[i].pending = false;
    done++;
    if (sent) *sent = done;
  }
  if (done && !save()) return Err::Io;
  return Err::Ok;
}

Err poll(int* added, int* http_status) {
  if (added) *added = 0;
  if (http_status) *http_status = 0;
  Config cfg;
  if (!config(cfg)) return Err::NotConfigured;
  if (!hal::fs::mounted() || !ensure_loaded()) return Err::Io;
  std::string url = std::string(cfg.base) + "/" + cfg.topic + "/json?poll=1&since=" + (g_since[0] ? g_since : "all");
  Acc acc;
  hal::net::Req rq = {};
  rq.method = "GET";
  rq.url = url.c_str();
  const int st = hal::net::http(rq, acc_sink, &acc, kMaxPoll + 1);
  if (http_status) *http_status = st;
  if (!acc.over) {
    if (st < 0) return Err::Offline;
    if (st != 200) return Err::Http;
  } else if (acc.body.empty()) {
    return Err::Http;
  }
  if (!acc.over && !acc.body.empty() && acc.body.back() != '\n') acc.body += '\n';
  const int a = ingest(acc.body.data(), acc.body.size());
  if (added) *added = a;
  return Err::Ok;
}

Err sync(int* added, int* sent) {
  const Err e1 = send_pending(sent);
  const Err e2 = poll(added);
  return e2 != Err::Ok ? e2 : e1;
}

void set_reply_observer(void (*fn)(const char*, const char*)) { g_observer = fn; }

}  // namespace ntfy
}  // namespace net
