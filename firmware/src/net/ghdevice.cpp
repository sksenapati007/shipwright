#include "net/ghdevice.h"

#include <stdio.h>
#include <string.h>
#include <string>

#include "hal/clock.h"
#include "hal/net.h"
#include "sys/secrets.h"

namespace net {
namespace ghdevice {

namespace {

struct Acc {
  std::string body;
  bool over = false;
};
bool acc_sink(void* ctx, const uint8_t* p, size_t n) {
  Acc* a = (Acc*)ctx;
  if (a->body.size() + n > kMaxBody) {
    a->over = true;
    return false;
  }
  a->body.append((const char*)p, n);
  return true;
}

// Value of a top-level JSON string field, un-escaped, cut at cap - 1. False when absent or not a string.
bool jstr(const char* js, const char* name, char* out, size_t cap) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\"", name);
  const char* p = strstr(js, pat);
  if (!p) return false;
  p += strlen(pat);
  while (*p == ' ') p++;
  if (*p++ != ':') return false;
  while (*p == ' ') p++;
  if (*p++ != '"') return false;
  size_t n = 0;
  while (*p && *p != '"') {
    if (*p == '\\') {
      p++;
      if (!*p) return false;
    }
    if (n + 1 >= cap) return false;  // too long to be what GitHub sends: refuse rather than cut a token
    out[n++] = *p++;
  }
  if (*p != '"') return false;
  out[n] = 0;
  return true;
}

bool jnum(const char* js, const char* name, uint32_t* out) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\"", name);
  const char* p = strstr(js, pat);
  if (!p) return false;
  p += strlen(pat);
  while (*p == ' ') p++;
  if (*p++ != ':') return false;
  while (*p == ' ') p++;
  if (*p < '0' || *p > '9') return false;
  unsigned long v = 0;
  while (*p >= '0' && *p <= '9' && v < 100000000UL) v = v * 10 + (unsigned long)(*p++ - '0');
  *out = (uint32_t)v;
  return true;
}

// Form-encodes a value: unreserved characters stay, everything else becomes %XX.
void enc(std::string& out, const char* s) {
  static const char hex[] = "0123456789ABCDEF";
  for (; *s; s++) {
    const unsigned char c = (unsigned char)*s;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')
      out += (char)c;
    else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
}

// POST a form body, Accept: application/json. Returns Ok and fills body, or the failure.
Err post(const char* url, const std::string& form, std::string& body, int* http_status) {
  if (http_status) *http_status = 0;
  Acc acc;
  hal::net::Req rq = {};
  rq.method = "POST";
  rq.url = url;
  rq.hdr[0] = "Accept: application/json";
  rq.hdr[1] = "Content-Type: application/x-www-form-urlencoded";
  rq.body = (const uint8_t*)form.data();
  rq.body_len = form.size();
  const int st = hal::net::http(rq, acc_sink, &acc, kMaxBody + 1);
  if (http_status) *http_status = st;
  if (acc.over || st == -3) return Err::BadResponse;
  if (st < 0) return Err::Offline;
  // GitHub answers the poll errors (authorization_pending, ...) with HTTP 200 and an "error" field; a 4xx on the code
  // request (bad client id) carries {"error":...} too. Hand the body to the parser either way for 2xx and 4xx.
  if (st < 200 || st >= 500) return Err::Http;
  body.swap(acc.body);
  return Err::Ok;
}

}  // namespace

namespace {
const char* g_test_id = nullptr;
}
const char* client_id() { return g_test_id ? g_test_id : SHIPWRIGHT_GITHUB_CLIENT_ID; }
void set_client_id_for_test(const char* id) { g_test_id = id; }

const char* message(Err e) {
  switch (e) {
    case Err::Ok: return "";
    case Err::NoClientId: return "Add a token in Harbor";
    case Err::Offline: return "Could not reach GitHub";
    case Err::Http: return "GitHub is not answering";
    case Err::BadResponse: return "GitHub sent an unexpected answer";
    case Err::Expired: return "The code expired";
    case Err::Denied: return "Sign-in was declined";
    case Err::NoSpace: return "Could not save the token";
    case Err::Cancelled: return "Cancelled";
  }
  return "";
}

Err parse_code(const char* body, Code* out) {
  if (!body || !out) return Err::BadResponse;
  Code c = {};
  uint32_t exp = 0, itv = 0;
  if (!jstr(body, "device_code", c.device_code, sizeof c.device_code)) return Err::BadResponse;
  if (!jstr(body, "user_code", c.user_code, sizeof c.user_code)) return Err::BadResponse;
  if (!jstr(body, "verification_uri", c.uri, sizeof c.uri)) return Err::BadResponse;
  if (!c.device_code[0] || !c.user_code[0] || strncmp(c.uri, "https://", 8) != 0) return Err::BadResponse;
  if (!jnum(body, "expires_in", &exp) || exp == 0) exp = 900;
  if (!jnum(body, "interval", &itv) || itv == 0) itv = kDefaultIntervalS;
  c.expires_s = exp > kMaxExpiresS ? kMaxExpiresS : exp;
  c.interval_s = itv > 60 ? 60 : itv;
  *out = c;
  return Err::Ok;
}

