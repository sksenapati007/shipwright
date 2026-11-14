#include "sys/settings.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include "sys/fsutil.h"

namespace sys::settings {
namespace {

struct Def {
  const char* key;
  int32_t num;
  const char* str;  // non-null: string default
};
// Built-in defaults. disp.fast stays 0 until fast-ink calibration says the panel is sharp.
const Def DEFS[] = {
    {"disp.fast", 0, nullptr},
    {"wifi.stay_on", 1, nullptr},
    {"disp.clean_every", 16, nullptr},
    {"disp.faults", 0, nullptr},
    {"sleep.idle_s", 300, nullptr},
    {"text.size", 1, nullptr},
    {"text.justify", 1, nullptr},
    {"cal.week_start", 0, nullptr},
    {"clock.face", 0, nullptr},
    {"clock.drift_ppm", 0, nullptr},
    {"clock.last_sync", 0, nullptr},
    {"dock_url", 0, ""},
    {"reader.font", 0, "serif"},
    {"reader.spacing", 0, "normal"},
    {"reader.orientation", 0, "portrait"},
    {"clock.24h", 0, nullptr},
    {"display.invert", 0, nullptr},
    {"keys.layout", 0, "default"},
    {"reader.tilt", 0, nullptr},
};

struct Item {
  std::string key, raw;  // raw JSON value text
};
std::vector<Item> g_items;

const Def* def_of(const char* key) {
  for (const Def& d : DEFS)
    if (!strcmp(d.key, key)) return &d;
  return nullptr;
}
Item* find(const char* key) {
  for (Item& it : g_items)
    if (it.key == key) return &it;
  return nullptr;
}
void put(const char* key, const std::string& raw) {
  if (Item* it = find(key)) it->raw = raw;
  else g_items.push_back({key, raw});
}

std::string quote(const char* s) {
  std::string o = "\"";
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') {
      o += '\\';
      o += (char)c;
    } else if (c == '\n') o += "\\n";
    else if (c == '\r') o += "\\r";
    else if (c == '\t') o += "\\t";
    else if (c < 0x20) {
      char b[8];
      snprintf(b, sizeof b, "\\u%04x", c);
      o += b;
    } else o += (char)c;
  }
  return o + "\"";
}

// ---- minimal JSON scanner: top-level object -> (key, raw value) pairs ----
struct Scan {
  const std::string& x;
  size_t i = 0;
  explicit Scan(const std::string& s) : x(s) {}
  void ws() {
    while (i < x.size() && (x[i] == ' ' || x[i] == '\t' || x[i] == '\n' || x[i] == '\r')) i++;
  }
  bool str_end() {  // at opening quote; moves past closing quote
    if (i >= x.size() || x[i] != '"') return false;
    i++;
    while (i < x.size() && x[i] != '"') {
      if (x[i] == '\\') i++;
      i++;
    }
    if (i >= x.size()) return false;
    i++;
    return true;
  }
  bool value_end() {
    ws();
    if (i >= x.size()) return false;
    if (x[i] == '"') return str_end();
    if (x[i] == '{' || x[i] == '[') {
      int depth = 0;
      while (i < x.size()) {
        char c = x[i];
        if (c == '"') {
          if (!str_end()) return false;
          continue;
        }
        if (c == '{' || c == '[') depth++;
        if (c == '}' || c == ']') depth--;
        i++;
        if (depth == 0) return true;
      }
      return false;
    }
    size_t s = i;
    while (i < x.size() && x[i] != ',' && x[i] != '}' && x[i] != ' ' && x[i] != '\n' && x[i] != '\r' && x[i] != '\t') i++;
    return i > s;
  }
};

