// Drydock ship linter (plan 3.4, Phase 4 task 4D). Host only; compiled into the `sim` binary with the real
// firmware engine (lua::api), so a ship is judged by the code that will run it on the device.
//
// Stages: static checks (D001 header, D002 compile and render, D003 removed globals), then seeded fuzz passes
// through the real engine: keys and pulses with render after each (D010), the same against canned fetch fixtures
// (D011), saved-state kill and restore (D030), and checks run on the way (D020-D022, D031, D040, D041, D050-D052).
// Every fuzz failure prints the seed and the key trail that reproduces it (`drydock run --seed S --keys TRAIL`).
//
// Key trail tokens: up down left right ok (a key press), wait:MS (virtual time passes and a pulse fires),
// back (leave the ship: ship.dock() runs, then the ship is entered again).
#include <climits>  // first: Phase 0 finding for files that include Lua headers

#include "hal/host/lint.h"

#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include "budget.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "lua/api.h"
#include "lua/vm.h"
#include "sys/fsutil.h"
#include "sys/secrets.h"
#include "ui/dl.h"

namespace drydock {
namespace {

constexpr int64_t FIXED_TIME = 1767268800;  // 2026-01-01 12:00:00 UTC, the lint clock origin
constexpr uint32_t PEAK_WARN = 262144;
constexpr int CONTENT_W = gfx::W - 32;  // ui/dl_render.cpp MARGIN * 2

// ---------------------------------------------------------------- findings

struct Finding {
  std::string rule, level, msg;
  int line = 0;
  bool trail = false;
  uint64_t seed = 0;
  std::string keys;
  std::string note;  // extra context printed under the finding (fixture mode)
};

struct Lint {
  std::string file;       // path as given by the user (used in messages)
  std::string src;
  std::string accounts;  // the @accounts header value: linked connections are seeded for the fetch passes
  std::string card_path;  // "/ships/<name>.lua" inside the temp card
  std::string tmp, sd, fx_dir, ship_dir;
  uint64_t seed = 1;
  int frames = 4000;
  std::vector<Finding> findings;
  std::set<std::string> have;  // one finding per rule
  std::set<std::string> pictures;
  bool had_error = false;
};

Lint g;

bool has_rule(const char* rule) { return g.have.count(rule) != 0; }

void add(const char* rule, const char* level, std::string msg, int line = 0) {
  if (has_rule(rule)) return;
  Finding f;
  f.rule = rule;
  f.level = level;
  f.msg = std::move(msg);
  f.line = line;
  g.findings.push_back(f);
  g.have.insert(rule);
  if (!strcmp(level, "error")) g.had_error = true;
}

void add_trail(const char* rule, const char* level, std::string msg, const std::string& keys, const char* note) {
  if (has_rule(rule)) return;
  add(rule, level, std::move(msg));
  Finding& f = g.findings.back();
  f.trail = true;
  f.seed = g.seed;
  f.keys = keys;
  if (note) f.note = note;
}

// Replace the temp card path with the user's path in engine messages.
std::string pretty(const char* m) {
  std::string s = m ? m : "";
  size_t at;
  size_t from = 0;
  while ((at = s.find(g.card_path, from)) != std::string::npos) {
    s.replace(at, g.card_path.size(), g.file);
    from = at + g.file.size();
  }
  return s;
}

int line_of(const std::string& msg) {  // "file:LINE: text" -> LINE
  size_t at = msg.find(':');
  while (at != std::string::npos) {
    size_t e = at + 1;
    while (e < msg.size() && msg[e] >= '0' && msg[e] <= '9') e++;
    if (e > at + 1 && e < msg.size() && msg[e] == ':') return atoi(msg.c_str() + at + 1);
    at = msg.find(':', at + 1);
  }
  return 0;
}

// ---------------------------------------------------------------- files

bool read_all(const char* path, std::string& out) {
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  fclose(f);
  return true;
}

bool write_all(const std::string& path, const std::string& data) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
  fclose(f);
  return ok;
}

int rm_cb(const char* p, const struct stat*, int, struct FTW*) { return remove(p); }
void rm_rf(const std::string& p) {
  if (!p.empty()) nftw(p.c_str(), rm_cb, 16, FTW_DEPTH | FTW_PHYS);
}

bool is_dir(const std::string& p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
bool is_file(const std::string& p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// ---------------------------------------------------------------- D001 header

bool utf8_valid(const std::string& s, int* bad_line) {
  int line = 1;
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = (unsigned char)s[i];
    if (c == '\n') line++;
    size_t n = 0;
    uint32_t cp = 0;
    if (c < 0x80) {
      i++;
      continue;
    } else if ((c & 0xE0) == 0xC0) {
      n = 1;
      cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
      n = 2;
      cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
      n = 3;
      cp = c & 0x07;
    } else {
      *bad_line = line;
      return false;
    }
    if (i + n >= s.size()) {
      *bad_line = line;
      return false;
    }
    for (size_t k = 1; k <= n; k++) {
      const unsigned char d = (unsigned char)s[i + k];
      if ((d & 0xC0) != 0x80) {
        *bad_line = line;
        return false;
      }
      cp = (cp << 6) | (d & 0x3F);
    }
    const bool overlong = (n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000);
    if (overlong || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
      *bad_line = line;
      return false;
    }
    i += n + 1;
  }
  return true;
}

size_t utf8_count(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s)
    if ((c & 0xC0) != 0x80) n++;
  return n;
}

std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) a++;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) b--;
  return s.substr(a, b - a);
}

