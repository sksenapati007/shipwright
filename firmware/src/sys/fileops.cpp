#include "sys/fileops.h"

#include <string.h>

#include <string>
#include <vector>

#include "hal/fs.h"
#include "sys/fsutil.h"
#include "sys/watchdog.h"

namespace sys::fileops {

namespace {
constexpr size_t WALK_PATH_CAP = 400;  // deep children may exceed the 120-byte limit the top-level path passed

bool top_level(const char* p) { return p[0] == '/' && strchr(p + 1, '/') == nullptr; }

struct Child {
  std::string name;
  bool dir;
};
bool collect_cb(void* ctx, const hal::fs::Ent& e) {
  ((std::vector<Child>*)ctx)->push_back({e.name, e.dir});
  return true;
}
// ponytail: names of one folder held on the heap while it is walked (a folder of thousands of files costs tens of
// KB for the length of the walk), upgrade path: delete in batches of 64 and re-list.
bool list_children(const char* path, std::vector<Child>& out) {
  return hal::fs::list(path, collect_cb, &out) >= 0;
}

bool is_dir(const char* path) { return hal::fs::list(path, nullptr, nullptr) >= 0; }

// Validates the child names of a walk: they come from the card, so no '/', "." or ".." and bounded.
bool child_ok(const std::string& n) {
  return !n.empty() && n != "." && n != ".." && n.find('/') == std::string::npos;
}

Err tally_rec(std::string& path, int depth, Tally& t) {
  if (depth > MAX_DEPTH) return Err::TooDeep;
  std::vector<Child> kids;
  if (!list_children(path.c_str(), kids)) return Err::Io;
  for (const Child& c : kids) {
    if (!child_ok(c.name)) return Err::BadPath;
    sys::watchdog::feed();
    const size_t keep = path.size();
    path += '/';
    path += c.name;
    if (path.size() >= WALK_PATH_CAP) return Err::BadPath;
    if (c.dir) {
      t.dirs++;
      const Err e = tally_rec(path, depth + 1, t);
      if (e != Err::Ok) return e;
    } else {
      t.files++;
    }
    path.resize(keep);
  }
  return Err::Ok;
}

struct SizeCtx {
  uint64_t bytes = 0;
};
bool size_cb(void* ctx, const hal::fs::Ent& e) {
  if (!e.dir) ((SizeCtx*)ctx)->bytes += e.size;
  return true;
}

// Tally with sizes: walks like tally_rec, adding file sizes from the listing.
Err tally_sized(std::string& path, int depth, Tally& t) {
  if (depth > MAX_DEPTH) return Err::TooDeep;
  SizeCtx sc;
  if (hal::fs::list(path.c_str(), size_cb, &sc) < 0) return Err::Io;
  t.bytes += sc.bytes;
  return Err::Ok;
}

struct Walker {
  Progress cb;
  void* ctx;
  uint32_t removed = 0;
  void tick() {
    removed++;
    sys::watchdog::feed();
    if (cb) cb(ctx, removed);
  }
};

Err remove_rec(std::string& path, int depth, Walker& w) {
  if (depth > MAX_DEPTH) return Err::TooDeep;
  std::vector<Child> kids;
  if (!list_children(path.c_str(), kids)) return Err::Io;
  for (const Child& c : kids) {
    if (!child_ok(c.name)) return Err::BadPath;
    const size_t keep = path.size();
    path += '/';
    path += c.name;
    if (path.size() >= WALK_PATH_CAP) return Err::BadPath;
    if (c.dir) {
      const Err e = remove_rec(path, depth + 1, w);
      if (e != Err::Ok) return e;
    } else {
      if (!hal::fs::remove(path.c_str())) return Err::Io;
      w.tick();
    }
    path.resize(keep);
  }
  if (!hal::fs::remove(path.c_str())) return Err::Io;
  w.tick();
  return Err::Ok;
}

// Nesting depth of the deepest folder under `path` (0 = no subfolders), -1 on a listing error.
int max_depth(std::string& path, int depth) {
  if (depth > MAX_DEPTH) return depth;
  std::vector<Child> kids;
  if (!list_children(path.c_str(), kids)) return -1;
  int deepest = depth;
  for (const Child& c : kids) {
    if (!c.dir || !child_ok(c.name)) continue;
    sys::watchdog::feed();
    const size_t keep = path.size();
    path += '/';
    path += c.name;
    const int d = max_depth(path, depth + 1);
    path.resize(keep);
    if (d < 0) return -1;
    if (d > deepest) deepest = d;
    if (deepest > MAX_DEPTH) return deepest;
  }
  return deepest;
}

// Common entry check for an existing top-level argument; `root_ok` false also refuses the fixed folders.
Err check_source(const char* p, bool allow_top_level) {
  if (!p) return Err::BadPath;
  if (!p[0] || (p[0] == '/' && p[1] == 0)) return Err::Protected;
  if (!sys::fsutil::path_ok(p)) return Err::BadPath;
  if (!allow_top_level && top_level(p)) return Err::Protected;
  return Err::Ok;
}
}  // namespace

const char* err_text(Err e) {
  switch (e) {
    case Err::Ok: return "Done";
    case Err::BadPath: return "Not allowed here";
    case Err::Protected: return "Protected";
    case Err::NotFound: return "Not found";
    case Err::Exists: return "Already exists";
    case Err::BadName: return "Invalid name";
    case Err::Inside: return "Cannot go inside itself";
    case Err::TooDeep: return "Folders nested too deep";
    case Err::Io: return "Card error";
  }
  return "Error";
}

bool is_system(const char* p) {
  return p && strncmp(p, "/data", 5) == 0 && (p[5] == 0 || p[5] == '/');
}

bool name_ok(const char* n) {
  if (!n || !n[0]) return false;
  const size_t len = strlen(n);
  if (len > 255) return false;
  if ((len == 1 && n[0] == '.') || (len == 2 && n[0] == '.' && n[1] == '.')) return false;
  if (n[0] == ' ' || n[len - 1] == ' ' || n[len - 1] == '.') return false;
  for (size_t i = 0; i < len; i++) {
    const unsigned char c = (unsigned char)n[i];
    if (c < 0x20 || c == 0x7F || strchr("/\\:*?\"<>|", c)) return false;
  }
  return true;
}

bool join(const char* dir, const char* name, char* out, size_t cap) {
  if (!dir || !name || !out || !name_ok(name)) return false;
  const size_t dl = strlen(dir), nl = strlen(name);
  const bool root = dl == 1 && dir[0] == '/';
  const size_t need = (root ? 0 : dl) + 1 + nl + 1;
  if (need > cap) return false;
  size_t o = 0;
  if (!root) {
    memcpy(out, dir, dl);
    o = dl;
  }
  out[o++] = '/';
  memcpy(out + o, name, nl + 1);
  return true;
}

Err tally(const char* path, Tally& t) {
  t = Tally();
  if (!path || !sys::fsutil::path_ok(path)) return Err::BadPath;
  Err e;
  if (!hal::fs::exists(path)) return Err::NotFound;
  if (!is_dir(path)) {
    t.files = 1;
    return Err::Ok;
  }
  std::string p = path;
  e = tally_rec(p, 0, t);
  if (e != Err::Ok) return e;
  // sizes: one listing per folder again (the entry sizes are only in the listing); walk folders breadth-first
  std::vector<std::string> todo;
  todo.push_back(path);
  while (!todo.empty()) {
    std::string d = todo.back();
    todo.pop_back();
    sys::watchdog::feed();
    e = tally_sized(d, 0, t);
    if (e != Err::Ok) return e;
    std::vector<Child> kids;
    if (!list_children(d.c_str(), kids)) return Err::Io;
    for (const Child& c : kids)
      if (c.dir) todo.push_back(d + "/" + c.name);
  }
  return Err::Ok;
}

Err remove_path(const char* path, Progress cb, void* ctx) {
  Err e = check_source(path, true);
  if (e != Err::Ok) return e;
  if (strcmp(path, "/data") == 0) return Err::Protected;
  if (!hal::fs::exists(path)) return Err::NotFound;
  Walker w{cb, ctx};
  if (!is_dir(path)) {
    if (!hal::fs::remove(path)) return Err::Io;
    w.tick();
    return Err::Ok;
  }
  std::string p = path;
  if (max_depth(p, 0) > MAX_DEPTH) return Err::TooDeep;  // refuse before deleting anything
  return remove_rec(p, 0, w);
}

Err move_path(const char* from, const char* to) {
  Err e = check_source(from, false);
  if (e != Err::Ok) return e;
  if (!to || !sys::fsutil::path_ok(to) || top_level(to)) return Err::BadPath;
  const size_t fl = strlen(from);
  if (strncmp(to, from, fl) == 0 && (to[fl] == 0 || to[fl] == '/')) return Err::Inside;
  if (!hal::fs::exists(from)) return Err::NotFound;
  if (hal::fs::exists(to)) return Err::Exists;
  std::string parent = to;
  parent.resize(parent.rfind('/'));
  if (!hal::fs::exists(parent.c_str()) || !is_dir(parent.c_str())) return Err::NotFound;
  sys::watchdog::feed();
  return hal::fs::rename(from, to) ? Err::Ok : Err::Io;
}

Err rename_path(const char* path, const char* new_name) {
  Err e = check_source(path, false);
  if (e != Err::Ok) return e;
  if (!name_ok(new_name)) return Err::BadName;
  const char* slash = strrchr(path, '/');
  const char* base = slash + 1;
  if (strcmp(base, new_name) == 0) return hal::fs::exists(path) ? Err::Ok : Err::NotFound;
  std::string to(path, (size_t)(base - path));
  to += new_name;
  return move_path(path, to.c_str());
}

Err make_dir(const char* parent, const char* name) {
  if (!parent || !sys::fsutil::path_ok(parent)) return Err::BadPath;
  if (!name_ok(name)) return Err::BadName;
  std::string p = parent;
  p += '/';
  p += name;
  if (!sys::fsutil::path_ok(p.c_str())) return Err::BadPath;
  if (!hal::fs::exists(parent) || !is_dir(parent)) return Err::NotFound;
  if (hal::fs::exists(p.c_str())) return Err::Exists;
  return hal::fs::mkdirs(p.c_str()) ? Err::Ok : Err::Io;
}

}  // namespace sys::fileops