Poll parse_poll(const char* body, char* token, size_t cap) {
  if (!body) return Poll::Error;
  char err[32];
  if (jstr(body, "error", err, sizeof err)) {
    if (!strcmp(err, "authorization_pending")) return Poll::Pending;
    if (!strcmp(err, "slow_down")) return Poll::SlowDown;
    if (!strcmp(err, "expired_token")) return Poll::Expired;
    if (!strcmp(err, "access_denied")) return Poll::Denied;
    return Poll::Error;
  }
  if (token && cap && jstr(body, "access_token", token, cap) && token[0]) return Poll::Success;
  return Poll::Error;
}

Err request_code(const char* client, Code* out, int* http_status) {
  if (!client || !client[0]) return Err::NoClientId;
  std::string form = "client_id=";
  enc(form, client);
  form += "&scope=";
  enc(form, kScope);
  std::string body;
  const Err e = post(kCodeUrl, form, body, http_status);
  if (e != Err::Ok) return e;
  return parse_code(body.c_str(), out);
}

Poll poll_once(const char* client, const char* device_code, char* token, size_t cap, int* http_status) {
  std::string form = "client_id=";
  enc(form, client ? client : "");
  form += "&device_code=";
  enc(form, device_code ? device_code : "");
  form += "&grant_type=";
  enc(form, "urn:ietf:params:oauth:grant-type:device_code");
  std::string body;
  const Err e = post(kTokenUrl, form, body, http_status);
  Poll p = Poll::Error;
  if (e == Err::Ok) p = parse_poll(body.c_str(), token, cap);
  if (!body.empty()) memset(&body[0], 0, body.size());  // the body may hold the token
  return p;
}

Err store_token(const char* token) {
  const int64_t now = hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0;
  const sys::secrets::Result r = sys::secrets::acct_put_bearer(kAccountName, "GitHub", kHost, token, now);
  return r == sys::secrets::Result::Ok ? Err::Ok : Err::NoSpace;
}

// ---- Flow ----

void Flow::wipe() { memset(&code_, 0, sizeof code_); }

Err Flow::start() {
  wipe();
  state_ = State::Idle;
  polls_ = 0;
  err_ = request_code(client_id(), &code_, nullptr);
  if (err_ != Err::Ok) {
    state_ = State::Failed;
    wipe();
    return err_;
  }
  started_ms_ = hal::clock::millis();
  next_ms_ = started_ms_ + code_.interval_s * 1000u;
  state_ = State::Waiting;
  return Err::Ok;
}

uint32_t Flow::seconds_left() const {
  if (state_ != State::Waiting) return 0;
  const uint32_t el = (hal::clock::millis() - started_ms_) / 1000u;
  return el >= code_.expires_s ? 0 : code_.expires_s - el;
}

Flow::State Flow::step() {
  if (state_ != State::Waiting) return state_;
  const uint32_t now = hal::clock::millis();
  if (now - started_ms_ >= code_.expires_s * 1000u) {
    err_ = Err::Expired;
    state_ = State::Failed;
    wipe();
    return state_;
  }
  if ((int32_t)(now - next_ms_) < 0) return state_;
  char token[160];
  const Poll p = poll_once(client_id(), code_.device_code, token, sizeof token, nullptr);
  polls_++;
  const uint32_t after = hal::clock::millis();
  switch (p) {
    case Poll::Pending:
      next_ms_ = after + code_.interval_s * 1000u;
      break;
    case Poll::SlowDown:
      code_.interval_s += kSlowDownAddS;  // GitHub: add 5 seconds to every later poll
      next_ms_ = after + code_.interval_s * 1000u;
      break;
    case Poll::Expired:
      err_ = Err::Expired;
      state_ = State::Failed;
      break;
    case Poll::Denied:
      err_ = Err::Denied;
      state_ = State::Failed;
      break;
    case Poll::Success:
      err_ = store_token(token);
      state_ = err_ == Err::Ok ? State::Done : State::Failed;
      break;
    case Poll::Error:
      // A network blip or a body we cannot read: try again at the normal pace until the code expires.
      next_ms_ = after + code_.interval_s * 1000u;
      break;
  }
  memset(token, 0, sizeof token);
  if (state_ != State::Waiting) wipe();
  return state_;
}

void Flow::cancel() {
  wipe();
  state_ = State::Idle;
  err_ = Err::Cancelled;
}

}  // namespace ghdevice
}  // namespace net