struct Header {
  bool has_ship = false, has_api = false;
  std::string ship, api, icon, accounts;
};

Header parse_header(const std::string& src) {
  Header h;
  size_t pos = 0;
  if (src.compare(0, 3, "\xEF\xBB\xBF") == 0) pos = 3;
  for (int ln = 0; ln < budget::SHIP_HEADER_LINES && pos < src.size(); ln++) {
    size_t nl = src.find('\n', pos);
    std::string line = src.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    pos = nl == std::string::npos ? src.size() : nl + 1;
    line = trim(line);
    if (line.compare(0, 2, "--") != 0) continue;
    line = trim(line.substr(2));
    if (line.empty() || line[0] != '@') continue;
    size_t e = 1;
    while (e < line.size() && line[e] != ' ' && line[e] != '\t') e++;
    const std::string key = line.substr(1, e - 1);
    const std::string val = trim(line.substr(e));
    if (key == "ship") {
      h.has_ship = true;
      h.ship = val;
    } else if (key == "api") {
      h.has_api = true;
      h.api = val;
    } else if (key == "icon") {
      h.icon = val;
    } else if (key == "accounts") {
      h.accounts = val;
    }
  }
  return h;
}

// Names of built-in launcher glyphs; any other @icon is an art file /ships/art/<icon>.sbm.
// ponytail: fixed list until the launcher (4F) defines its glyph set, then read it from there.
const char* const BUILTIN_GLYPHS[] = {"snake",  "blackjack", "book",     "clock", "calendar", "weather", "cloud",
                                      "game",   "list",      "settings", "wifi",  "note",     "counter", "hello",
                                      "bench",  "star",      "heart",    "book", "library", "gamepad", "globe", "calendar", "chat", "message", "inbox", "bell", "github", "code", "chart", "clock", "cloud", "sun", "moon", "cloud-sun", "rain", "snow", "fog", "thunder", "mail", "gmail", "folder", "drive", "wifi", "usb", "settings", "gear", "download", "upload", "transfer", "anchor", "ship", "flag", "pin", "chevron-right", "heart", "info", "battery", nullptr};

void check_header(const Header& h) {
  std::string msg;
  auto note = [&](const std::string& m) {
    if (!msg.empty()) msg += "; ";
    msg += m;
  };
  if (g.src.size() > budget::LUA_SOURCE_MAX)
    note("file is " + std::to_string(g.src.size()) + " bytes (limit " + std::to_string(budget::LUA_SOURCE_MAX) + ")");
  if (g.src.compare(0, 3, "\xEF\xBB\xBF") == 0)
    note("file starts with a UTF-8 byte order mark, which the Lua loader on the device rejects; save without BOM");
  int bad = 0;
  if (!utf8_valid(g.src, &bad)) note("invalid UTF-8 at line " + std::to_string(bad));
  if (!h.has_ship || h.ship.empty()) {
    note("missing '-- @ship <name>' in the first 10 lines");
  } else if (utf8_count(h.ship) > budget::SHIP_NAME_MAX) {
    note("@ship name is " + std::to_string(utf8_count(h.ship)) + " characters (limit " +
         std::to_string(budget::SHIP_NAME_MAX) + ")");
  }
  if (!h.has_api) note("missing '-- @api 1' in the first 10 lines");
  else if (h.api != "1") note("@api is '" + h.api + "' (this firmware speaks api 1)");
  if (!msg.empty()) add("D001", "error", msg, 1);
}

// ---------------------------------------------------------------- D003 removed globals

// Blanks comments and string literals (newlines kept) so the scan sees code only.
std::string mask_code(const std::string& s) {
  std::string o = s;
  const size_t n = s.size();
  size_t i = 0;
  auto long_open = [&](size_t at, size_t* lvl) {
    if (s[at] != '[') return false;
    size_t k = at + 1, l = 0;
    while (k < n && s[k] == '=') k++, l++;
    if (k < n && s[k] == '[') {
      *lvl = l;
      return true;
    }
    return false;
  };
  auto blank = [&](size_t a, size_t b) {
    for (size_t k = a; k < b && k < n; k++)
      if (o[k] != '\n') o[k] = ' ';
  };
  auto skip_long = [&](size_t at, size_t lvl) {  // at = first '[' ; returns index after the closer
    const std::string close = "]" + std::string(lvl, '=') + "]";
    size_t e = s.find(close, at + lvl + 2);
    return e == std::string::npos ? n : e + close.size();
  };
  while (i < n) {
    const char c = s[i];
    if (c == '-' && i + 1 < n && s[i + 1] == '-') {
      size_t lvl;
      if (i + 2 < n && long_open(i + 2, &lvl)) {
        size_t e = skip_long(i + 2, lvl);
        blank(i, e);
        i = e;
      } else {
        size_t e = s.find('\n', i);
        if (e == std::string::npos) e = n;
        blank(i, e);
        i = e;
      }
    } else if (c == '"' || c == '\'') {
      size_t k = i + 1;
      while (k < n && s[k] != c && s[k] != '\n') k += (s[k] == '\\' && k + 1 < n) ? 2 : 1;
      blank(i + 1, k);
      i = k < n ? k + 1 : n;
    } else if (c == '[') {
      size_t lvl;
      if (long_open(i, &lvl)) {
        size_t e = skip_long(i, lvl);
        blank(i, e);
        i = e;
      } else {
        i++;
      }
    } else {
      i++;
    }
  }
  return o;
}

