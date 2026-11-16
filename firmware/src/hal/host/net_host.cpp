// Host net: serves responses from a fixtures.json ({"<url>": {"status": 200, "file": "x.json"}}); unknown URL
// is "offline" (-1) unless live mode shells out to curl.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>

#include "hal/host/hooks.h"
#include "hal/host/minijson.h"
#include "net/http_util.h"

namespace {
struct Fixture {
  int status;
  std::string path;
  std::string location;  // redirect target (3xx), may be relative
};
std::map<std::string, Fixture> g_fx;
bool g_wifi_on_ok = true;
bool g_live = false, g_on = false, g_joined = false, g_join_ok = true, g_assume = false;
std::vector<hal::net::Ap> g_aps;
int64_t g_ntp = 0;
std::vector<hal::host::NetCall> g_calls;
void (*g_activity)() = nullptr;

bool read_file(const std::string& path, std::string& out) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  fclose(f);
  return true;
}

// Deliver `body` in 512 byte chunks, like a socket would. Returns status or a negative host error.
int deliver(int status, const std::string& body, hal::net::Sink sink, void* ctx, size_t max_bytes) {
  if (body.size() > max_bytes) return -3;
  for (size_t off = 0; off < body.size(); off += 512) {
    size_t n = body.size() - off < 512 ? body.size() - off : 512;
    if (sink && !sink(ctx, (const uint8_t*)body.data() + off, n)) return -2;
  }
  return status;
}

int g_popens = 0;

// Same authority (host[:port]) in both URLs; mirrors the device HAL's cross-host header rule.
bool same_host(const char* a, const char* b) {
  auto auth = [](const char* u, size_t* n) {
    const char* p = strstr(u, "://");
    p = p ? p + 3 : u;
    *n = strcspn(p, "/?#");
    return p;
  };
  size_t na, nb;
  const char* pa = auth(a, &na);
  const char* pb = auth(b, &nb);
  return na == nb && strncasecmp(pa, pb, na) == 0;
}

bool safe_url(const char* u) {
  // ponytail: live mode only; http(s) scheme only (no option or file:// injection), nothing that could break out of single quotes; replace curl with a socket client if live use grows.
  if (strncmp(u, "http://", 7) != 0 && strncmp(u, "https://", 8) != 0) return false;
  for (; *u; u++)
    if (*u == '\'' || *u == '\\' || (unsigned char)*u < 0x21) return false;
  return true;
}
}  // namespace

namespace hal::host {
void net_reset() {
  g_fx.clear();
  g_live = g_on = g_joined = false;
  g_wifi_on_ok = true;
  g_join_ok = true;
  g_assume = false;
  g_aps.clear();
  g_ntp = 0;
  g_calls.clear();
  g_activity = nullptr;
  g_popens = 0;
}
int net_popen_count() { return g_popens; }
bool net_load_fixtures(const char* json_path) {
  std::string text;
  if (!read_file(json_path, text)) return false;
  minijson::Value v;
  if (!minijson::parse(text, v) || v.t != minijson::Value::Obj) return false;
  std::string dir = json_path;
  size_t slash = dir.rfind('/');
  dir = slash == std::string::npos ? "" : dir.substr(0, slash + 1);
  for (size_t i = 0; i < v.keys.size(); i++) {
    const minijson::Value* st = v.a[i].get("status");
    const minijson::Value* fl = v.a[i].get("file");
    Fixture fx;
    fx.status = st && st->t == minijson::Value::Num ? (int)st->n : 200;
    fx.path = fl && fl->t == minijson::Value::Str ? dir + fl->s : "";
    const minijson::Value* lc = v.a[i].get("location");
    if (lc && lc->t == minijson::Value::Str) fx.location = lc->s;
    g_fx[v.keys[i]] = fx;
  }
  return true;
}
void net_set_live(bool v) { g_live = v; }
void net_set_wifi_on_ok(bool v) { g_wifi_on_ok = v; }  // tests: wifi_on() fails (radio StartFailed)
void net_assume_joined(bool v) { g_assume = v; }
void net_set_aps(const std::vector<net::Ap>& aps) { g_aps = aps; }
void net_set_join_result(bool ok) { g_join_ok = ok; }
void net_set_ntp_time(int64_t unix) { g_ntp = unix; }
const std::vector<NetCall>& net_calls() { return g_calls; }
void net_set_activity_hook(void (*fn)()) { g_activity = fn; }
}  // namespace hal::host

