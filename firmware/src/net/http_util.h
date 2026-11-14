// URL helpers for the browser, Dock and ship fetches. Portable, no HAL. Only http and https are ever accepted.
#pragma once
#include <stddef.h>

namespace net {

constexpr size_t kMaxUrl = 512;
constexpr int kMaxRedirects = 5;

// True when `url` starts with http:// or https:// (scheme case-insensitive) and has a non-empty host.
bool is_http_url(const char* url);

// Resolve `ref` against absolute `base` (RFC 3986, simplified): absolute http(s) refs, "//host", "/path", "?q",
// relative paths with "." and ".." segments. The fragment is stripped. Returns false (out = "") when the result is
// not an http(s) URL (mailto:, javascript:, file:, ...), when base is not http(s) and ref is relative, or on overflow.
// The scheme and host are lower-cased; the path is kept as is.
bool resolve_url(const char* base, const char* ref, char* out, size_t cap);

// ---- Redirects (followed by hand in the HAL, so every hop can feed the watchdog; plan 5A) ----
// 301, 302, 303, 307, 308.
bool is_redirect_status(int status);
// 301/302/303 turn a POST into a GET without a body; 307/308 keep method and body.
bool redirect_keeps_method(int status);

enum class Hop : int { Ok = 0, Bad = -1, TooMany = -2 };
// Next URL to fetch after `hops_done` redirects were already followed. `location` is resolved against `cur`
// (relative references work). Bad: empty/non-http(s) Location, overflow, or an https -> http downgrade.
// TooMany: hops_done >= kMaxRedirects. out holds the absolute URL on Ok.
Hop next_hop(const char* cur, const char* location, int hops_done, char* out, size_t cap);

}  // namespace net