bool ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool ident_char(char c) { return ident_start(c) || (c >= '0' && c <= '9'); }

void check_removed_globals() {
  const std::string m = mask_code(g.src);
  static const char* const LIBS[] = {"io", "os", "debug", "coroutine", "package", nullptr};
  static const char* const FUNCS[] = {"require", "load", "dofile", "loadfile", "collectgarbage", nullptr};
  struct Tok {
    std::string name;
    size_t at;
    int line;
  };
  std::vector<Tok> toks;
  int line = 1;
  for (size_t i = 0; i < m.size();) {
    if (m[i] == '\n') {
      line++;
      i++;
    } else if (ident_start(m[i])) {
      size_t e = i;
      while (e < m.size() && ident_char(m[e])) e++;
      toks.push_back({m.substr(i, e - i), i, line});
      i = e;
    } else {
      i++;
    }
  }
  auto prev_sig = [&](size_t at) {  // previous non-space character before `at`
    while (at > 0) {
      at--;
      if (m[at] != ' ' && m[at] != '\t' && m[at] != '\r' && m[at] != '\n') return m[at];
    }
    return '\0';
  };
  auto next_sig = [&](size_t at, size_t* where) {
    while (at < m.size() && (m[at] == ' ' || m[at] == '\t' || m[at] == '\r' || m[at] == '\n')) at++;
    *where = at;
    return at < m.size() ? m[at] : '\0';
  };
  // Names the ship declares itself (local x / function x) are its own, not the removed global.
  std::set<std::string> own;
  for (size_t k = 0; k + 1 < toks.size(); k++)
    if (toks[k].name == "local" || toks[k].name == "function") own.insert(toks[k + 1].name);

  std::string msg;
  int first_line = 0;
  std::set<std::string> seen;
  for (size_t k = 0; k < toks.size(); k++) {
    const Tok& t = toks[k];
    const char p = prev_sig(t.at);
    if (p == ':' || (p == '.' && !(t.at >= 2 && m[t.at - 2] == '.'))) continue;  // a field or method, not a global
    size_t after;
    const char n = next_sig(t.at + t.name.size(), &after);
    bool bad = false;
    for (int j = 0; LIBS[j]; j++)
      if (t.name == LIBS[j] && n == '.' && !own.count(t.name)) bad = true;
    for (int j = 0; FUNCS[j]; j++) {
      if (t.name != FUNCS[j] || own.count(t.name)) continue;
      const bool key = n == '=' && after + 1 < m.size() && m[after + 1] != '=' && (p == '{' || p == ',');
      if (!key) bad = true;
    }
    if (!bad) continue;
    const std::string label = t.name + (n == '.' ? "." : "");
    if (!seen.insert(label).second) continue;
    if (!msg.empty()) msg += "; ";
    msg += "'" + label + "' (line " + std::to_string(t.line) + ")";
    if (!first_line) first_line = t.line;
  }
  if (!msg.empty()) add("D003", "error", "uses removed globals: " + msg + "; ships run in a sandbox without them", first_line);
}

// ---------------------------------------------------------------- the card and the engine

void sink_discard(void*, const char*, size_t) {}

struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {
    if (!s) s = 1;
  }
  uint32_t next() {
    s ^= s >> 12;
    s ^= s << 25;
    s ^= s >> 27;
    return (uint32_t)((s * 0x2545F4914F6CDD1Dull) >> 32);
  }
};

// Wrapped ship.save / stash / every / fetch / random: count calls, catch calls from render, catch a failing save.
enum Svc { S_SAVE, S_STASH, S_EVERY, S_FETCH, S_RANDOM, S_N };
const char* const SVC_NAME[S_N] = {"save", "stash", "every", "fetch", "random"};
int g_calls[S_N];
bool g_in_render = false;
bool g_render_hit[S_N];
std::string g_save_fail;
bool g_save_failed = false;

int wrapped(lua_State* L) {
  const int idx = (int)lua_tointeger(L, lua_upvalueindex(2));
  g_calls[idx]++;
  if (g_in_render) g_render_hit[idx] = true;
  const int n = lua_gettop(L);
  lua_pushvalue(L, lua_upvalueindex(1));
  lua_insert(L, 1);
  lua_call(L, n, LUA_MULTRET);
  if (idx == S_SAVE && lua_gettop(L) >= 1 && lua_isboolean(L, 1) && !lua_toboolean(L, 1) && !g_save_failed) {
    g_save_failed = true;
    g_save_fail = lua_gettop(L) >= 2 && lua_isstring(L, 2) ? lua_tostring(L, 2) : "save refused";
  }
  return lua_gettop(L);
}

// Pushes globals[name] without running metamethods (ship-controlled tables must not execute outside the budget).
void raw_global(lua_State* L, const char* name) {
  lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
  lua_pushstring(L, name);
  lua_rawget(L, -2);
  lua_remove(L, -2);
}

