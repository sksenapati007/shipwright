// Host kv: {"ns":{"key":"value"}} JSON file (or memory only) with a configurable entry limit, like NVS.
#include <string.h>

#include <map>
#include <string>

#include "hal/host/hooks.h"
#include "hal/host/minijson.h"

namespace {
using Table = std::map<std::string, std::map<std::string, std::string>>;
Table g_tab;
std::string g_file;
int g_limit = 100;  // ponytail: flat entry count, real NVS is page/size based; calibrate in Phase 2 if a test needs it

int count() {
  int n = 0;
  for (auto& ns : g_tab) n += (int)ns.second.size();
  return n;
}
bool valid_name(const char* s) { return s && s[0] && strlen(s) <= 15; }

void load() {
  g_tab.clear();
  if (g_file.empty()) return;
  FILE* f = fopen(g_file.c_str(), "rb");
  if (!f) return;
  std::string text;
  char buf[1024];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
  fclose(f);
  minijson::Value v;
  if (!minijson::parse(text, v) || v.t != minijson::Value::Obj) return;
  for (size_t i = 0; i < v.keys.size(); i++) {
    if (v.a[i].t != minijson::Value::Obj) continue;
    for (size_t j = 0; j < v.a[i].keys.size(); j++)
      if (v.a[i].a[j].t == minijson::Value::Str) g_tab[v.keys[i]][v.a[i].keys[j]] = v.a[i].a[j].s;
  }
}
void save() {
  if (g_file.empty()) return;
  std::string o = "{";
  bool first_ns = true;
  for (auto& ns : g_tab) {
    if (ns.second.empty()) continue;
    o += first_ns ? "\n" : ",\n";
    first_ns = false;
    o += "  " + minijson::quote(ns.first) + ": {";
    bool first = true;
    for (auto& kv : ns.second) {
      o += first ? "\n" : ",\n";
      first = false;
      o += "    " + minijson::quote(kv.first) + ": " + minijson::quote(kv.second);
    }
    o += "\n  }";
  }
  o += "\n}\n";
  FILE* f = fopen(g_file.c_str(), "wb");
  if (!f) return;
  fwrite(o.data(), 1, o.size(), f);
  fclose(f);
}
}  // namespace

namespace hal::host {
void kv_reset() {
  g_tab.clear();
  g_file.clear();
  g_limit = 100;
}
void kv_set_file(const char* path) {
  g_file = path ? path : "";
  load();
}
void kv_set_limit(int entries) { g_limit = entries; }
void kv_reload() { load(); }
}  // namespace hal::host

namespace hal::kv {
bool get(const char* ns, const char* key, char* out, size_t cap) {
  if (!valid_name(ns) || !valid_name(key) || !out || cap == 0) return false;
  auto a = g_tab.find(ns);
  if (a == g_tab.end()) return false;
  auto b = a->second.find(key);
  if (b == a->second.end() || b->second.size() + 1 > cap) return false;
  memcpy(out, b->second.c_str(), b->second.size() + 1);
  return true;
}
bool set(const char* ns, const char* key, const char* val) {
  if (!valid_name(ns) || !valid_name(key) || !val || strlen(val) > 4000) return false;
  auto& slot = g_tab[ns];
  bool exists = slot.find(key) != slot.end();
  if (!exists && count() >= g_limit) {
    if (slot.empty()) g_tab.erase(ns);
    return false;
  }
  slot[key] = val;
  save();
  return true;
}
bool del(const char* ns, const char* key) {
  if (!valid_name(ns) || !valid_name(key)) return false;
  auto a = g_tab.find(ns);
  if (a == g_tab.end() || a->second.erase(key) == 0) return false;
  save();
  return true;
}
int keys(const char* ns, char out[][16], int max) {
  if (!valid_name(ns) || !out) return 0;
  auto a = g_tab.find(ns);
  if (a == g_tab.end()) return 0;
  int n = 0;
  for (auto& kv : a->second) {
    if (n >= max) break;
    memcpy(out[n], kv.first.c_str(), kv.first.size() + 1);
    n++;
  }
  return n;
}
int free_entries() { return g_limit - count(); }
}  // namespace hal::kv
