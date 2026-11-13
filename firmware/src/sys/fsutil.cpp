#include "sys/fsutil.h"

#include <stdio.h>
#include <string.h>

#include "hal/fs.h"

namespace sys::fsutil {

bool path_ok(const char* path) {
  if (!path || path[0] != '/') return false;
  size_t n = strlen(path);
  if (n > PATH_MAX_LEN) return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)path[i];
    if (c < 0x20 || c == 0x7F || c == '\\') return false;
  }
  // Components: no empty, ".", "..".
  const char* p = path + 1;
  if (*p == 0) return false;  // bare "/"
  bool first = true, root_ok = false;
  while (true) {
    const char* s = p;
    while (*p && *p != '/') p++;
    size_t len = (size_t)(p - s);
    if (len == 0) return false;
    if (len == 1 && s[0] == '.') return false;
    if (len == 2 && s[0] == '.' && s[1] == '.') return false;
    if (first) {
      first = false;
      static const char* const roots[] = {"books", "ships", "data", "cache", "update"};
      for (const char* r : roots)
        if (strlen(r) == len && !memcmp(r, s, len)) root_ok = true;
      if (len == 7 && !memcmp(s, "log.txt", 7) && *p == 0) root_ok = true;
      if (!root_ok) return false;
    }
    if (*p == 0) break;
    p++;  // skip '/'
    if (*p == 0) return false;  // trailing slash
  }
  return root_ok;
}

static bool mkparent(const char* path) {
  std::string d(path);
  size_t k = d.rfind('/');
  if (k == std::string::npos || k == 0) return true;
  d.resize(k);
  return hal::fs::exists(d.c_str()) || hal::fs::mkdirs(d.c_str());
}

bool write_atomic(const char* path, const void* data, size_t n) {
  if (!path || !hal::fs::mounted()) return false;
  std::string tmp = std::string(path) + ".tmp";
  if (!mkparent(path)) return false;
  hal::fs::File* f = hal::fs::open(tmp.c_str(), "w");
  if (!f) return false;
  size_t w = n ? hal::fs::write(f, data, n) : 0;
  hal::fs::close(f);
  if (w != n) {
    hal::fs::remove(tmp.c_str());
    return false;
  }
  if (hal::fs::exists(path) && !hal::fs::remove(path)) return false;
  return hal::fs::rename(tmp.c_str(), path);
}

static bool slurp(const char* path, std::string& out, size_t max_bytes) {
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return false;
  uint32_t sz = hal::fs::size(f);
  if (sz > max_bytes) {
    hal::fs::close(f);
    return false;
  }
  out.assign(sz, '\0');
  size_t r = sz ? hal::fs::read(f, &out[0], sz) : 0;
  hal::fs::close(f);
  if (r != sz) return false;
  return true;
}

bool read_file(const char* path, std::string& out, size_t max_bytes) {
  if (!path) return false;
  if (slurp(path, out, max_bytes)) return true;
  std::string tmp = std::string(path) + ".tmp";
  return slurp(tmp.c_str(), out, max_bytes);
}

bool jsonl_append(const char* path, const char* line) {
  if (!path || !line || !hal::fs::mounted() || !mkparent(path)) return false;
  hal::fs::File* f = hal::fs::open(path, "a");
  if (!f) return false;
  size_t n = strlen(line);
  while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
  bool ok = hal::fs::write(f, line, n) == n && hal::fs::write(f, "\n", 1) == 1;
  hal::fs::close(f);
  return ok;
}

bool jsonl_trim(const char* path, size_t keep) {
  // ponytail: reads the whole file (1 MB cap), upgrade to a two-pass streaming trim if a log outgrows that.
  std::string all;
  if (!read_file(path, all, 1u << 20)) return false;
  // Collect line starts of non-empty lines.
  std::string out;
  size_t count = 0;
  for (size_t i = 0; i < all.size();) {
    size_t e = all.find('\n', i);
    if (e == std::string::npos) e = all.size();
    if (e > i && !(e - i == 1 && all[i] == '\r')) count++;
    i = e + 1;
  }
  size_t skip = count > keep ? count - keep : 0, idx = 0;
  for (size_t i = 0; i < all.size();) {
    size_t e = all.find('\n', i);
    if (e == std::string::npos) e = all.size();
    if (e > i && !(e - i == 1 && all[i] == '\r')) {
      if (idx++ >= skip) {
        out.append(all, i, e - i);
        out += '\n';
      }
    }
    i = e + 1;
  }
  return write_atomic(path, out.data(), out.size());
}

uint32_t crc32(const void* data, size_t n) {
  const uint8_t* p = (const uint8_t*)data;
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return ~c;
}

void id8(const char* name, uint32_t size, char out[9]) {
  char buf[300];
  int n = snprintf(buf, sizeof buf, "%s|%u", name ? name : "", (unsigned)size);
  if (n < 0) n = 0;
  if ((size_t)n >= sizeof buf) n = sizeof buf - 1;
  snprintf(out, 9, "%08x", (unsigned)crc32(buf, (size_t)n));
}

}  // namespace sys::fsutil