void install_wrappers(lua_State* L) {
  raw_global(L, "ship");
  if (lua_istable(L, -1)) {
    for (int i = 0; i < S_N; i++) {
      lua_pushstring(L, SVC_NAME[i]);
      lua_rawget(L, -2);
      if (lua_isfunction(L, -1)) {
        lua_pushinteger(L, i);
        lua_pushcclosure(L, wrapped, 2);
        lua_pushstring(L, SVC_NAME[i]);
        lua_insert(L, -2);
        lua_rawset(L, -3);
      } else {
        lua_pop(L, 1);
      }
    }
  }
  lua_pop(L, 1);
}


bool fn_global(lua_State* L, const char* tbl, const char* name) {
  bool ok = false;
  raw_global(L, tbl);
  if (lua_istable(L, -1)) {
    lua_pushstring(L, name);
    lua_rawget(L, -2);
    ok = lua_isfunction(L, -1);
    lua_pop(L, 1);
  }
  lua_pop(L, 1);
  return ok;
}

bool setup_card() {
  char tmpl[512];
  const char* base = getenv("TMPDIR");
  snprintf(tmpl, sizeof tmpl, "%s/drydock-lint.XXXXXX", base && *base ? base : "/tmp");
  if (!mkdtemp(tmpl)) return false;
  g.tmp = tmpl;
  g.sd = g.tmp + "/sd";
  g.fx_dir = g.tmp + "/fx";
  mkdir(g.sd.c_str(), 0755);
  mkdir(g.fx_dir.c_str(), 0755);
  mkdir((g.sd + "/ships").c_str(), 0755);
  // Card file name: the ship's basename, cleaned.
  std::string base_name = g.file;
  size_t sl = base_name.rfind('/');
  if (sl != std::string::npos) base_name = base_name.substr(sl + 1);
  if (base_name.size() > 4 && base_name.compare(base_name.size() - 4, 4, ".lua") == 0) base_name.resize(base_name.size() - 4);
  for (char& c : base_name)
    if (!(ident_char(c) || c == '-')) c = '_';
  if (base_name.empty()) base_name = "ship";
  if (base_name.size() > 40) base_name.resize(40);
  g.card_path = "/ships/" + base_name + ".lua";
  if (!write_all(g.sd + g.card_path, g.src)) return false;
  // Art next to the ship, read-only for the run.
  std::string dir = sl == std::string::npos ? "." : g.file.substr(0, sl ? sl : 1);
  char real[PATH_MAX];
  g.ship_dir = realpath(dir.c_str(), real) ? real : dir;
  if (is_dir(g.ship_dir + "/art")) {
    if (symlink((g.ship_dir + "/art").c_str(), (g.sd + "/ships/art").c_str()) != 0) { /* art simply absent */ }
  }
  return true;
}

std::string json64k() {
  std::string s = "{\"items\":[";
  int i = 0;
  while (s.size() < 65536 - 120) {
    char b[160];
    snprintf(b, sizeof b, "%s{\"id\":%d,\"name\":\"item %d\",\"value\":%d.5,\"tags\":[\"alpha\",\"beta\"],\"ok\":true}", i ? "," : "",
             i, i, i % 1000);
    s += b;
    i++;
  }
  s += "],\"total\":" + std::to_string(i) + "}";
  return s;
}

enum class Fx { None, Json, Http500 };

// URLs spelled out in the source get a canned response; anything else stays offline.
std::vector<std::string> source_urls() {
  std::vector<std::string> urls;
  for (size_t i = 0; i + 7 < g.src.size();) {
    const bool http = g.src.compare(i, 7, "http://") == 0;
    const bool https = g.src.compare(i, 8, "https://") == 0;
    if (!http && !https) {
      i++;
      continue;
    }
    size_t e = i;
    while (e < g.src.size()) {
      const char c = g.src[e];
      if (c == '"' || c == '\'' || c == '\\' || c == ')' || c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ']') break;
      e++;
    }
    std::string u = g.src.substr(i, e - i);
    if (std::find(urls.begin(), urls.end(), u) == urls.end()) urls.push_back(u);
    i = e;
  }
  return urls;
}

// Link every @accounts entry with a fake token whose host list covers the hosts the source names, so ship.account()
// is true and ship.fetch{account=} reaches the canned fixtures. The token is a dummy and never leaves the process.
void seed_accounts() {
  if (g.accounts.empty()) return;
  std::vector<std::string> hosts;
  for (const std::string& u : source_urls()) {
    size_t b = u.find("://") + 3;
    size_t e = u.find_first_of("/?#", b);
    std::string h = u.substr(b, e == std::string::npos ? std::string::npos : e - b);
    if (h.size() >= 40) continue;
    if (std::find(hosts.begin(), hosts.end(), h) == hosts.end() && hosts.size() < 6) hosts.push_back(h);
  }
  if (hosts.empty()) return;
  std::string hs = "[";
  for (size_t i = 0; i < hosts.size(); i++) hs += (i ? ",\"" : "\"") + hosts[i] + "\"";
  hs += "]";
  size_t i = 0;
  while (i < g.accounts.size()) {
    size_t e = g.accounts.find_first_of(", \t", i);
    if (e == std::string::npos) e = g.accounts.size();
    std::string n = g.accounts.substr(i, e - i);
    i = e + 1;
    if (n.empty()) continue;
    if (n.compare(0, 5, "acct.") != 0) n = "acct." + n;
    const std::string val = "{\"label\":\"lint\",\"hosts\":" + hs +
                            ",\"header\":\"Authorization\",\"prefix\":\"Bearer \",\"token\":\"lint-token\",\"added\":1}";
    sys::secrets::acct_set(n.c_str(), val.c_str());
  }
}

