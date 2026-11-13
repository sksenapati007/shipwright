// Host fs: stdio under a root directory. Paths are card-absolute ("/books/a.epub") and cannot leave the root.
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <string>

#include "hal/host/hooks.h"

namespace hal::fs {
struct File {
  FILE* f;
};
}  // namespace hal::fs

namespace {
std::string g_root;
bool g_mounted = false;

// Validates a card path and maps it under the root. Rejects relative paths, "..", NUL-free guaranteed by C string.
bool map_path(const char* path, std::string& out) {
  if (!g_mounted || !path || path[0] != '/') return false;
  const char* p = path;
  while (*p) {
    while (*p == '/') p++;
    const char* s = p;
    while (*p && *p != '/') p++;
    size_t n = (size_t)(p - s);
    if (n == 2 && s[0] == '.' && s[1] == '.') return false;
  }
  out = g_root + path;
  return true;
}
}  // namespace

namespace hal::host {
void fs_reset() {
  g_root.clear();
  g_mounted = false;
}
void fs_set_root(const char* dir) {
  g_root = dir ? dir : "";
  while (g_root.size() > 1 && g_root.back() == '/') g_root.pop_back();
  g_mounted = false;
}
}  // namespace hal::host

namespace hal::fs {
bool mount() {
  struct stat st;
  g_mounted = !g_root.empty() && stat(g_root.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
  return g_mounted;
}
bool mounted() { return g_mounted; }
void unmount() { g_mounted = false; }

File* open(const char* path, const char* mode) {
  std::string p;
  if (!mode || !map_path(path, p)) return nullptr;
  const char* m = nullptr;
  if (!strcmp(mode, "r")) m = "rb";
  else if (!strcmp(mode, "w")) m = "wb";
  else if (!strcmp(mode, "a")) m = "ab";
  else if (!strcmp(mode, "r+")) m = "r+b";
  if (!m) return nullptr;
  FILE* f = fopen(p.c_str(), m);
  if (!f) return nullptr;
  return new File{f};
}
size_t read(File* f, void* b, size_t n) { return f ? fread(b, 1, n, f->f) : 0; }
size_t write(File* f, const void* b, size_t n) { return f ? fwrite(b, 1, n, f->f) : 0; }
bool seek(File* f, uint32_t pos) { return f && fseek(f->f, (long)pos, SEEK_SET) == 0; }
uint32_t tell(File* f) { return f ? (uint32_t)ftell(f->f) : 0; }
uint32_t size(File* f) {
  if (!f) return 0;
  long cur = ftell(f->f);
  fseek(f->f, 0, SEEK_END);
  long end = ftell(f->f);
  fseek(f->f, cur, SEEK_SET);
  return end < 0 ? 0 : (uint32_t)end;
}
void close(File* f) {
  if (!f) return;
  fclose(f->f);
  delete f;
}
bool exists(const char* path) {
  std::string p;
  struct stat st;
  return map_path(path, p) && stat(p.c_str(), &st) == 0;
}
bool remove(const char* path) {
  std::string p;
  return map_path(path, p) && ::remove(p.c_str()) == 0;
}
bool rename(const char* from, const char* to) {
  std::string a, b;
  return map_path(from, a) && map_path(to, b) && ::rename(a.c_str(), b.c_str()) == 0;
}
bool mkdirs(const char* path) {
  std::string p;
  if (!map_path(path, p)) return false;
  for (size_t i = g_root.size() + 1; i <= p.size(); i++) {
    if (i == p.size() || p[i] == '/') {
      std::string part = p.substr(0, i);
      if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST) return false;
    }
  }
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
int list(const char* dir, bool (*cb)(void* ctx, const Ent&), void* ctx) {
  std::string p;
  if (!map_path(dir, p)) return -1;
  DIR* d = opendir(p.c_str());
  if (!d) return -1;
  int n = 0;
  while (struct dirent* e = readdir(d)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if (strlen(e->d_name) >= sizeof(Ent::name)) continue;
    std::string full = p + "/" + e->d_name;
    struct stat st;
    if (stat(full.c_str(), &st) != 0) continue;
    Ent ent;
    strncpy(ent.name, e->d_name, sizeof ent.name);
    ent.name[sizeof ent.name - 1] = 0;
    ent.dir = S_ISDIR(st.st_mode);
    ent.size = ent.dir ? 0 : (uint32_t)st.st_size;
    n++;
    if (cb && !cb(ctx, ent)) break;
  }
  closedir(d);
  return n;
}
uint64_t free_bytes() {
  struct statvfs sv;
  if (!g_mounted || statvfs(g_root.c_str(), &sv) != 0) return 0;
  return (uint64_t)sv.f_bavail * sv.f_frsize;
}
}  // namespace hal::fs
