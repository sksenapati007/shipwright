#include "sys/transfer_logic.h"

#include <stdio.h>
#include <string.h>

#include "sys/fsutil.h"

namespace sys {
namespace transfer {

namespace {

// First path component equals `root` (path is already path_ok).
bool root_is(const char* path, const char* root) {
  const size_t n = strlen(root);
  return path[0] == '/' && strncmp(path + 1, root, n) == 0 && (path[1 + n] == 0 || path[1 + n] == '/');
}

void append_json_str(std::string& out, const char* s) {
  out += '"';
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') out += '\\';
    out += *s;
  }
  out += '"';
}

struct ListCtx {
  std::string* out;
  int n;
  bool more;
};

bool list_cb(void* c, const hal::fs::Ent& e) {
  ListCtx* lc = (ListCtx*)c;
  if (!name_ok(e.name)) return true;  // not addressable by name: leave it out
  if (lc->n >= LIST_MAX) {
    lc->more = true;
    return false;
  }
  if (lc->n) *lc->out += ',';
  *lc->out += "{\"n\":";
  append_json_str(*lc->out, e.name);
  char b[48];
  snprintf(b, sizeof b, ",\"s\":%lu,\"d\":%s}", (unsigned long)e.size, e.dir ? "true" : "false");
  *lc->out += b;
  lc->n++;
  return true;
}

struct FindCtx {
  const char* name;
  bool found_file;
};
bool find_cb(void* c, const hal::fs::Ent& e) {
  FindCtx* fc = (FindCtx*)c;
  if (strcmp(e.name, fc->name) == 0) {
    fc->found_file = !e.dir;
    return false;
  }
  return true;
}

bool is_regular_file(const char* path) {
  char parent[fsutil::PATH_MAX_LEN + 1];
  const char* b = base_name(path);
  const size_t pl = (size_t)(b - path) - 1;  // without the slash
  if (pl == 0 || pl > fsutil::PATH_MAX_LEN) return false;
  memcpy(parent, path, pl);
  parent[pl] = 0;
  FindCtx fc{b, false};
  if (hal::fs::list(parent, find_cb, &fc) < 0) return false;
  return fc.found_file;
}

}  // namespace

bool name_ok(const char* name) {
  if (!name || !name[0] || name[0] == '.') return false;
  const size_t n = strlen(name);
  if (n > fsutil::PATH_MAX_LEN) return false;
  for (size_t i = 0; i < n; i++) {
    const unsigned char c = (unsigned char)name[i];
    if (c < 0x20 || c == 0x7F) return false;
    switch (c) {
      case '/': case '\\': case ':': case '*': case '?': case '"': case '<': case '>': case '|': return false;
      default: break;
    }
    if (c == '.' && name[i + 1] == '.') return false;
  }
  if (n >= 5 && strcmp(name + n - 5, ".part") == 0) return false;
  return true;
}

bool join_path(const char* dir, const char* name, char* out, size_t cap) {
  if (!dir || !name_ok(name)) return false;
  const int n = snprintf(out, cap, "%s/%s", dir, name);
  if (n < 0 || (size_t)n >= cap) return false;
  return fsutil::path_ok(out);
}

bool writable_path(const char* path) {
  if (!fsutil::path_ok(path)) return false;
  return root_is(path, "books") || root_is(path, "ships");
}

bool readable_path(const char* path) {
  if (!fsutil::path_ok(path)) return false;
  return root_is(path, "books") || root_is(path, "ships") || strcmp(path, "/log.txt") == 0;
}

const char* base_name(const char* path) {
  const char* s = strrchr(path, '/');
  return s ? s + 1 : path;
}

void format_pin(uint32_t random, char* out) {
  snprintf(out, PIN_DIGITS + 1, "%04lu", (unsigned long)(random % 10000u));
}

void Logic::begin(uint32_t random) {
  upload_abort();
  format_pin(random, pin_);
  fails_ = 0;
  locked_ = false;
  sent_ = 0;
}

Auth Logic::check(const char* arg) {
  if (locked_) return Auth::Locked;
  const size_t len = arg ? strlen(arg) : 0;
  char buf[PIN_DIGITS + 1] = {0};
  if (arg) memcpy(buf, arg, len < (size_t)PIN_DIGITS ? len : (size_t)PIN_DIGITS);
  unsigned diff = (len != (size_t)PIN_DIGITS) ? 1u : 0u;
  for (int i = 0; i < PIN_DIGITS; i++) diff |= (unsigned)(buf[i] ^ pin_[i]);  // constant time over the digits
  if (diff == 0) {
    fails_ = 0;
    return Auth::Ok;
  }
  if (++fails_ >= MAX_FAILURES) {
    locked_ = true;
    return Auth::Locked;
  }
  return Auth::BadPin;
}

bool Logic::list_json(const char* dir, std::string& out) const {
  if (!dir || !writable_path(dir)) return false;
  out = "{\"dir\":";
  append_json_str(out, dir);
  out += ",\"entries\":[";
  ListCtx lc{&out, 0, false};
  if (hal::fs::list(dir, list_cb, &lc) < 0) {
    out = "{\"dir\":";
    append_json_str(out, dir);
    out += ",\"entries\":[],\"more\":false}";  // a directory that does not exist yet lists as empty
    return true;
  }
  out += lc.more ? "],\"more\":true}" : "],\"more\":false}";
  return true;
}

Up Logic::upload_begin(const char* dir, const char* name, size_t expected) {
  if (!name_ok(name)) return Up::BadName;
  if (!dir || !writable_path(dir)) return Up::BadDir;
  if (up_) return Up::Busy;
  if (!join_path(dir, name, up_path_, sizeof up_path_)) return Up::BadName;
  if (expected && hal::fs::free_bytes() < (uint64_t)expected + 4096) return Up::NoSpace;
  if (!hal::fs::mkdirs(dir)) return Up::IoError;
  snprintf(up_part_, sizeof up_part_, "%s.part", up_path_);
  if (hal::fs::exists(up_part_)) hal::fs::remove(up_part_);  // stale from a dropped connection
  up_ = hal::fs::open(up_part_, "w");
  return up_ ? Up::Ok : Up::IoError;
}

bool Logic::upload_write(const void* data, size_t n) {
  if (!up_) return false;
  if (n && hal::fs::write(up_, data, n) != n) {
    upload_abort();
    return false;
  }
  return true;
}

Up Logic::upload_end() {
  if (!up_) return Up::IoError;
  hal::fs::close(up_);
  up_ = nullptr;
  if (hal::fs::exists(up_path_)) hal::fs::remove(up_path_);
  if (!hal::fs::rename(up_part_, up_path_)) {
    hal::fs::remove(up_part_);
    return Up::IoError;
  }
  sent_++;
  return Up::Ok;
}

void Logic::upload_abort() {
  if (!up_) return;
  hal::fs::close(up_);
  up_ = nullptr;
  hal::fs::remove(up_part_);
}

hal::fs::File* Logic::download_open(const char* path, uint32_t* size) const {
  if (!path || !readable_path(path)) return nullptr;
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return nullptr;
  if (size) *size = hal::fs::size(f);
  return f;
}

bool Logic::remove_file(const char* path) const {
  if (!path || !writable_path(path) || !is_regular_file(path)) return false;
  return hal::fs::remove(path);
}

}  // namespace transfer
}  // namespace sys