bool write_fixtures(Fx fx) {
  if (fx == Fx::None) return true;
  seed_accounts();
  const std::string name = fx == Fx::Json ? "fx_json.json" : "fx_500.json";
  write_all(g.fx_dir + "/big.json", json64k());
  write_all(g.fx_dir + "/err.json", "{\"error\":\"server error\"}");
  std::string js = "{";
  bool first = true;
  for (const std::string& u : source_urls()) {
    if (!first) js += ",";
    first = false;
    js += "\"" + u + "\":{\"status\":" + (fx == Fx::Json ? "200,\"file\":\"big.json\"" : "500,\"file\":\"err.json\"") + "}";
  }
  js += "}";
  if (!write_all(g.fx_dir + "/" + name, js)) return false;
  return hal::host::net_load_fixtures((g.fx_dir + "/" + name).c_str());
}

// ---------------------------------------------------------------- the fuzz engine

namespace api = lua::api;

struct Pass {
  const char* name;
  const char* rule;      // rule id for a generic failure in this pass
  Fx fx;
  int steps;
  bool purity;           // D040 double render, D050 bursts
  bool restart_on_save;  // D030
  double heap_limit;     // D020 fraction of the Lua heap
};

std::string ser_dl(const ui::DisplayList& dl) {
  std::string o;
  char b[96];
  for (size_t i = 0; i < dl.count(); i++) {
    const ui::Entry& e = dl.at(i);
    snprintf(b, sizeof b, "%d,%d,%d,%d|", (int)e.op, (int)e.flags, (int)e.a, (int)e.b);
    o += b;
    const uint16_t ss[3] = {e.s0, e.s1, e.s2};
    for (int k = 0; k < 3; k++) {
      const char* s = dl.str(ss[k]);
      o += s ? s : "\x01";
      o += '\x02';
    }
    o += '\n';
  }
  return o;
}

struct Runner {
  Pass p;
  ui::DisplayList dl;
  Rng rng;
  std::vector<std::string> trail;
  size_t peak = 0;
  std::set<std::string> seen_text;
  gfx::Target* target = nullptr;
  bool failed = false;
  bool saw_save = false;
  int pulses = 0;
  int inexact = 0;  // ship restarts the trail cannot replay
  std::string last;  // serialised list of the last settled frame

  explicit Runner(const Pass& pp) : p(pp), rng(g.seed) {}

  std::string keys() const {
    std::string s;
    for (size_t i = 0; i < trail.size(); i++) {
      if (i) s += ',';
      s += trail[i];
    }
    return s;
  }

  std::string note_text() const {
    std::string n = fx_note() ? fx_note() : "";
    if (inexact) {
      if (!n.empty()) n += "; ";
      n += "the run restarted the ship " + std::to_string(inexact) +
           " time(s) (ship.exit or the save/kill check); drydock run does not restart the ship, so replay is approximate";
    }
    return n;
  }

  const char* fx_note() const {
    return p.fx == Fx::Json ? "fetch fixtures: every URL in the source answers HTTP 200 with a 64 KB JSON document"
         : p.fx == Fx::Http500 ? "fetch fixtures: every URL in the source answers HTTP 500"
                               : nullptr;
  }

  void fail(const char* rule, const std::string& msg) {
    add_trail(rule, "error", msg, keys(), note_text().c_str());
    failed = true;
  }

  // After a callback: account heap and instructions, classify an error.
  bool after(const char* ctx, bool ok) {
    lua::vm::Vm& vm = api::vm();
    if (vm.L) {
      peak = std::max(peak, vm.peak);
      if ((double)peak > p.heap_limit * (double)budget::LUA_HEAP && !has_rule("D020")) {
        char b[200];
        snprintf(b, sizeof b, "peak Lua heap %u bytes is %.0f%% of the %u byte cap (limit %.0f%%%s)", (unsigned)peak,
                 100.0 * (double)peak / (double)budget::LUA_HEAP, (unsigned)budget::LUA_HEAP, p.heap_limit * 100.0,
                 p.fx == Fx::None ? "" : ", fetch run");
        add_trail("D020", "error", b, keys(), note_text().c_str());
        failed = true;
      }
      if (vm.instr_budget) {
        const double frac = (double)(vm.instr_budget - vm.instr_left) / (double)vm.instr_budget;
        if (frac > 0.5 && !has_rule("D022")) {
          char b[200];
          snprintf(b, sizeof b, "%s used %.0f%% of the instruction budget (%u of %u instructions)", ctx, frac * 100.0,
                   (unsigned)(vm.instr_budget - vm.instr_left), (unsigned)vm.instr_budget);
          add("D022", "warn", b);
        }
      }
    }
    if (ok && !api::failed()) return true;
    const std::string m = pretty(api::error());
    const bool fetch_in = m.find("ship.fetch cannot run") != std::string::npos;
    const bool link_in = m.find("ship.link only works") != std::string::npos;
    if (!strcmp(ctx, "launch") && (fetch_in || link_in))
      fail("D041", std::string(fetch_in ? "ship.fetch" : "ship.link") + " called from launch: " + m);
    else if (!strcmp(ctx, "render") && fetch_in)
      fail("D040", "render calls ship.fetch: " + m);
    else
      fail(p.rule, std::string("error in ") + ctx + ": " + m);
    return false;
  }

