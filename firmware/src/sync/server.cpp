#include "sync/server.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/clock.h"
#include "hal/display.h"
#include "hal/kv.h"
#include "hal/power.h"
#include "sys/fsutil.h"
#include "sys/perf.h"
#include "sys/safemode.h"
#include "net/ntfy.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "version.h"

namespace hsync {

namespace {

// ---------------------------------------------------------------------------------------------------------------
// Minimal JSON reading for requests. Walks the top-level members of one object; never builds a tree.
// ponytail: no \u surrogate pairs and numbers are integers only; fine for the compact messages in plan 3.2.

const char* skip_ws(const char* p, const char* e) {
  while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
  return p;
}

// p at the opening quote; returns the position after the closing quote, or nullptr.
const char* skip_string(const char* p, const char* e) {
  if (p >= e || *p != '"') return nullptr;
  p++;
  while (p < e && *p != '"') {
    if ((unsigned char)*p < 0x20) return nullptr;
    if (*p == '\\') {
      p++;
      if (p >= e) return nullptr;
    }
    p++;
  }
  return p < e ? p + 1 : nullptr;
}

// Returns the position after one JSON value starting at p, or nullptr when malformed.
const char* skip_value(const char* p, const char* e, int depth = 0) {
  p = skip_ws(p, e);
  if (p >= e || depth > 8) return nullptr;
  if (*p == '"') return skip_string(p, e);
  if (*p == '{' || *p == '[') {
    const char close = *p == '{' ? '}' : ']';
    const bool obj = *p == '{';
    p = skip_ws(p + 1, e);
    if (p < e && *p == close) return p + 1;
    for (;;) {
      if (obj) {
        p = skip_string(skip_ws(p, e), e);
        if (!p) return nullptr;
        p = skip_ws(p, e);
        if (p >= e || *p != ':') return nullptr;
        p++;
      }
      p = skip_value(p, e, depth + 1);
      if (!p) return nullptr;
      p = skip_ws(p, e);
      if (p >= e) return nullptr;
      if (*p == ',') {
        p++;
        continue;
      }
      return *p == close ? p + 1 : nullptr;
    }
  }
  const char* s = p;
  while (p < e && (isalnum((unsigned char)*p) || *p == '-' || *p == '+' || *p == '.')) p++;
  return p == s ? nullptr : p;
}

// Finds a top-level member. On success *vb/*vl span the raw value (no surrounding whitespace). False when the text is
// not an object, is malformed before the member, or the member is absent.
bool j_find(const char* js, size_t n, const char* key, const char** vb, size_t* vl) {
  const char* e = js + n;
  const char* p = skip_ws(js, e);
  if (p >= e || *p != '{') return false;
  p = skip_ws(p + 1, e);
  if (p < e && *p == '}') return false;
  const size_t kl = strlen(key);
  for (;;) {
    const char* ks = p;
    p = skip_string(skip_ws(p, e), e);
    if (!p) return false;
    ks = skip_ws(ks, e) + 1;
    const size_t klen = (size_t)(p - 1 - ks);
    p = skip_ws(p, e);
    if (p >= e || *p != ':') return false;
    p = skip_ws(p + 1, e);
    const char* vs = p;
    p = skip_value(p, e);
    if (!p) return false;
    if (klen == kl && !memcmp(ks, key, kl)) {
      *vb = vs;
      *vl = (size_t)(p - vs);
      return true;
    }
    p = skip_ws(p, e);
    if (p >= e) return false;
    if (*p == ',') {
      p = skip_ws(p + 1, e);
      continue;
    }
    return false;
  }
}

void put_utf8(char* out, size_t cap, size_t& len, unsigned c) {
  char b[3];
  size_t k = 0;
  if (c < 0x80) {
    b[k++] = (char)c;
  } else if (c < 0x800) {
    b[k++] = (char)(0xC0 | (c >> 6));
    b[k++] = (char)(0x80 | (c & 0x3F));
  } else {
    b[k++] = (char)(0xE0 | (c >> 12));
    b[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
    b[k++] = (char)(0x80 | (c & 0x3F));
  }
  for (size_t i = 0; i < k && len + 1 < cap; i++) out[len++] = b[i];
}

// String member, unescaped into out (NUL terminated). False when absent, not a string, or too long for cap.
bool j_str(const char* js, size_t n, const char* key, char* out, size_t cap) {
  const char* v;
  size_t vl;
  if (!j_find(js, n, key, &v, &vl) || vl < 2 || v[0] != '"') return false;
  size_t len = 0;
  for (const char* p = v + 1; p < v + vl - 1; p++) {
    if (len + 4 >= cap) return false;
    if (*p != '\\') {
      out[len++] = *p;
      continue;
    }
    p++;
    switch (*p) {
      case 'n': out[len++] = '\n'; break;
      case 't': out[len++] = '\t'; break;
      case 'r': out[len++] = '\r'; break;
      case 'b': out[len++] = '\b'; break;
      case 'f': out[len++] = '\f'; break;
      case 'u': {
        if (p + 4 >= v + vl - 1) return false;
        char h[5] = {p[1], p[2], p[3], p[4], 0};
        char* end = nullptr;
        const unsigned c = (unsigned)strtoul(h, &end, 16);
        if (*end) return false;
        put_utf8(out, cap, len, c);
        p += 4;
        break;
      }
      default: out[len++] = *p; break;  // " \ /
    }
  }
  out[len] = 0;
  return true;
}

// Integer member. False when absent or not an integer.
bool j_int(const char* js, size_t n, const char* key, int64_t* out) {
  const char* v;
  size_t vl;
  if (!j_find(js, n, key, &v, &vl) || vl == 0 || vl > 20) return false;
  char b[24];
  memcpy(b, v, vl);
  b[vl] = 0;
  char* end = nullptr;
  const long long x = strtoll(b, &end, 10);
  if (end == b || *end) return false;
  *out = x;
  return true;
}

void json_esc(std::string& out, const char* s) {
  out += '"';
  for (; *s; s++) {
    const unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20) {
      char b[8];
      snprintf(b, sizeof b, "\\u%04x", c);
      out += b;
    } else {
      out += (char)c;
    }
  }
  out += '"';
}

// ---------------------------------------------------------------------------------------------------------------

bool ends_with_ci(const char* s, const char* suffix) {
  const size_t n = strlen(s), m = strlen(suffix);
  if (n < m) return false;
  for (size_t i = 0; i < m; i++)
    if (tolower((unsigned char)s[n - m + i]) != tolower((unsigned char)suffix[i])) return false;
  return true;
}

struct StatCtx {
  const char* name;
  int kind;  // 0 missing, 1 file, 2 dir
};
bool stat_cb(void* c, const hal::fs::Ent& e) {
  StatCtx* sc = (StatCtx*)c;
  if (strcmp(e.name, sc->name) != 0) return true;
  sc->kind = e.dir ? 2 : 1;
  return false;
}
// 0 missing, 1 regular file, 2 directory. `path` is already a valid card path.
int kind_of(const char* path) {
  const char* slash = strrchr(path, '/');
  if (!slash || slash == path) return 2;  // "/x": a root directory
  char parent[sys::fsutil::PATH_MAX_LEN + 1];
  const size_t pl = (size_t)(slash - path);
  if (pl > sys::fsutil::PATH_MAX_LEN) return 0;
  memcpy(parent, path, pl);
  parent[pl] = 0;
  StatCtx sc{slash + 1, 0};
  hal::fs::list(parent, stat_cb, &sc);
  return sc.kind;
}

bool crc_prefix(hal::fs::File* f, uint32_t n, uint32_t* crc) {
  uint8_t buf[2048];
  uint32_t c = 0;
  if (!hal::fs::seek(f, 0)) return false;
  while (n) {
    const size_t want = n < sizeof buf ? n : sizeof buf;
    const size_t got = hal::fs::read(f, buf, want);
    if (got == 0) return false;
    c = crc32_update(c, buf, got);
    n -= (uint32_t)got;
  }
  *crc = c;
  return true;
}

const char* panel_name() {
  switch (hal::display::info().ctl) {
    case hal::display::Ctl::SSD1677: return "SSD1677";
    case hal::display::Ctl::UC8179: return "UC8179";
    case hal::display::Ctl::UC8279: return "UC8279";
    default: return "unknown";
  }
}

bool forbidden_fat_char(const char* path) {
  for (const char* p = path; *p; p++)
    if (*p == ':' || *p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|') return true;
  return false;
}

struct ListCtx {
  Server* srv;
  std::string pending;
  size_t per;
  uint16_t rid;
  bool failed;
};

}  // namespace

// ---------------------------------------------------------------------------------------------------------------

const char* blocked_reason() {
  if (!sys::safemode::radios_blocked()) return nullptr;
  const char* s = sys::safemode::status_line();
  return s && s[0] ? s : "Radios are off";
}

bool path_ok(const char* path) {
  if (!sys::fsutil::path_ok(path)) return false;
  if (forbidden_fat_char(path)) return false;
  if (!strcmp(path, "/log.txt")) return false;
  return strchr(path + 1, '/') != nullptr;  // something below the root directory
}

bool secret_name_ok(const char* name) {
  if (!name) return false;
  if (!strcmp(name, "pages")) return true;
  const size_t n = strlen(name);
  if (n == 6 && !strncmp(name, "wifi.", 5)) return name[5] >= '0' && name[5] <= '5';
  if (n >= 6 && n <= 15 && !strncmp(name, "acct.", 5)) {
    for (size_t i = 5; i < n; i++) {
      const char c = name[i];
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
  }
  return false;
}

Server::Server() {}
Server::~Server() { end(); }

Start Server::begin(const Config& cfg) {
  if (active_) end();
  if (blocked_reason()) return Start::Blocked;
  if (!cfg.send || cfg.mtu < kMtuMin) return Start::BadConfig;
  cfg_ = cfg;
  if (cfg_.mtu > kMtuMax) cfg_.mtu = kMtuMax;
  if (!cfg_.name) cfg_.name = "";
  if (!cfg_.id) cfg_.id = "";
  rx_.reset();
  bytes_in_ = bytes_out_ = 0;
  xfer_name_[0] = 0;
  active_ = true;
  return Start::Ok;
}

void Server::set_mtu(int mtu) {
  if (mtu < kMtuMin) mtu = kMtuMin;
  if (mtu > kMtuMax) mtu = kMtuMax;
  cfg_.mtu = mtu;
}

void Server::end() {
  close_put(false);  // the .part stays for a resume
  close_get();
  rx_.reset();
  active_ = false;
}

uint32_t Server::progress_done() const { return put_open_ ? put_off_ : get_open_ ? get_off_ : 0; }
uint32_t Server::progress_total() const { return put_open_ ? put_size_ : get_open_ ? get_size_ : 0; }

uint64_t Server::free_now() const { return cfg_.free_bytes ? cfg_.free_bytes() : hal::fs::free_bytes(); }

void Server::start_boost() {
  if (!boost_) boost_.reset(new sys::perf::Boost());
}
void Server::stop_boost() { boost_.reset(); }

bool Server::emit(const uint8_t* frame, size_t n) { return cfg_.send ? cfg_.send(cfg_.ctx, frame, n) : false; }
bool Server::emit_cb(void* ctx, const uint8_t* frame, size_t n) { return ((Server*)ctx)->emit(frame, n); }

void Server::respond_raw(uint8_t op, uint8_t flags, uint16_t rid, const uint8_t* p, size_t n) {
  split(op, flags, rid, p, n, cfg_.mtu, &Server::emit_cb, this);
}
void Server::respond(uint8_t op, uint16_t rid, const std::string& json) {
  respond_raw(op, kResp, rid, (const uint8_t*)json.data(), json.size());
}
void Server::fail(uint8_t op, uint16_t rid, Err e, const char* msg) {
  std::string j = "{\"code\":";
  json_esc(j, err_code(e));
  j += ",\"msg\":";
  json_esc(j, msg);
  j += "}";
  respond_raw(op, kResp | kErr, rid, (const uint8_t*)j.data(), j.size());
}

void Server::on_rx(const uint8_t* p, size_t n) {
  if (!active_) return;
  Frame f;
  if (!decode(p, n, &f)) return;  // shorter than a header: nothing to answer to
  if (f.flags & kResp) return;    // responses travel device to Harbor only
  if (f.op == kPutData) {
    do_put_data(f.rid, f.payload, f.len);
  } else {
    switch (rx_.feed(f)) {
      case Reassembler::Result::Complete:
        handle(rx_.op(), rx_.flags(), rx_.rid(), rx_.data(), rx_.size());
        break;
      case Reassembler::Result::TooLong:
        fail(f.op, f.rid, Err::TooLarge, "message over 4096 bytes");
        break;
      default: break;
    }
  }
  if (get_open_) pump();
}

void Server::handle(uint8_t op, uint8_t, uint16_t rid, const uint8_t* p, size_t n) {
  const char* js = (const char*)p;
  switch (op) {
    case kHello: do_hello(rid, js, n); break;
    case kTime: do_time(rid, js, n); break;
    case kList: do_list(rid, js, n); break;
    case kPutBegin: do_put_begin(rid, js, n); break;
    case kPutEnd: do_put_end(rid); break;
    case kGet: do_get(rid, js, n); break;
    case kDelete: do_delete(rid, js, n); break;
    case kSecretSet: do_secret_set(rid, js, n); break;
    case kSecretDel: do_secret_del(rid, js, n); break;
    case kSecretList: do_secret_list(rid); break;
    default: fail(op, rid, Err::Unsupported, "unknown op"); break;
  }
}

// ---- HELLO / TIME ----------------------------------------------------------------------------------------------

void Server::do_hello(uint16_t rid, const char* js, size_t n) {
  int64_t proto = 0;
  if (!j_int(js, n, "proto", &proto)) return fail(kHello, rid, Err::BadRequest, "proto missing");
  if (proto != 1) return fail(kHello, rid, Err::Unsupported, "protocol version");
  const hal::power::Batt b = hal::power::battery();
  const uint64_t free_kb = hal::fs::mounted() ? free_now() / 1024 : 0;
  char num[96];
  std::string j = "{\"proto\":1,\"fw\":";
  json_esc(j, SHIPWRIGHT_VERSION);
  j += ",\"board\":";
  json_esc(j, SHIPWRIGHT_BOARD_ID);
  j += ",\"panel\":";
  json_esc(j, panel_name());
  j += ",\"id\":";
  json_esc(j, cfg_.id);
  j += ",\"name\":";
  json_esc(j, cfg_.name);
  snprintf(num, sizeof num, ",\"mtu\":%d,\"batt\":%d,\"charging\":%s,\"time\":%lld,\"free_kb\":%llu,\"window\":%lu}",
           cfg_.mtu, b.ok ? (int)b.pct : -1, b.charging ? "true" : "false", (long long)hal::clock::now(),
           (unsigned long long)free_kb, (unsigned long)kWindow);
  j += num;
  respond(kHello, rid, j);
}

void Server::do_time(uint16_t rid, const char* js, size_t n) {
  int64_t unix_t = 0, off = 0, next = 0, next_off = 0;
  if (!j_int(js, n, "unix", &unix_t) || !j_int(js, n, "off", &off)) return fail(kTime, rid, Err::BadRequest, "unix and off needed");
  const bool has_next = j_int(js, n, "next", &next);
  const bool has_next_off = j_int(js, n, "next_off", &next_off);
  if (has_next != has_next_off) return fail(kTime, rid, Err::BadRequest, "next and next_off go together");
  if (unix_t < 946684800 || off < -720 || off > 840 || next_off < -720 || next_off > 840 || next < 0)
    return fail(kTime, rid, Err::BadRequest, "time out of range");
  if (!hal::clock::set(unix_t)) return fail(kTime, rid, Err::Unsupported, "clock not settable");
  // The device's chosen city wins when its rule already gives the offset Harbor sent: only the clock is set then.
  {
    std::string cur;
    char posix[timeutil::kPosixCap];
    int32_t rule_off = 0;
    if (sys::settings::get_raw("tz", cur) && j_str(cur.data(), cur.size(), "posix", posix, sizeof posix) && posix[0] &&
        timeutil::posix_offset_min(posix, unix_t, &rule_off) && rule_off == (int32_t)off)
      return respond(kTime, rid, "{}");
  }
  // Same object apps/settings.cpp reads (timeutil::Tz fields).
  char buf[128];
  snprintf(buf, sizeof buf, "{\"offset_min\":%ld,\"next_change_unix\":%lld,\"next_offset_min\":%ld}", (long)off,
           (long long)next, (long)next_off);
  sys::settings::set_raw("tz", buf);
  sys::settings::save();  // false without a card: the offset then lives until the next boot only
  respond(kTime, rid, "{}");
}

// ---- LIST --------------------------------------------------------------------------------------------------------

// Sends full chunks of the pending JSON lines (kMore set); with `last` also the remainder as the final frame.
static bool list_flush(ListCtx* c, bool last) {
  const int mtu = (int)(c->per + kHeaderBytes + kAttOverhead);
  while (c->pending.size() > c->per) {
    uint8_t buf[kMtuMax];
    const size_t k = encode(kList, kResp | kMore, c->rid, (const uint8_t*)c->pending.data(), c->per, buf, sizeof buf);
    if (!k || !c->srv->emit_frame(buf, k)) return false;
    c->pending.erase(0, c->per);
  }
  if (!last) return true;
  const bool ok = split(kList, kResp, c->rid, (const uint8_t*)c->pending.data(), c->pending.size(), mtu, &Server::emit_cb, c->srv);
  c->pending.clear();
  return ok;
}

void Server::do_list(uint16_t rid, const char* js, size_t n) {
  char dir[sys::fsutil::PATH_MAX_LEN + 1];
  if (!j_str(js, n, "dir", dir, sizeof dir)) return fail(kList, rid, Err::BadRequest, "dir missing");
  if (!sys::fsutil::path_ok(dir) || forbidden_fat_char(dir) || !strcmp(dir, "/log.txt"))
    return fail(kList, rid, Err::BadPath, "path not allowed");
  if (!hal::fs::mounted() || kind_of(dir) != 2) return fail(kList, rid, Err::NotFound, "no such directory");
  ListCtx ctx{this, std::string(), max_payload(cfg_.mtu), rid, false};
  auto cb = [](void* c, const hal::fs::Ent& e) -> bool {
    ListCtx* lc = (ListCtx*)c;
    if (ends_with_ci(e.name, ".part")) return true;  // half uploads are not files yet
    lc->pending += "{\"n\":";
    json_esc(lc->pending, e.name);
    char b[48];
    snprintf(b, sizeof b, ",\"s\":%lu,\"d\":%s}\n", (unsigned long)e.size, e.dir ? "true" : "false");
    lc->pending += b;
    if (lc->pending.size() > lc->per && !list_flush(lc, false)) {
      lc->failed = true;
      return false;
    }
    return true;
  };
  hal::fs::list(dir, cb, &ctx);
  if (!ctx.failed) {
    list_flush(&ctx, true);  // an empty directory is one empty frame
  }
}

// ---- PUT ---------------------------------------------------------------------------------------------------------

void Server::close_put(bool remove_part) {
  if (put_) {
    hal::fs::close(put_);
    put_ = nullptr;
  }
  if (remove_part && put_open_ && put_part_[0]) hal::fs::remove(put_part_);
  if (put_open_) {
    put_open_ = false;
    if (!get_open_) {
      stop_boost();
      xfer_name_[0] = 0;
    }
  }
}

void Server::do_put_begin(uint16_t rid, const char* js, size_t n) {
  char path[sys::fsutil::PATH_MAX_LEN + 8];
  int64_t size = 0, crc = 0;
  if (!j_str(js, n, "path", path, sizeof path) || !j_int(js, n, "size", &size) || !j_int(js, n, "crc", &crc) || size < 0 ||
      crc < 0 || crc > 0xFFFFFFFFLL)
    return fail(kPutBegin, rid, Err::BadRequest, "path, size and crc needed");
  if (!path_ok(path) || ends_with_ci(path, ".part")) return fail(kPutBegin, rid, Err::BadPath, "path not allowed");
  if (size > 0xFFFFFFFFLL) return fail(kPutBegin, rid, Err::TooLarge, "file too large");
  if (ends_with_ci(path, ".lua") && size > (int64_t)kLuaMax) return fail(kPutBegin, rid, Err::TooLarge, "script over 128 KB");
  if (put_open_ || get_open_) return fail(kPutBegin, rid, Err::Busy, "transfer in progress");
  if (!hal::fs::mounted()) return fail(kPutBegin, rid, Err::NoSpace, "no card");
  if (kind_of(path) == 2) return fail(kPutBegin, rid, Err::BadPath, "path is a directory");

  char part[sizeof put_part_];
  snprintf(part, sizeof part, "%s.%08lx.part", path, (unsigned long)crc);
  start_boost();
  uint32_t from = 0, crc_have = 0;
  if (hal::fs::File* old = hal::fs::open(part, "r")) {
    const uint32_t have = hal::fs::size(old);
    const bool usable = have > 0 && have <= (uint32_t)size && crc_prefix(old, have, &crc_have);
    hal::fs::close(old);
    if (usable) {
      from = have;
    } else {
      hal::fs::remove(part);
    }
  }
  const uint64_t need = (uint64_t)size - from;
  if (need + kFreeMargin > free_now()) {
    stop_boost();
    return fail(kPutBegin, rid, Err::NoSpace, "not enough space on the card");
  }
  char parent[sys::fsutil::PATH_MAX_LEN + 1];
  const size_t pl = (size_t)(strrchr(path, '/') - path);
  memcpy(parent, path, pl);
  parent[pl] = 0;
  if (!hal::fs::exists(parent) && !hal::fs::mkdirs(parent)) {
    stop_boost();
    return fail(kPutBegin, rid, Err::BadPath, "cannot create directory");
  }
  put_ = hal::fs::open(part, from ? "a" : "w");
  if (!put_) {
    stop_boost();
    return fail(kPutBegin, rid, Err::NoSpace, "cannot open file");
  }
  put_open_ = true;
  put_rid_ = rid;
  put_size_ = (uint32_t)size;
  put_off_ = from;
  put_crc_ = crc_have;
  put_crc_want_ = (uint32_t)crc;
  strncpy(put_path_, path, sizeof put_path_ - 1);
  put_path_[sizeof put_path_ - 1] = 0;
  strncpy(put_part_, part, sizeof put_part_ - 1);
  put_part_[sizeof put_part_ - 1] = 0;
  const char* base = strrchr(path, '/') + 1;
  strncpy(xfer_name_, base, sizeof xfer_name_ - 1);
  xfer_name_[sizeof xfer_name_ - 1] = 0;
  char r[40];
  snprintf(r, sizeof r, "{\"from\":%lu}", (unsigned long)from);
  respond(kPutBegin, rid, r);
}

void Server::do_put_data(uint16_t rid, const uint8_t* p, size_t n) {
  if (!put_open_ || rid != put_rid_) return fail(kPutData, rid, Err::BadRequest, "no upload in progress");
  if (n == 0) return;
  if ((uint64_t)put_off_ + n > put_size_) {
    close_put(true);
    return fail(kPutData, rid, Err::TooLarge, "more data than announced");
  }
  if (hal::fs::write(put_, p, n) != n) {
    close_put(true);  // a full card: give the space back
    return fail(kPutData, rid, Err::NoSpace, "write failed");
  }
  const uint32_t before = put_off_;
  put_off_ += (uint32_t)n;
  bytes_in_ += (uint32_t)n;
  put_crc_ = crc32_update(put_crc_, p, n);
  if (ack_due(before, put_off_, put_size_)) {
    uint8_t a[4] = {(uint8_t)put_off_, (uint8_t)(put_off_ >> 8), (uint8_t)(put_off_ >> 16), (uint8_t)(put_off_ >> 24)};
    respond_raw(kPutAck, 0, rid, a, sizeof a);
  }
}

void Server::do_put_end(uint16_t rid) {
  if (!put_open_) return fail(kPutEnd, rid, Err::BadRequest, "no upload in progress");
  if (put_off_ != put_size_ || put_crc_ != put_crc_want_) {
    const bool short_file = put_off_ < put_size_;
    close_put(true);  // a bad .part must not be resumed
    return fail(kPutEnd, rid, Err::Crc, short_file ? "file incomplete" : "checksum mismatch");
  }
  hal::fs::close(put_);
  put_ = nullptr;
  if (hal::fs::exists(put_path_)) hal::fs::remove(put_path_);
  const bool ok = hal::fs::rename(put_part_, put_path_);
  if (!ok) hal::fs::remove(put_part_);
  close_put(false);
  if (!ok) return fail(kPutEnd, rid, Err::NoSpace, "could not store the file");
  respond(kPutEnd, rid, "{}");
}

// ---- GET ---------------------------------------------------------------------------------------------------------

void Server::close_get() {
  if (get_) {
    hal::fs::close(get_);
    get_ = nullptr;
  }
  if (get_open_) {
    get_open_ = false;
    get_end_pending_ = false;
    pend_len_ = 0;
    if (!put_open_) {
      stop_boost();
      xfer_name_[0] = 0;
    }
  }
}

void Server::do_get(uint16_t rid, const char* js, size_t n) {
  char path[sys::fsutil::PATH_MAX_LEN + 8];
  int64_t from = 0;
  if (!j_str(js, n, "path", path, sizeof path)) return fail(kGet, rid, Err::BadRequest, "path missing");
  const bool has_from = j_int(js, n, "from", &from);
  if (!has_from) {
    const char* v;
    size_t vl;
    if (j_find(js, n, "from", &v, &vl)) return fail(kGet, rid, Err::BadRequest, "from must be a number");
    from = 0;
  }
  if (!path_ok(path)) return fail(kGet, rid, Err::BadPath, "path not allowed");
  if (put_open_ || get_open_) return fail(kGet, rid, Err::Busy, "transfer in progress");
  if (!hal::fs::mounted()) return fail(kGet, rid, Err::NotFound, "no card");
  const int k = kind_of(path);
  if (k == 0) return fail(kGet, rid, Err::NotFound, "no such file");
  if (k == 2) return fail(kGet, rid, Err::BadPath, "path is a directory");
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return fail(kGet, rid, Err::NotFound, "cannot open file");
  const uint32_t size = hal::fs::size(f);
  if (from < 0 || from > (int64_t)size) {
    hal::fs::close(f);
    return fail(kGet, rid, Err::BadRequest, "from is past the end");
  }
  start_boost();
  uint32_t crc = 0;
  if (from > 0 && !crc_prefix(f, (uint32_t)from, &crc)) {
    hal::fs::close(f);
    stop_boost();
    return fail(kGet, rid, Err::BadRequest, "read failed");
  }
  if (!hal::fs::seek(f, (uint32_t)from)) {
    hal::fs::close(f);
    stop_boost();
    return fail(kGet, rid, Err::BadRequest, "seek failed");
  }
  get_ = f;
  get_open_ = true;
  get_rid_ = rid;
  get_size_ = size;
  get_off_ = (uint32_t)from;
  get_crc_ = crc;
  get_end_pending_ = false;
  pend_len_ = 0;
  const char* base = strrchr(path, '/') + 1;
  strncpy(xfer_name_, base, sizeof xfer_name_ - 1);
  xfer_name_[sizeof xfer_name_ - 1] = 0;
}

bool Server::send_pending() {
  if (pend_len_ == 0) return true;
  if (!emit(pend_, pend_len_)) return false;
  pend_len_ = 0;
  return true;
}

bool Server::pump() {
  if (!active_ || !get_open_) return false;
  for (;;) {
    if (!send_pending()) return true;  // backpressure: try the same frame next time
    if (get_end_pending_) {
      close_get();  // the GET_END frame went out
      return false;
    }
    if (get_off_ < get_size_) {
      const size_t per = max_payload(cfg_.mtu);
      const size_t want = get_size_ - get_off_ < per ? get_size_ - get_off_ : per;
      const size_t got = hal::fs::read(get_, pend_ + kHeaderBytes, want);
      if (got == 0) {
        const uint16_t rid = get_rid_;
        close_get();
        fail(kGet, rid, Err::BadRequest, "read failed");
        return false;
      }
      encode(kGetData, kResp, get_rid_, nullptr, 0, pend_, kHeaderBytes);
      pend_len_ = kHeaderBytes + got;
      get_crc_ = crc32_update(get_crc_, pend_ + kHeaderBytes, got);
      get_off_ += (uint32_t)got;
      bytes_out_ += (uint32_t)got;
    } else {
      char j[64];
      const int jl = snprintf(j, sizeof j, "{\"size\":%lu,\"crc\":%lu}", (unsigned long)get_size_, (unsigned long)get_crc_);
      pend_len_ = encode(kGetEnd, kResp, get_rid_, (const uint8_t*)j, (size_t)jl, pend_, sizeof pend_);
      get_end_pending_ = true;
    }
  }
}

// ---- DELETE ------------------------------------------------------------------------------------------------------

void Server::do_delete(uint16_t rid, const char* js, size_t n) {
  char path[sys::fsutil::PATH_MAX_LEN + 8];
  if (!j_str(js, n, "path", path, sizeof path)) return fail(kDelete, rid, Err::BadRequest, "path missing");
  if (!path_ok(path)) return fail(kDelete, rid, Err::BadPath, "path not allowed");
  if (!hal::fs::mounted()) return fail(kDelete, rid, Err::NotFound, "no card");
  const int k = kind_of(path);
  if (k == 0) return fail(kDelete, rid, Err::NotFound, "no such file");
  if (k == 2) return fail(kDelete, rid, Err::BadPath, "path is a directory");
  if (!hal::fs::remove(path)) return fail(kDelete, rid, Err::BadRequest, "could not delete");
  respond(kDelete, rid, "{}");
}

// ---- secrets -----------------------------------------------------------------------------------------------------

void Server::do_secret_set(uint16_t rid, const char* js, size_t n) {
  char name[24];
  if (!j_str(js, n, "name", name, sizeof name) || !secret_name_ok(name))
    return fail(kSecretSet, rid, Err::BadRequest, "secret name not allowed");
  const char* v;
  size_t vl;
  if (!j_find(js, n, "value", &v, &vl) || v[0] != '{') return fail(kSecretSet, rid, Err::BadRequest, "value must be an object");
  if (vl > kSecretMax) return fail(kSecretSet, rid, Err::TooLarge, "value over 384 bytes");
  if (!strncmp(name, "wifi.", 5)) {
    char ssid[sys::secrets::kSsidMax + 8], psk[sys::secrets::kPskMax + 8];
    if (!j_str(v, vl, "ssid", ssid, sizeof ssid) || !sys::secrets::ssid_ok(ssid))
      return fail(kSecretSet, rid, Err::BadRequest, "bad network name");
    psk[0] = 0;
    const char* pv;
    size_t pl;
    if (j_find(v, vl, "psk", &pv, &pl) && !j_str(v, vl, "psk", psk, sizeof psk))
      return fail(kSecretSet, rid, Err::BadRequest, "bad password");
    if (!sys::secrets::psk_ok(psk)) return fail(kSecretSet, rid, Err::BadRequest, "bad password");
  }
  const std::string val(v, vl);
  if (!strncmp(name, "acct.", 5)) {
    // Same rules as the on-device account store: a token and at least one host, six accounts at most, 384 bytes.
    using sys::secrets::Result;
    const Result r = sys::secrets::acct_set(name, val.c_str());
    if (r == Result::Ok) return respond(kSecretSet, rid, "{}");
    const Err e = r == Result::TooBig ? Err::TooLarge : r == Result::NoSpace ? Err::NoSpace : Err::BadRequest;
    return fail(kSecretSet, rid, e, sys::secrets::message(r));
  }
  if (!strcmp(name, "pages") && !net::ntfy::secret_valid(val.data(), val.size()))
    return fail(kSecretSet, rid, Err::BadRequest, "bad Pages setup (topic, server or key)");
  if (!hal::kv::set(sys::secrets::kNs, name, val.c_str())) return fail(kSecretSet, rid, Err::NoSpace, "secret storage full");
  respond(kSecretSet, rid, "{}");
}

void Server::do_secret_del(uint16_t rid, const char* js, size_t n) {
  char name[24];
  if (!j_str(js, n, "name", name, sizeof name) || !secret_name_ok(name))
    return fail(kSecretDel, rid, Err::BadRequest, "secret name not allowed");
  if (!hal::kv::del(sys::secrets::kNs, name)) return fail(kSecretDel, rid, Err::NotFound, "no such secret");
  respond(kSecretDel, rid, "{}");
}

void Server::do_secret_list(uint16_t rid) {
  char keys[16][16];
  const int nk = hal::kv::keys(sys::secrets::kNs, keys, 16);
  std::string out = "[";
  bool first = true;
  for (int i = 0; i < nk; i++) {
    if (!secret_name_ok(keys[i])) continue;
    char val[kSecretMax + 16];
    if (!hal::kv::get(sys::secrets::kNs, keys[i], val, sizeof val)) continue;
    const size_t vn = strlen(val);
    char label[64] = {0};
    if (!strncmp(keys[i], "wifi.", 5)) {
      if (!j_str(val, vn, "ssid", label, sizeof label)) label[0] = 0;
    } else if (!strcmp(keys[i], "pages")) {
      snprintf(label, sizeof label, "Pages");
    } else if (!j_str(val, vn, "label", label, sizeof label)) {
      label[0] = 0;
    }
    std::string e = "{\"name\":";
    json_esc(e, keys[i]);
    e += ",\"label\":";
    json_esc(e, label);
    e += ",\"hosts\":";
    const char* hv;
    size_t hl;
    if (!strncmp(keys[i], "acct.", 5) && j_find(val, vn, "hosts", &hv, &hl) && hv[0] == '[')
      e.append(hv, hl);
    else
      e += "[]";
    int64_t added = 0;
    j_int(val, vn, "added", &added);
    char b[40];
    snprintf(b, sizeof b, ",\"added\":%lld}", (long long)added);
    e += b;
    if (out.size() + e.size() + 2 > kMaxControl - 96) break;  // ponytail: a huge host list truncates the listing
    if (!first) out += ',';
    out += e;
    first = false;
  }
  out += "]";
  respond(kSecretList, rid, out);  // never a token: only name, label, hosts, added are copied out
}

}  // namespace hsync
