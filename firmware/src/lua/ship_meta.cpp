#include "lua/ship_meta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "hal/fs.h"
#include "sys/fsutil.h"

namespace lua::ship_meta {
namespace {

void copy_trim(char* dst, size_t cap, const char* s, size_t n) {
  while (n && (*s == ' ' || *s == '\t')) s++, n--;
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) n--;
  if (n >= cap) {
    n = cap - 1;
    while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;  // do not cut a UTF-8 sequence
  }
  memcpy(dst, s, n);
  dst[n] = 0;
}

bool is_lua(const char* name) {
  const size_t n = strlen(name);
  if (n < 5 || name[0] == '.') return false;
  const char* e = name + n - 4;
  return e[0] == '.' && (e[1] | 32) == 'l' && (e[2] | 32) == 'u' && (e[3] | 32) == 'a';
}

int ci_cmp(const char* a, const char* b) {
  for (;; a++, b++) {
    int x = (unsigned char)*a, y = (unsigned char)*b;
    if (x >= 'A' && x <= 'Z') x += 32;
    if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return x - y;
    if (!x) return 0;
  }
}

// ponytail: remembers at most NAME_SCAN_MAX candidate file names (~120 B each), so a card with more ships than that
// lists the alphabetically-first 64 of the first NAME_SCAN_MAX in directory order; upgrade: a bounded top-N heap.
constexpr size_t NAME_SCAN_MAX = 512;

struct ScanCtx {
  std::vector<std::string> names;
  int n = 0;
};

bool on_name(void* p, const hal::fs::Ent& e) {
  ScanCtx* c = (ScanCtx*)p;
  if (e.dir || !is_lua(e.name) || e.size > budget::LUA_SOURCE_MAX) return true;
  char path[PATH_CAP + 16];
  const int pl = snprintf(path, sizeof path, "/ships/%s", e.name);
  if (pl < 0 || (size_t)pl >= PATH_CAP || !sys::fsutil::path_ok(path)) return true;
  if (c->names.size() >= NAME_SCAN_MAX) return false;
  c->names.emplace_back(e.name);
  return true;
}

void fill(Entry& en, const char* name) {
  char path[PATH_CAP + 16];
  const int pl = snprintf(path, sizeof path, "/ships/%s", name);
  memcpy(en.path, path, (size_t)pl + 1);
  char head[1024];
  size_t got = 0;
  if (hal::fs::File* f = hal::fs::open(path, "r")) {
    got = hal::fs::read(f, head, sizeof head);
    hal::fs::close(f);
  }
  en.has_header = parse(head, got, &en.meta);
  if (!en.has_header) {
    const size_t stem = strlen(name) - 4;
    copy_trim(en.meta.name, sizeof en.meta.name, name, stem);
  }
}

}  // namespace

bool parse(const char* text, size_t n, Meta* m) {
  memset(m, 0, sizeof *m);
  if (!text) return false;
  size_t i = 0;
  if (n >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) i = 3;
  bool found = false;
  for (int line = 0; line < budget::SHIP_HEADER_LINES && i < n; line++) {
    size_t e = i;
    while (e < n && text[e] != '\n') e++;
    size_t s = i, len = e - i;
    i = e < n ? e + 1 : n;
    while (len && (text[s + len - 1] == '\r')) len--;
    while (len && (text[s] == ' ' || text[s] == '\t')) s++, len--;
    if (len < 2 || text[s] != '-' || text[s + 1] != '-') continue;
    s += 2, len -= 2;
    while (len && (text[s] == ' ' || text[s] == '\t')) s++, len--;
    if (!len || text[s] != '@') continue;
    s++, len--;
    size_t k = 0;
    while (k < len && text[s + k] != ' ' && text[s + k] != '\t') k++;
    const char* key = text + s;
    const char* val = text + s + k;
    const size_t vl = len - k;
    auto is = [&](const char* w) { return strlen(w) == k && !strncmp(key, w, k); };
    if (is("ship")) {
      copy_trim(m->name, sizeof m->name, val, vl);
      if (m->name[0]) found = true;
    } else if (is("icon")) copy_trim(m->icon, sizeof m->icon, val, vl);
    else if (is("version")) copy_trim(m->version, sizeof m->version, val, vl);
    else if (is("accounts")) copy_trim(m->accounts, sizeof m->accounts, val, vl);
    else if (is("api")) {
      char b[12];
      copy_trim(b, sizeof b, val, vl);
      m->api = atoi(b);
    }
  }
  return found;
}

int scan(Entry* out, int max) {
  if (max > (int)budget::LAUNCHER_MAX_SHIPS) max = (int)budget::LAUNCHER_MAX_SHIPS;
  if (!out || max <= 0) return 0;
  ScanCtx c;
  hal::fs::list("/ships", on_name, &c);
  std::sort(c.names.begin(), c.names.end(), [](const std::string& a, const std::string& b) {
    const int r = ci_cmp(a.c_str(), b.c_str());
    return r ? r < 0 : a < b;
  });
  if ((int)c.names.size() > max) c.names.resize((size_t)max);
  c.n = (int)c.names.size();
  for (int i = 0; i < c.n; i++) fill(out[i], c.names[(size_t)i].c_str());
  std::sort(out, out + c.n, [](const Entry& a, const Entry& b) {
    const int r = ci_cmp(a.meta.name, b.meta.name);
    return r ? r < 0 : strcmp(a.path, b.path) < 0;
  });
  return c.n;
}

int install_builtin(const Builtin* list, size_t n) {
  int wrote = 0;
  for (size_t i = 0; i < n; i++) {
    char path[PATH_CAP + 16];
    snprintf(path, sizeof path, "/ships/%s", list[i].name);
    if (!sys::fsutil::path_ok(path) || hal::fs::exists(path)) continue;
    if (sys::fsutil::write_atomic(path, list[i].src, list[i].len)) wrote++;
  }
  return wrote;
}

bool install_art_file(const char* name, const void* data, size_t len) {
  char path[PATH_CAP + 16];
  snprintf(path, sizeof path, "/ships/art/%s", name);
  if (!sys::fsutil::path_ok(path) || hal::fs::exists(path)) return false;
  return sys::fsutil::write_atomic(path, data, len);
}

}  // namespace lua::ship_meta