  bool open_ship() {
    memset(g_calls, 0, sizeof g_calls);
    memset(g_render_hit, 0, sizeof g_render_hit);
    api::set_seed((int64_t)(g.seed & 0x7FFFFFFF));
    const bool ok = api::open(g.card_path.c_str());
    if (api::active()) {
      install_wrappers(api::vm().L);
    }
    return after("launch", ok);
  }

  void harvest() {
    for (size_t i = 0; i < dl.count(); i++) {
      const ui::Entry& e = dl.at(i);
      if (e.op == ui::Op::Picture && dl.str(e.s0)) g.pictures.insert(dl.str(e.s0));
      if ((e.op == ui::Op::Item || e.op == ui::Op::Heading) && dl.str(e.s0)) {
        const char* s = dl.str(e.s0);
        if (!seen_text.insert(std::string(e.op == ui::Op::Item ? "i" : "h") + s).second) continue;
        const bool item = e.op == ui::Op::Item;
        const int w = target->text_width(s, item ? gfx::Font::Body : gfx::Font::Bold);
        if (w > CONTENT_W) {
          std::string shown = s;
          if (shown.size() > 40) shown = shown.substr(0, 37) + "...";
          char b[300];
          snprintf(b, sizeof b, "%s \"%s\" is %d px wide; the screen content width is %d px", item ? "item label" : "heading",
                   shown.c_str(), w, CONTENT_W);
          add("D051", "warn", b);
        }
      }
    }
  }

  bool render_once() {
    dl.clear();
    memset(g_render_hit, 0, sizeof g_render_hit);
    g_in_render = true;
    const bool ok = api::render(dl);
    g_in_render = false;
    if (!after("render", ok)) return false;
    if (dl.overflowed()) {
      fail("D010", "display list overflow (more than 256 entries or 32 KB of strings in one frame)");
      return false;
    }
    for (int i = 0; i < S_N; i++)
      if (g_render_hit[i]) {
        fail("D040", std::string("render calls ship.") + SVC_NAME[i] + "; render must be a pure function of ship state");
        return false;
      }
    harvest();
    return true;
  }

  // Render (twice when checking purity); run ship.later functions as the device does once the frame is up.
  bool settle() {
    for (int round = 0; round < 4; round++) {
      if (!render_once()) return false;
      last = ser_dl(dl);
      if (p.purity) {
        const std::string first = last;
        if (!render_once()) return false;
        last = ser_dl(dl);
        if (last != first) {
          fail("D040", "render is not pure: two consecutive renders gave different display lists");
          return false;
        }
      }
      if (!api::has_later()) return true;
      if (!after("later", api::run_later())) return false;
    }
    return true;
  }

  // ship.exit(): the OS would dock and leave; the fuzz docks and enters the ship again to keep going.
  bool reenter() {
    inexact++;
    if (!after("dock", api::dock())) return false;
    api::close();
    if (!open_ship()) return false;
    return settle();
  }