std::string unquote(const std::string& raw) {
  std::string o;
  for (size_t i = 1; i + 1 < raw.size(); i++) {
    char c = raw[i];
    if (c != '\\') {
      o += c;
      continue;
    }
    char e = raw[++i];
    if (e == 'n') o += '\n';
    else if (e == 't') o += '\t';
    else if (e == 'r') o += '\r';
    else if (e == 'u' && i + 4 < raw.size()) {
      unsigned v = (unsigned)strtoul(raw.substr(i + 1, 4).c_str(), nullptr, 16);
      if (v < 0x80) o += (char)v;
      else if (v < 0x800) {
        o += (char)(0xC0 | (v >> 6));
        o += (char)(0x80 | (v & 0x3F));
      } else {
        o += (char)(0xE0 | (v >> 12));
        o += (char)(0x80 | ((v >> 6) & 0x3F));
        o += (char)(0x80 | (v & 0x3F));
      }
      i += 4;
    } else o += e;
  }
  return o;
}

bool parse(const std::string& text, std::vector<Item>& out) {
  Scan s(text);
  s.ws();
  if (s.i >= text.size() || text[s.i] != '{') return false;
  s.i++;
  s.ws();
  if (s.i < text.size() && text[s.i] == '}') return true;
  while (true) {
    s.ws();
    size_t ks = s.i;
    if (!s.str_end()) return false;
    std::string key = unquote(text.substr(ks, s.i - ks));
    s.ws();
    if (s.i >= text.size() || text[s.i] != ':') return false;
    s.i++;
    s.ws();
    size_t vs = s.i;
    if (!s.value_end()) return false;
    out.push_back({key, text.substr(vs, s.i - vs)});
    s.ws();
    if (s.i >= text.size()) return false;
    if (text[s.i] == ',') {
      s.i++;
      continue;
    }
    return text[s.i] == '}';
  }
}

}  // namespace

void reset() { g_items.clear(); }

bool load() {
  g_items.clear();
  std::string text;
  if (!fsutil::read_file(PATH, text, 64 * 1024)) return false;
  std::vector<Item> parsed;
  if (!parse(text, parsed)) return false;
  for (const Item& it : parsed) put(it.key.c_str(), it.raw);  // duplicate keys: last wins
  return true;
}

bool save() {
  std::string o = "{\n";
  for (size_t i = 0; i < g_items.size(); i++) {
    o += "  " + quote(g_items[i].key.c_str()) + ": " + g_items[i].raw;
    o += i + 1 < g_items.size() ? ",\n" : "\n";
  }
  o += "}\n";
  return fsutil::write_atomic(PATH, o.data(), o.size());
}

int32_t get_int(const char* key, int32_t def_override) {
  if (const Item* it = find(key)) {
    if (!it->raw.empty() && it->raw[0] != '"' && it->raw[0] != '{' && it->raw[0] != '[') {
      if (it->raw == "true") return 1;
      if (it->raw == "false") return 0;
      char* e = nullptr;
      long v = strtol(it->raw.c_str(), &e, 10);
      if (e != it->raw.c_str()) return (int32_t)v;
    }
  }
  if (def_override != INT32_MIN) return def_override;
  const Def* d = def_of(key);
  return d ? d->num : 0;
}
bool get_bool(const char* key) { return get_int(key) != 0; }

bool get_str(const char* key, char* out, size_t cap) {
  if (!out || !cap) return false;
  const Item* it = find(key);
  std::string v;
  bool stored = false;
  if (it && it->raw.size() >= 2 && it->raw[0] == '"') {
    v = unquote(it->raw);
    stored = true;
  } else if (const Def* d = def_of(key)) {
    if (d->str) v = d->str;
  }
  snprintf(out, cap, "%s", v.c_str());
  return stored;
}

void set_int(const char* key, int32_t v) { put(key, std::to_string(v)); }
void set_bool(const char* key, bool v) { put(key, v ? "true" : "false"); }
void set_str(const char* key, const char* v) { put(key, quote(v ? v : "")); }

bool set_raw(const char* key, const char* json) {
  if (!json) return false;
  std::string t(json);
  Scan s(t);
  if (!s.value_end()) return false;
  s.ws();
  if (s.i != t.size()) return false;
  put(key, t);
  return true;
}
bool get_raw(const char* key, std::string& out) {
  const Item* it = find(key);
  if (!it) return false;
  out = it->raw;
  return true;
}
bool has(const char* key) { return find(key) != nullptr; }

}  // namespace sys::settings
