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

}  // namespace net