  // The simulator advances virtual time in 10 ms ticks and fires a pulse whenever one is due; so do we.
  bool advance(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 10) {
      hal::host::advance_ms(10);
      if (api::pulse_due(hal::clock::millis())) {
        pulses++;
        if (!after("pulse", api::pulse())) return false;
        if (!settle()) return false;
      }
    }
    return true;
  }

  static const char* key_name(uint32_t r) {
    static const char* const K[] = {"up", "down", "left", "right", "ok"};
    return K[r % 5];
  }

  bool pulse_step() {
    const uint32_t ms = api::every_ms();
    trail.push_back("wait:" + std::to_string(ms));
    return advance((ms + 9) / 10 * 10 + 80);
  }

  // D050: 20 consecutive pulses with identical frames.
  bool burst() {
    std::string ref;
    int fired = 0, same = 0;
    for (int i = 0; i < 60 && fired < 20; i++) {
      if (!api::every_ms()) return true;
      const int before = pulses;
      if (!pulse_step()) return false;
      if (pulses == before) continue;
      if (fired++ == 0) ref = last;
      else if (last == ref) same++;
    }
    if (fired == 20 && same == 19)
      add("D050", "warn",
          "pulse left on: 20 consecutive pulses produced identical frames (ship.every is still " + std::to_string(api::every_ms()) +
              " ms; call ship.every(0) when nothing animates)");
    return true;
  }

  bool restart_check() {
    const std::string before = last;
    inexact++;
    api::close();
    if (!open_ship()) return false;
    if (!settle()) return false;
    if (last != before) {
      size_t i = 0;
      while (i < last.size() && i < before.size() && last[i] == before[i]) i++;
      size_t line = (size_t)std::count(before.begin(), before.begin() + (long)std::min(i, before.size()), '\n') + 1;
      fail("D030", "after ship.save, killing the VM and restarting does not reproduce the frame (first difference at display list entry " +
                       std::to_string(line) + ")");
      return false;
    }
    return true;
  }

  void check_save_failure() {
    if (g_save_failed) {
      add_trail("D031", "error", "ship.save failed: " + g_save_fail, keys(), note_text().c_str());
      g_save_failed = false;
    }
  }

  std::string state_file() {
    std::string s;
    const std::string path = std::string("/data/ships/") + api::ship_id() + "/state.json";
    sys::fsutil::read_file(path.c_str(), s, 1u << 20);
    return s;
  }

  void run() {
    api::close();
    hal::host::reset_all();
    rm_rf(g.sd + "/data");
    hal::host::fs_set_root(g.sd.c_str());
    hal::fs::mount();
    hal::clock::set(FIXED_TIME);
    api::set_log_sink(sink_discard, nullptr);
    if (!write_fixtures(p.fx)) {
      add("D011", "error", "internal: cannot load fetch fixtures");
      failed = true;
      return;
    }
    if (!dl.alloc()) {
      add("D010", "error", "internal: cannot allocate the display list");
      failed = true;
      return;
    }
    gfx::Target t(hal::display::fb());
    target = &t;
    if (open_ship() && settle() && advance(120)) {
      for (int i = 0; i < p.steps && !failed; i++) {
        const uint32_t r = rng.next() % 1000;
        const int saves_before = g_calls[S_SAVE];
        const std::string state_before = p.restart_on_save ? state_file() : std::string();
        bool ok;
        if (api::every_ms() && r < 300) {
          ok = pulse_step();
        } else {
          const char* k = key_name(rng.next());
          trail.push_back(k);
          ok = after("press", api::press(k, false)) && settle();
          if (ok && api::exit_requested()) ok = reenter();
          if (ok) ok = advance(220);
        }
        if (g_calls[S_SAVE]) saw_save = true;
        if (!ok) break;
        check_save_failure();
        if (p.purity && api::every_ms() && i % 400 == 399) {
          if (!burst()) break;
        }
        if (p.restart_on_save && (g_calls[S_SAVE] != saves_before || state_file() != state_before)) {
          if (!restart_check()) break;
        }
      }
      // Leaving the ship: BACK always docks (the trail ends with `back`, which drydock run replays).
      if (!failed && api::active() && !api::failed()) {
        trail.push_back("back");
        after("dock", api::dock());
        check_save_failure();
      }
    }
    if (!state_file().empty()) saw_save = true;
    if (peak > PEAK_WARN) {
      char b[200];
      snprintf(b, sizeof b, "peak Lua heap %u bytes is over %u (unusual for a card app; check for a leak)", (unsigned)peak,
               (unsigned)PEAK_WARN);
      add("D021", "warn", b);
    }
    api::close();
    dl.release();
    target = nullptr;
  }
};

// ---------------------------------------------------------------- output

std::string jesc(const std::string& s) {
  std::string o;
  for (unsigned char c : s) {
    if (c == '"') o += "\\\"";
    else if (c == '\\') o += "\\\\";
    else if (c == '\n') o += "\\n";
    else if (c == '\r') o += "\\r";
    else if (c == '\t') o += "\\t";
    else if (c < 0x20) {
      char b[8];
      snprintf(b, sizeof b, "\\u%04x", c);
      o += b;
    } else o += (char)c;
  }
  return o;
}

int errors_n() {
  int n = 0;
  for (const Finding& f : g.findings) n += f.level == "error";
  return n;
}

void print_json() {
  const int e = errors_n();
  const int w = (int)g.findings.size() - e;
  printf("{\"file\":\"%s\",\"seed\":%llu,\"frames\":%d,\"ok\":%s,\"errors\":%d,\"warnings\":%d,\"findings\":[", jesc(g.file).c_str(),
         (unsigned long long)g.seed, g.frames, e ? "false" : "true", e, w);
  for (size_t i = 0; i < g.findings.size(); i++) {
    const Finding& f = g.findings[i];
    printf("%s{\"rule\":\"%s\",\"level\":\"%s\",\"message\":\"%s\"", i ? "," : "", f.rule.c_str(), f.level.c_str(), jesc(f.msg).c_str());
    if (f.line) printf(",\"line\":%d", f.line);
    if (f.trail) {
      printf(",\"seed\":%llu,\"keys\":\"%s\"", (unsigned long long)f.seed, jesc(f.keys).c_str());
      if (!f.note.empty()) printf(",\"note\":\"%s\"", jesc(f.note).c_str());
    }
    printf("}");
  }
  printf("]}\n");
}

void print_human() {
  for (const Finding& f : g.findings) {
    if (f.line) printf("%s:%d: %s %s: %s\n", g.file.c_str(), f.line, f.rule.c_str(), f.level.c_str(), f.msg.c_str());
    else printf("%s: %s %s: %s\n", g.file.c_str(), f.rule.c_str(), f.level.c_str(), f.msg.c_str());
    if (f.trail) {
      if (!f.note.empty()) printf("  %s\n", f.note.c_str());
      printf("  seed: %llu\n  keys: %s\n", (unsigned long long)f.seed, f.keys.c_str());
      printf("  reproduce: drydock run %s --seed %llu", g.file.c_str(), (unsigned long long)f.seed);
      if (!f.keys.empty()) printf(" --keys \"%s\"", f.keys.c_str());
      printf("\n");
    }
  }
  const int e = errors_n();
  const int w = (int)g.findings.size() - e;
  if (!e && !w) printf("%s: clean\n", g.file.c_str());
  else printf("%s: %d error%s, %d warning%s\n", g.file.c_str(), e, e == 1 ? "" : "s", w, w == 1 ? "" : "s");
}

