#include "net/http_util.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

namespace net {
namespace {
bool ieq_prefix(const char* s, const char* pre) {
  for (; *pre; s++, pre++)
    if (tolower((unsigned char)*s) != *pre) return false;
  return true;
}
size_t scheme_len(const char* u) {  // "http://" -> 7, "https://" -> 8, else 0
  if (ieq_prefix(u, "http://")) return 7;
  if (ieq_prefix(u, "https://")) return 8;
  return 0;
}
// Does `s` start with "<scheme>:" (RFC 3986 scheme chars)?
bool has_scheme(const char* s) {
  if (!isalpha((unsigned char)*s)) return false;
  for (s++; *s && *s != ':' && *s != '/' && *s != '?' && *s != '#'; s++)
    if (!isalnum((unsigned char)*s) && *s != '+' && *s != '-' && *s != '.') return false;
  return *s == ':';
}
bool ctl_or_space(const char* s) {
  for (; *s; s++)
    if ((unsigned char)*s <= 0x20 || *s == 0x7f) return true;
  return false;
}

struct Parts {
  char scheme[8];
  char auth[256];
  char path[kMaxUrl];
  char query[kMaxUrl];  // without '?'
  bool has_query;
};

bool split_abs(const char* u, Parts* p) {
  size_t sl = scheme_len(u);
  if (!sl) return false;
  strcpy(p->scheme, sl == 7 ? "http" : "https");
  const char* a = u + sl;
  size_t al = strcspn(a, "/?#");
  if (al == 0 || al >= sizeof p->auth) return false;
  for (size_t i = 0; i < al; i++) p->auth[i] = (char)tolower((unsigned char)a[i]);
  p->auth[al] = 0;
  const char* r = a + al;
  size_t pl = strcspn(r, "?#");
  if (pl >= sizeof p->path) return false;
  memcpy(p->path, r, pl);
  p->path[pl] = 0;
  if (!p->path[0]) strcpy(p->path, "/");
  r += pl;
  p->has_query = *r == '?';
  p->query[0] = 0;
  if (p->has_query) {
    size_t ql = strcspn(r + 1, "#");
    if (ql >= sizeof p->query) return false;
    memcpy(p->query, r + 1, ql);
    p->query[ql] = 0;
  }
  return true;
}

// Remove "." and ".." segments from an absolute path in place.
void normalize_path(char* path) {
  char out[kMaxUrl];
  size_t o = 0;
  const char* s = path;
  while (*s) {
    // s points at '/'
    const char* e = s + 1;
    size_t n = strcspn(e, "/");
    if (n == 1 && e[0] == '.') {
      if (!e[n]) out[o++] = '/';  // trailing "/."
    } else if (n == 2 && e[0] == '.' && e[1] == '.') {
      while (o > 0 && out[o - 1] != '/') o--;
      if (o > 0) o--;  // drop the '/' that opened the removed segment
      if (!e[n]) out[o++] = '/';
    } else {
      out[o++] = '/';
      memcpy(out + o, e, n);
      o += n;
    }
    s = e + n;
  }
  if (o == 0) out[o++] = '/';
  out[o] = 0;
  strcpy(path, out);
}
}  // namespace

bool is_http_url(const char* url) {
  if (!url || ctl_or_space(url)) return false;
  size_t sl = scheme_len(url);
  return sl && url[sl] && url[sl] != '/' && url[sl] != '?' && url[sl] != '#';
}

bool resolve_url(const char* base, const char* ref, char* out, size_t cap) {
  if (!out || cap == 0) return false;
  out[0] = 0;
  if (!ref || !base) return false;
  while (*ref == ' ') ref++;
  size_t rl = strlen(ref);
  while (rl && ref[rl - 1] == ' ') rl--;
  if (rl >= kMaxUrl) return false;
  char r[kMaxUrl];
  memcpy(r, ref, rl);
  r[rl] = 0;
  if (ctl_or_space(r)) return false;
  // strip fragment
  char* hash = strchr(r, '#');
  if (hash) *hash = 0;

  Parts t;
  if (has_scheme(r)) {
    if (!split_abs(r, &t)) return false;  // non-http(s) scheme or empty host
  } else {
    Parts b;
    if (!split_abs(base, &b)) return false;
    t = b;
    if (r[0] == '/' && r[1] == '/') {  // network-path reference
      char tmp[kMaxUrl + 16];
      snprintf(tmp, sizeof tmp, "%s:%s", b.scheme, r);
      if (!split_abs(tmp, &t)) return false;
    } else if (r[0] == '/') {
      char* q = strchr(r, '?');
      size_t pl = q ? (size_t)(q - r) : strlen(r);
      memcpy(t.path, r, pl);
      t.path[pl] = 0;
      t.has_query = q != nullptr;
      strcpy(t.query, q ? q + 1 : "");
    } else if (r[0] == '?') {
      t.has_query = true;
      strcpy(t.query, r + 1);
    } else if (r[0] == 0) {
      // empty reference (e.g. "#frag"): the base document itself, base query kept
    } else {
      char* q = strchr(r, '?');
      size_t pl = q ? (size_t)(q - r) : strlen(r);
      char* slash = strrchr(b.path, '/');
      size_t dir = (size_t)(slash - b.path) + 1;
      if (dir + pl >= sizeof t.path) return false;
      memcpy(t.path, b.path, dir);
      memcpy(t.path + dir, r, pl);
      t.path[dir + pl] = 0;
      t.has_query = q != nullptr;
      strcpy(t.query, q ? q + 1 : "");
    }
  }
  normalize_path(t.path);
  int n = snprintf(out, cap, "%s://%s%s%s%s", t.scheme, t.auth, t.path, t.has_query ? "?" : "", t.query);
  if (n < 0 || (size_t)n >= cap || (size_t)n >= kMaxUrl) {
    out[0] = 0;
    return false;
  }
  return true;
}

}  // namespace net

namespace net {

bool is_redirect_status(int s) { return s == 301 || s == 302 || s == 303 || s == 307 || s == 308; }
bool redirect_keeps_method(int s) { return s == 307 || s == 308; }

Hop next_hop(const char* cur, const char* location, int hops_done, char* out, size_t cap) {
  if (cap) out[0] = 0;
  if (hops_done >= kMaxRedirects) return Hop::TooMany;
  if (!cur || !location || !location[0] || !cap) return Hop::Bad;
  if (!resolve_url(cur, location, out, cap)) return Hop::Bad;
  // Never downgrade a TLS request to clear text.
  if (strncasecmp(cur, "https://", 8) == 0 && strncasecmp(out, "http://", 7) == 0) {
    out[0] = 0;
    return Hop::Bad;
  }
  return Hop::Ok;
}

}  // namespace net