namespace hal::net {
bool wifi_on() {
  if (g_activity) g_activity();
  if (!g_wifi_on_ok) return false;
  g_on = true;
  return true;
}
void wifi_off() {
  g_on = false;
  g_joined = false;
}
int scan(Ap* out, int max) {
  int n = 0;
  for (auto& ap : g_aps) {
    if (n >= max) break;
    out[n++] = ap;
  }
  return n;
}
bool join(const char* ssid, const char*, uint32_t) {
  if (!g_on || !ssid) return false;
  g_joined = g_join_ok;
  return g_joined;
}
bool joined() { return g_on && (g_joined || g_assume); }

int http(const Req& r, Sink sink, void* ctx, size_t max_bytes) {
  if (!r.url) return -1;
  if (g_activity) g_activity();
  // Redirects are followed here like the device HAL does (net::next_hop): up to kMaxRedirects hops, relative
  // Location resolved, no https -> http downgrade. Every request, hop included, is recorded in net_calls().
  char url[::net::kMaxUrl + 1];
  if (strlen(r.url) > ::net::kMaxUrl) return -1;
  strcpy(url, r.url);
  const char* method = r.method ? r.method : "GET";
  for (int hops = 0;; hops++) {
    {
      hal::host::NetCall nc{method, url, {}};
      const bool same = same_host(r.url, url);
      for (int i = 0; i < 6; i++)  // every slot: a GET has no Content-Type in hdr[0] but may carry Authorization in hdr[1]
        if (r.hdr[i] && (same || strncasecmp(r.hdr[i], "Content-Type:", 13) == 0)) nc.hdrs.push_back(r.hdr[i]);
      g_calls.push_back(nc);
    }
    auto it = g_fx.find(url);
    if (it == g_fx.end()) break;
    if (::net::is_redirect_status(it->second.status) && !it->second.location.empty()) {
      char next[::net::kMaxUrl + 1];
      if (::net::next_hop(url, it->second.location.c_str(), hops, next, sizeof next) != ::net::Hop::Ok) return -7;
      strcpy(url, next);
      if (!::net::redirect_keeps_method(it->second.status)) method = "GET";
      continue;
    }
    std::string body;
    if (!it->second.path.empty() && !read_file(it->second.path, body)) return -1;
    return deliver(it->second.status, body, sink, ctx, max_bytes);
  }
  if (!g_live || !safe_url(r.url)) return -1;
  const char* m = r.method ? r.method : "GET";
  if (strcmp(m, "GET") != 0 && strcmp(m, "POST") != 0) return -1;
  std::string cmd = std::string("curl -sS -L --proto =http,https --proto-redir =http,https -m 20 -X ") + m + " -w '\\n%{http_code}' -- '" + r.url + "' 2>/dev/null";
  g_popens++;
  FILE* p = popen(cmd.c_str(), "r");
  if (!p) return -1;
  std::string all;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, p)) > 0 && all.size() <= max_bytes + 16) all.append(buf, n);
  pclose(p);
  size_t nl = all.rfind('\n');
  if (nl == std::string::npos) return -1;
  int status = atoi(all.c_str() + nl + 1);
  if (status <= 0) return -1;
  return deliver(status, all.substr(0, nl), sink, ctx, max_bytes);
}

bool ntp(uint32_t) {
  if (g_ntp == 0) return false;
  return hal::clock::set(g_ntp);
}
}  // namespace hal::net