int usage() {
  fprintf(stderr, "usage: drydock lint SHIP.lua [--json] [--seed N] [--frames N]\n");
  return 2;
}

void prepare_world() {
  hal::host::reset_all();
  hal::host::fs_set_root(g.sd.c_str());
  hal::fs::mount();
  hal::clock::set(FIXED_TIME);
  api::set_log_sink(sink_discard, nullptr);
}

// Compile on a scratch VM (file:line errors), then load through the engine to see that ship.render exists.
void check_compile() {
  prepare_world();
  lua::vm::Vm v;
  if (!lua::vm::open(v)) {
    add("D002", "error", "cannot start the Lua VM: " + std::string(v.err));
    return;
  }
  const bool ok = lua::vm::load_file(v, g.card_path.c_str());
  const std::string err = pretty(v.err);
  lua::vm::close(v);
  if (!ok) {
    add("D002", "error", err, line_of(err));
    return;
  }
  const bool opened = api::open(g.card_path.c_str());
  if (!opened) {
    lua_State* L = api::vm().L;
    if (!L || !fn_global(L, "ship", "render")) add("D002", "error", pretty(api::error()), line_of(pretty(api::error())));
  }
  api::close();
}

void check_art(const Header& h) {
  std::vector<std::string> missing;
  for (const std::string& name : g.pictures)
    if (!is_file(g.ship_dir + "/art/" + name + ".sbm"))
      add("D052", "warn", "ui.picture(\"" + name + "\") needs art/" + name + ".sbm next to the ship, which is missing");
  if (!h.icon.empty()) {
    bool builtin = false;
    for (int i = 0; BUILTIN_GLYPHS[i]; i++) builtin = builtin || h.icon == BUILTIN_GLYPHS[i];
    if (!builtin && !is_file(g.ship_dir + "/art/" + h.icon + ".sbm"))
      add("D052", "warn", "@icon " + h.icon + " needs art/" + h.icon + ".sbm next to the ship, which is missing");
  }
}

}  // namespace

int lint_main(int argc, char** argv) {
  g = Lint();
  const char* path = nullptr;
  bool json = false;
  for (int i = 1; i < argc; i++) {
    const char* a = argv[i];
    if (!strcmp(a, "--json")) json = true;
    else if (!strcmp(a, "--seed") && i + 1 < argc) g.seed = strtoull(argv[++i], nullptr, 10);
    else if (!strcmp(a, "--frames") && i + 1 < argc) {
      g.frames = atoi(argv[++i]);
      if (g.frames < 1) return usage();
    } else if (a[0] != '-' && !path) path = a;
    else return usage();
  }
  if (!path) return usage();
  g.file = path;
  if (!read_all(path, g.src)) {
    fprintf(stderr, "lint: cannot read %s\n", path);
    return 2;
  }
  if (!setup_card()) {
    fprintf(stderr, "lint: cannot create the temporary card\n");
    rm_rf(g.tmp);
    return 2;
  }

  const Header h = parse_header(g.src);
  g.accounts = h.accounts;
  check_header(h);
  check_removed_globals();
  if (g.src.size() <= budget::LUA_SOURCE_MAX) check_compile();

  if (!g.had_error) {
    const bool fetches = g.src.find("fetch") != std::string::npos || !h.accounts.empty();
    bool saw_save = false;
    {
      Runner r(Pass{"keys", "D010", Fx::None, g.frames, true, false, 0.70});
      r.run();
      saw_save = r.saw_save;
    }
    // ponytail: D011 links every @accounts entry with a dummy token whose hosts are the URLs in the source (seed_accounts),
    // so fetch{account=} reaches the fixtures; upgrade path: a per-account host list from the header if ships need one.
    if (fetches && !g.had_error) {
      Runner r(Pass{"fetch-json", "D011", Fx::Json, g.frames, false, false, 0.85});
      r.run();
      saw_save = saw_save || r.saw_save;
    }
    if (fetches && !g.had_error) {
      Runner r(Pass{"fetch-500", "D011", Fx::Http500, g.frames, false, false, 0.85});
      r.run();
      saw_save = saw_save || r.saw_save;
    }
    if (saw_save && !g.had_error) {
      Runner r(Pass{"restore", "D030", Fx::None, g.frames * 15 / 2, false, true, 0.70});
      r.run();
    }
  }
  check_art(h);

  // Stable order: by rule id.
  std::stable_sort(g.findings.begin(), g.findings.end(), [](const Finding& a, const Finding& b) { return a.rule < b.rule; });
  if (json) print_json();
  else print_human();
  fflush(stdout);
  const int rc = errors_n() ? 1 : 0;
  rm_rf(g.tmp);
  return rc;
}

}  // namespace drydock

#ifdef DRYDOCK_LINT_STANDALONE
int main(int argc, char** argv) { return drydock::lint_main(argc, argv); }
#endif
