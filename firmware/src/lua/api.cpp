#include <climits>  // first: Phase 0 finding for files that include Lua headers

#include "lua/api.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <string>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include "budget.h"
#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/kv.h"
#include "hal/net.h"
#include "hal/power.h"
#include "hal/rng_dev.h"
#include "net/jsonfilter.h"
#include "sys/fsutil.h"
#include "sys/log.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "sys/tilt.h"

// Lua errors are longjmps: no C++ object with a destructor may be alive across a call that can raise one (any
// lua_push*/lua_new*/luaL_* that allocates). Each service below does its C++ work in a helper that returns before the
// results are pushed.

namespace lua::api {
// Accounts (plan 3.1, 8B). 0: *hdr = "Name: prefix+token" (the ONLY place the token is copied, never into Lua);
// 1: not linked or the record is unusable; 2: the URL is not https or its host is not on the account's list.
// hdr is zeroed on any failure. Defined after the anonymous namespace; the tests call it directly.
int account_header(const char* account, const char* url, char* hdr, size_t cap);
namespace {

enum class Ctx : uint8_t { Idle, Launch, Render, Press, Pulse, Later, Dock };

constexpr int LATER_MAX = 16;
constexpr int JSON_DEPTH_MAX = 16;
constexpr size_t KEY_MAX = 32;
constexpr size_t ID_MAX = 40;

vm::Vm g_vm;
bool g_open = false;
bool g_failed = false;
char g_err[vm::ERR_CAP] = {0};
char g_id[ID_MAX + 1] = "ship";
Ctx g_ctx = Ctx::Idle;
ui::DisplayList* g_dl = nullptr;
uint32_t g_every = 0, g_every_at = 0;
bool g_exit = false;
Refresh g_refresh = Refresh::None;
bool g_link_pending = false;
char g_link[24] = {0};
int g_later_n = 0;
timeutil::Tz g_tz;
bool (*g_autojoin)() = nullptr;
vm::PrintSink g_sink = nullptr;
void* g_sink_ctx = nullptr;

void default_sink(void*, const char* line, size_t n) { SW_LOG("ship %.*s", (int)n, line); }

lua_State* L_() { return g_vm.L; }

// ---------------------------------------------------------------- ui.*

ui::DisplayList* cur_dl(lua_State* L) {
  if (!g_dl) luaL_error(L, "ui is only valid inside ship.render");
  return g_dl;
}
int ui_fail(lua_State* L, const char* name) {
  return luaL_error(L, "ui.%s: %s", name,
                    g_dl && g_dl->overflowed() ? "display list full (256 entries, 32 KB of text)" : "bad argument");
}

int ui_heading(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  return d->heading(luaL_checkstring(L, 1)) ? 0 : ui_fail(L, "heading");
}
int ui_para(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  return d->para(luaL_checkstring(L, 1)) ? 0 : ui_fail(L, "para");
}
int ui_note(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  return d->note(luaL_checkstring(L, 1)) ? 0 : ui_fail(L, "note");
}
int ui_status(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  return d->status(luaL_checkstring(L, 1)) ? 0 : ui_fail(L, "status");
}
int ui_footer(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  return d->footer(luaL_checkstring(L, 1)) ? 0 : ui_fail(L, "footer");
}
// ui.hints{ back, ok, left, right }: labels for the four bottom key slots, left to right (Back, Ok, Left, Right).
// A slot that is nil or false stays blank. Stored as the frame's footer entry, labels joined by TAB; ship_screen
// splits them again for the chrome hint bar.
int ui_hints(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  luaL_checktype(L, 1, LUA_TTABLE);
  char buf[160];
  size_t n = 0;
  int last = 0;  // highest slot with a label
  for (int i = 1; i <= 4; i++) {
    lua_rawgeti(L, 1, i);
    if (lua_isstring(L, -1)) last = i;
    lua_pop(L, 1);
  }
  for (int i = 1; i <= last; i++) {
    lua_rawgeti(L, 1, i);
    const char* s = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
    for (const char* p = s; *p && n + 2 < sizeof buf; p++) buf[n++] = (*p == '\t' || *p == '\n') ? ' ' : *p;
    lua_pop(L, 1);
    if (i < last && n + 2 < sizeof buf) buf[n++] = '\t';
  }
  if (last < 2) buf[n++] = '\t';  // always >=1 TAB (also for no labels): a TAB-less footer would be read as a legacy centred line
  buf[n] = 0;
  return d->footer(buf) ? 0 : ui_fail(L, "hints");
}
int ui_divider(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  return d->divider() ? 0 : ui_fail(L, "divider");
}
int ui_space(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  const lua_Integer px = luaL_checkinteger(L, 1);
  if (px < 0 || px > (lua_Integer)budget::SPACE_PX_MAX) return luaL_error(L, "ui.space: 0 to %d", (int)budget::SPACE_PX_MAX);
  return d->space((int)px) ? 0 : ui_fail(L, "space");
}
int ui_picture(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  return d->picture(luaL_checkstring(L, 1)) ? 0 : ui_fail(L, "picture");
}
int ui_qr(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  return d->qr(luaL_checkstring(L, 1)) ? 0 : ui_fail(L, "qr");
}
int ui_align(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  static const char* const opts[] = {"left", "center", nullptr};
  const int o = luaL_checkoption(L, 1, nullptr, opts);
  return d->align(o == 0 ? ui::Align::Left : ui::Align::Center) ? 0 : ui_fail(L, "align");
}
int ui_item(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  const char* label = luaL_checkstring(L, 1);
  bool selected = false;
  const char* value = nullptr;
  const char* icon = nullptr;
  if (!lua_isnoneornil(L, 2)) {
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_getfield(L, 2, "selected");
    selected = lua_toboolean(L, -1) != 0;
    lua_getfield(L, 2, "value");
    if (!lua_isnil(L, -1)) value = luaL_checkstring(L, -1);
    lua_getfield(L, 2, "icon");
    if (!lua_isnil(L, -1)) icon = luaL_checkstring(L, -1);
  }
  return d->item(label, selected, value, icon) ? 0 : ui_fail(L, "item");  // the fields stay on the stack until return
}
int ui_grid(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  luaL_checktype(L, 1, LUA_TTABLE);
  lua_getfield(L, 1, "cols");
  const lua_Integer cols = luaL_checkinteger(L, -1);
  lua_getfield(L, 1, "rows");
  const lua_Integer rows = luaL_checkinteger(L, -1);
  lua_getfield(L, 1, "cells");
  size_t len = 0;
  const char* cells = luaL_checklstring(L, -1, &len);
  lua_getfield(L, 1, "banner");
  const char* banner = lua_isnil(L, -1) ? nullptr : luaL_checkstring(L, -1);
  if (cols < 1 || rows < 1 || cols > budget::GRID_MAX_DIM || rows > budget::GRID_MAX_DIM)
    return luaL_error(L, "ui.grid: cols and rows are 1 to %d", budget::GRID_MAX_DIM);
  if (len != (size_t)(cols * rows) || strlen(cells) != len)
    return luaL_error(L, "ui.grid: cells must have exactly cols*rows characters");
  return d->grid((int)cols, (int)rows, cells, banner) ? 0 : ui_fail(L, "grid");
}
int ui_hand(lua_State* L) {
  ui::DisplayList* d = cur_dl(L);
  luaL_checktype(L, 1, LUA_TTABLE);
  lua_getfield(L, 1, "cards");
  luaL_checktype(L, -1, LUA_TTABLE);
  const lua_Integer n = luaL_len(L, -1);
  if (n < 1 || n > 64) return luaL_error(L, "ui.hand: 1 to 64 cards");
  if (!lua_checkstack(L, (int)n + 4)) return luaL_error(L, "ui.hand: too many cards");
  const char* cards[64];
  const int cards_idx = lua_gettop(L);
  for (lua_Integer i = 1; i <= n; i++) {
    lua_rawgeti(L, cards_idx, i);
    if (lua_type(L, -1) != LUA_TSTRING) return luaL_error(L, "ui.hand: cards are strings like \"AS\", \"10H\", \"??\"");
    cards[i - 1] = lua_tostring(L, -1);
  }
  lua_getfield(L, 1, "label");
  const char* label = lua_isnil(L, -1) ? nullptr : luaL_checkstring(L, -1);
  return d->hand(cards, (int)n, label) ? 0 : ui_fail(L, "hand");
}

const luaL_Reg ui_funcs[] = {{"heading", ui_heading}, {"para", ui_para},   {"note", ui_note},     {"item", ui_item},
                             {"divider", ui_divider}, {"space", ui_space}, {"picture", ui_picture}, {"qr", ui_qr},
                             {"align", ui_align},     {"grid", ui_grid},   {"hand", ui_hand},     {"status", ui_status},
                             {"footer", ui_footer},   {"hints", ui_hints},   {nullptr, nullptr}};

// ---------------------------------------------------------------- files and JSON

bool build_path(char* out, size_t cap, const char* fmt, const char* a, const char* b = "") {
  const int n = snprintf(out, cap, fmt, a, b);
  return n > 0 && (size_t)n < cap && sys::fsutil::path_ok(out);
}

// Pushes the file (or its .tmp fallback) as a Lua string. Returns 1 when pushed; 0 when absent or over `max`
// (nothing pushed). The Lua buffer is the only allocation, so a Lua error here leaks nothing.
int push_file(lua_State* L, const char* path, size_t max) {
  char tmp[160];
  const char* use = path;
  hal::fs::File* f = hal::fs::open(use, "r");
  if (!f) {
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return 0;
    use = tmp;
    f = hal::fs::open(use, "r");
  }
  if (!f) return 0;
  const size_t n = hal::fs::size(f);
  hal::fs::close(f);
  if (n > max) return 0;
  luaL_Buffer b;
  char* p = luaL_buffinitsize(L, &b, n);
  f = hal::fs::open(use, "r");
  size_t got = 0;
  if (f) {
    got = hal::fs::read(f, p, n);
    hal::fs::close(f);
  }
  luaL_pushresultsize(&b, got);
  return 1;
}

struct Ser {
  std::string out;
  const char* err = nullptr;
};

bool ser_fail(Ser& s, const char* msg) {
  s.err = msg;
  return false;
}

// Appends with the cap checked first: a ship-sized string never builds a large std::string. Worst case escaping is
// 6 bytes per input byte, so the bound is checked on n alone before any append (n > SAVE_MAX cannot fit anyway).
bool ser_string(Ser& s, const char* p, size_t n) {
  if (n > budget::SAVE_MAX || s.out.size() + n + 2 > budget::SAVE_MAX) return ser_fail(s, "too large (16384 bytes at most)");
  s.out.push_back('"');
  for (size_t i = 0; i < n; i++) {
    const unsigned char c = (unsigned char)p[i];
    if (c == '"' || c == '\\') {
      s.out.push_back('\\');
      s.out.push_back((char)c);
    } else if (c == '\n') {
      s.out += "\\n";
    } else if (c == '\r') {
      s.out += "\\r";
    } else if (c == '\t') {
      s.out += "\\t";
    } else if (c < 0x20) {
      char u[8];
      snprintf(u, sizeof u, "\\u%04x", c);
      s.out += u;
    } else {
      s.out.push_back((char)c);
    }
  }
  s.out.push_back('"');
  if (s.out.size() > budget::SAVE_MAX) return ser_fail(s, "too large (16384 bytes at most)");
  return true;
}

// Serialises the value at absolute index `idx`. No Lua call here allocates (lua_next, rawlen, type tests).
bool ser_value(lua_State* L, int idx, Ser& s, int depth) {
  if (s.out.size() > budget::SAVE_MAX) return ser_fail(s, "too large (16384 bytes at most)");
  switch (lua_type(L, idx)) {
    case LUA_TBOOLEAN: s.out += lua_toboolean(L, idx) ? "true" : "false"; return true;
    case LUA_TNUMBER: {
      char b[48];
      if (lua_isinteger(L, idx)) {
        snprintf(b, sizeof b, "%lld", (long long)lua_tointeger(L, idx));
      } else {
        const double v = lua_tonumber(L, idx);
        if (!std::isfinite(v)) return ser_fail(s, "cannot save NaN or infinity");
        snprintf(b, sizeof b, "%.17g", v);
        if (!strpbrk(b, ".eE")) strcat(b, ".0");  // keep it a float on restore
      }
      s.out += b;
      return true;
    }
    case LUA_TSTRING: {
      size_t n;
      const char* p = lua_tolstring(L, idx, &n);
      return ser_string(s, p, n);
    }
    case LUA_TTABLE: break;
    default: return ser_fail(s, "can only save tables, strings, numbers and booleans");
  }
  if (depth >= JSON_DEPTH_MAX) return ser_fail(s, "tables nested too deeply (or a table contains itself)");
  if (!lua_checkstack(L, 4)) return ser_fail(s, "too deeply nested");
  const lua_Integer len = (lua_Integer)lua_rawlen(L, idx);
  lua_Integer n = 0;
  bool all_str = true, all_seq = true;
  lua_pushnil(L);
  while (lua_next(L, idx)) {
    n++;
    if (lua_type(L, -2) != LUA_TSTRING) all_str = false;
    if (!(lua_isinteger(L, -2) && lua_tointeger(L, -2) >= 1 && lua_tointeger(L, -2) <= len)) all_seq = false;
    lua_pop(L, 1);
  }
  if (n == 0) {
    s.out += "[]";
    return true;
  }
  if (all_seq && n == len) {
    s.out.push_back('[');
    for (lua_Integer i = 1; i <= len; i++) {
      if (i > 1) s.out.push_back(',');
      lua_rawgeti(L, idx, i);
      const bool ok = ser_value(L, lua_gettop(L), s, depth + 1);
      lua_pop(L, 1);
      if (!ok) return false;
    }
    s.out.push_back(']');
    return true;
  }
  if (!all_str) return ser_fail(s, "table keys must be all strings or a plain list");
  s.out.push_back('{');
  bool first = true;
  lua_pushnil(L);
  while (lua_next(L, idx)) {
    if (!first) s.out.push_back(',');
    first = false;
    size_t kn;
    const char* k = lua_tolstring(L, -2, &kn);  // a string key: no conversion, no allocation
    if (!ser_string(s, k, kn)) {
      lua_pop(L, 2);
      return false;
    }
    s.out.push_back(':');
    if (!ser_value(L, lua_gettop(L), s, depth + 1)) {
      lua_pop(L, 2);
      return false;
    }
    lua_pop(L, 1);
  }
  s.out.push_back('}');
  return true;
}

// Returns nullptr on success, else a static message.
const char* save_impl(lua_State* L) {
  Ser s;
  if (!ser_value(L, 1, s, 0)) return s.err;
  if (s.out.size() > budget::SAVE_MAX) return "too large (16384 bytes at most)";
  if (!hal::fs::mounted()) return "no card";
  char path[160];
  if (!build_path(path, sizeof path, "/data/ships/%s/state.json", g_id)) return "bad path";
  return sys::fsutil::write_atomic(path, s.out.data(), s.out.size()) ? nullptr : "write failed";
}

int ship_save(lua_State* L) {
  luaL_checktype(L, 1, LUA_TTABLE);
  const char* err = save_impl(L);
  if (!err) {
    lua_pushboolean(L, 1);
    return 1;
  }
  lua_pushboolean(L, 0);
  lua_pushstring(L, err);
  return 2;
}

// ---- JSON reader: plain C, builds Lua values directly (a Lua error just unwinds; nothing to free)
struct Rd {
  const char* p;
  const char* end;
};

void skip_ws(Rd& r) {
  while (r.p < r.end && (*r.p == ' ' || *r.p == '\t' || *r.p == '\n' || *r.p == '\r')) r.p++;
}

int hex4(const char* p) {
  int v = 0;
  for (int i = 0; i < 4; i++) {
    const char c = p[i];
    v <<= 4;
    if (c >= '0' && c <= '9') v |= c - '0';
    else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
    else return -1;
  }
  return v;
}

void add_utf8(luaL_Buffer* b, unsigned cp) {
  if (cp < 0x80) {
    luaL_addchar(b, (char)cp);
  } else if (cp < 0x800) {
    luaL_addchar(b, (char)(0xC0 | (cp >> 6)));
    luaL_addchar(b, (char)(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    luaL_addchar(b, (char)(0xE0 | (cp >> 12)));
    luaL_addchar(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
    luaL_addchar(b, (char)(0x80 | (cp & 0x3F)));
  } else {
    luaL_addchar(b, (char)(0xF0 | (cp >> 18)));
    luaL_addchar(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
    luaL_addchar(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
    luaL_addchar(b, (char)(0x80 | (cp & 0x3F)));
  }
}

// Parses a JSON string at r.p (on the opening quote) and pushes it. False on malformed input (nothing pushed).
bool parse_string(lua_State* L, Rd& r) {
  r.p++;
  luaL_Buffer b;
  luaL_buffinit(L, &b);
  while (true) {
    if (r.p >= r.end) {
      luaL_pushresult(&b);
      lua_pop(L, 1);
      return false;
    }
    char c = *r.p++;
    if (c == '"') break;
    if (c == '\\') {
      if (r.p >= r.end) {
        luaL_pushresult(&b);
        lua_pop(L, 1);
        return false;
      }
      c = *r.p++;
      switch (c) {
        case 'n': luaL_addchar(&b, '\n'); break;
        case 'r': luaL_addchar(&b, '\r'); break;
        case 't': luaL_addchar(&b, '\t'); break;
        case 'b': luaL_addchar(&b, '\b'); break;
        case 'f': luaL_addchar(&b, '\f'); break;
        case '/': case '"': case '\\': luaL_addchar(&b, c); break;
        case 'u': {
          int cp = r.end - r.p >= 4 ? hex4(r.p) : -1;
          if (cp < 0) {
            luaL_pushresult(&b);
            lua_pop(L, 1);
            return false;
          }
          r.p += 4;
          if (cp >= 0xD800 && cp < 0xDC00 && r.end - r.p >= 6 && r.p[0] == '\\' && r.p[1] == 'u') {
            const int lo = hex4(r.p + 2);
            if (lo >= 0xDC00 && lo < 0xE000) {
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              r.p += 6;
            }
          }
          add_utf8(&b, (unsigned)cp);
          break;
        }
        default:
          luaL_pushresult(&b);
          lua_pop(L, 1);
          return false;
      }
    } else {
      luaL_addchar(&b, c);
    }
  }
  luaL_pushresult(&b);
  return true;
}

bool parse_value(lua_State* L, Rd& r, int depth) {
  skip_ws(r);
  if (r.p >= r.end || depth > JSON_DEPTH_MAX || !lua_checkstack(L, 8)) return false;
  const char c = *r.p;
  if (c == '"') return parse_string(L, r);
  if (c == '{') {
    r.p++;
    lua_newtable(L);
    skip_ws(r);
    if (r.p < r.end && *r.p == '}') {
      r.p++;
      return true;
    }
    while (true) {
      skip_ws(r);
      if (r.p >= r.end || *r.p != '"' || !parse_string(L, r)) return false;
      skip_ws(r);
      if (r.p >= r.end || *r.p++ != ':') return false;
      if (!parse_value(L, r, depth + 1)) return false;
      lua_rawset(L, -3);
      skip_ws(r);
      if (r.p >= r.end) return false;
      if (*r.p == ',') {
        r.p++;
        continue;
      }
      if (*r.p == '}') {
        r.p++;
        return true;
      }
      return false;
    }
  }
  if (c == '[') {
    r.p++;
    lua_newtable(L);
    skip_ws(r);
    if (r.p < r.end && *r.p == ']') {
      r.p++;
      return true;
    }
    lua_Integer i = 1;
    while (true) {
      if (!parse_value(L, r, depth + 1)) return false;
      lua_rawseti(L, -2, i++);
      skip_ws(r);
      if (r.p >= r.end) return false;
      if (*r.p == ',') {
        r.p++;
        continue;
      }
      if (*r.p == ']') {
        r.p++;
        return true;
      }
      return false;
    }
  }
  if (r.end - r.p >= 4 && !strncmp(r.p, "true", 4)) {
    r.p += 4;
    lua_pushboolean(L, 1);
    return true;
  }
  if (r.end - r.p >= 5 && !strncmp(r.p, "false", 5)) {
    r.p += 5;
    lua_pushboolean(L, 0);
    return true;
  }
  if (r.end - r.p >= 4 && !strncmp(r.p, "null", 4)) {
    r.p += 4;
    lua_pushnil(L);
    return true;
  }
  if (c == '-' || (c >= '0' && c <= '9')) {
    char num[40];
    size_t n = 0;
    bool is_int = true;
    while (r.p < r.end && n < sizeof num - 1) {
      const char d = *r.p;
      if (d == '.' || d == 'e' || d == 'E' || d == '+') is_int = is_int && false;
      else if (!(d == '-' || (d >= '0' && d <= '9'))) break;
      num[n++] = d;
      r.p++;
    }
    num[n] = 0;
    if (n == 0) return false;
    if (is_int && n <= 18) lua_pushinteger(L, (lua_Integer)strtoll(num, nullptr, 10));
    else lua_pushnumber(L, strtod(num, nullptr));
    return true;
  }
  return false;
}

int ship_restore(lua_State* L) {
  char path[160];
  if (!hal::fs::mounted() || !build_path(path, sizeof path, "/data/ships/%s/state.json", g_id) ||
      !push_file(L, path, budget::SAVE_MAX)) {
    lua_pushnil(L);
    return 1;
  }
  size_t n;
  const char* s = lua_tolstring(L, -1, &n);  // stays on the stack, so the pointer stays valid
  Rd r{s, s + n};
  const int top = lua_gettop(L);
  if (!parse_value(L, r, 0)) {
    lua_settop(L, top);
    lua_pushnil(L);
    return 1;
  }
  skip_ws(r);
  if (r.p != r.end || lua_type(L, -1) != LUA_TTABLE) {
    lua_settop(L, top);
    lua_pushnil(L);
    return 1;
  }
  return 1;
}

// ---------------------------------------------------------------- stash

struct StashStat {
  const char* key;
  int count = 0;
  size_t total = 0;
  size_t own = 0;
  bool own_exists = false;
};
bool stash_stat_cb(void* ctx, const hal::fs::Ent& e) {
  StashStat* s = static_cast<StashStat*>(ctx);
  const size_t n = strlen(e.name);
  if (e.dir || (n > 4 && !strcmp(e.name + n - 4, ".tmp"))) return true;
  s->count++;
  s->total += e.size;
  if (!strcmp(e.name, s->key)) {
    s->own = e.size;
    s->own_exists = true;
  }
  return true;
}

bool key_ok(const char* k, size_t n) {
  if (n < 1 || n > KEY_MAX) return false;
  for (size_t i = 0; i < n; i++) {
    const char c = k[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
  }
  return true;
}

const char* stash_set_impl(const char* key, const char* data, size_t len) {
  if (len > budget::STASH_VALUE_MAX) return "value too large (262144 bytes at most)";
  if (!hal::fs::mounted()) return "no card";
  char dir[160], path[160];
  if (!build_path(dir, sizeof dir, "/data/ships/%s/stash", g_id) || !build_path(path, sizeof path, "/data/ships/%s/stash/%s", g_id, key))
    return "bad path";
  StashStat st;
  st.key = key;
  hal::fs::list(dir, stash_stat_cb, &st);
  if (!st.own_exists && st.count >= (int)budget::STASH_MAX_KEYS) return "too many keys (16 at most)";
  if (st.total - st.own + len > budget::STASH_TOTAL_MAX) return "stash full (2 MiB per ship)";
  return sys::fsutil::write_atomic(path, data, len) ? nullptr : "write failed";
}

int ship_stash(lua_State* L) {
  size_t kn;
  const char* key = luaL_checklstring(L, 1, &kn);
  if (!key_ok(key, kn)) return luaL_argerror(L, 1, "key is 1 to 32 characters of A-Z a-z 0-9 _ -");
  char path[160];
  if (lua_gettop(L) < 2) {  // get
    if (!hal::fs::mounted() || !build_path(path, sizeof path, "/data/ships/%s/stash/%s", g_id, key) ||
        !push_file(L, path, budget::STASH_VALUE_MAX)) {
      lua_pushnil(L);
    }
    return 1;
  }
  if (lua_isnil(L, 2)) {  // delete
    if (hal::fs::mounted() && build_path(path, sizeof path, "/data/ships/%s/stash/%s", g_id, key)) {
      hal::fs::remove(path);
      char tmp[170];
      snprintf(tmp, sizeof tmp, "%s.tmp", path);
      hal::fs::remove(tmp);
    }
    lua_pushboolean(L, 1);
    return 1;
  }
  size_t vn;
  const char* val = luaL_checklstring(L, 2, &vn);  // numbers convert; anything else raises
  const char* err = stash_set_impl(key, val, vn);
  if (!err) {
    lua_pushboolean(L, 1);
    return 1;
  }
  lua_pushboolean(L, 0);
  lua_pushstring(L, err);
  return 2;
}

// ---------------------------------------------------------------- accounts

// "github" or "acct.github" -> "acct.github". False when it is not a valid account name.
bool acct_key(const char* name, char* out, size_t cap) {
  if (!name || !*name) return false;
  const int n = strncmp(name, "acct.", 5) == 0 ? snprintf(out, cap, "%s", name) : snprintf(out, cap, "acct.%s", name);
  return n > 0 && (size_t)n < cap && sys::secrets::acct_name_ok(out);
}

// The fields of an account record that a request needs. Everything is a fixed buffer (no heap, no Lua).
struct Acct {
  char header[40];
  char prefix[24];
  char token[sys::secrets::kAcctValueMax + 1];
  char hosts[6][40];
  int nhosts;
  bool have_header, have_prefix, have_token;
  Acct() { memset((void*)this, 0, sizeof *this); }
  ~Acct() { memset((void*)this, 0, sizeof *this); }
};

const char* ws(const char* p) {
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  return p;
}

// p at an opening quote. Decodes into out (cut to cap-1, `*cut` set when cut), leaves p after the closing quote.
bool jstr(const char*& p, char* out, size_t cap, bool* cut) {
  if (*p != '"') return false;
  p++;
  size_t n = 0;
  if (cut) *cut = false;
  while (*p && *p != '"') {
    char c = *p++;
    if (c == '\\') {
      const char e = *p++;
      if (!e) return false;
      switch (e) {
        case 'n': c = '\n'; break;
        case 'r': c = '\r'; break;
        case 't': c = '\t'; break;
        case 'b': c = '\b'; break;
        case 'f': c = '\f'; break;
        case 'u':
          for (int i = 0; i < 4 && isxdigit((unsigned char)*p); i++) p++;
          c = '?';
          break;
        default: c = e;  // " \\ /
      }
    }
    if (n + 1 < cap) out[n++] = c;
    else if (cut) *cut = true;
  }
  out[n] = 0;
  if (*p != '"') return false;
  p++;
  return true;
}

// Skips any JSON value (strings with escapes, nested containers, scalars).
bool jskip(const char*& p, int depth) {
  p = ws(p);
  if (depth > 6) return false;
  if (*p == '"') {
    char tmp[2];
    return jstr(p, tmp, sizeof tmp, nullptr);
  }
  if (*p == '{' || *p == '[') {
    const char close = *p == '{' ? '}' : ']';
    p = ws(p + 1);
    if (*p == close) {
      p++;
      return true;
    }
    for (;;) {
      if (close == '}') {
        char k[2];
        if (!jstr(p = ws(p), k, sizeof k, nullptr)) return false;
        p = ws(p);
        if (*p++ != ':') return false;
      }
      if (!jskip(p, depth + 1)) return false;
      p = ws(p);
      if (*p == close) {
        p++;
        return true;
      }
      if (*p++ != ',') return false;
    }
  }
  if (!*p) return false;
  while (*p && *p != ',' && *p != '}' && *p != ']') p++;  // number, true, false, null
  return true;
}

// Reads the top-level members of the record only (a field name inside another string or array is never matched).
bool acct_parse(const char* js, Acct* a) {
  const char* p = ws(js);
  if (*p++ != '{') return false;
  p = ws(p);
  if (*p == '}') return true;
  for (;;) {
    char key[16];
    bool cut = false;
    p = ws(p);
    if (!jstr(p, key, sizeof key, &cut)) return false;
    p = ws(p);
    if (*p++ != ':') return false;
    p = ws(p);
    if (!cut && !strcmp(key, "header")) {
      if (!jstr(p, a->header, sizeof a->header, &cut) || cut) return false;
      a->have_header = true;
    } else if (!cut && !strcmp(key, "prefix")) {
      if (!jstr(p, a->prefix, sizeof a->prefix, &cut) || cut) return false;
      a->have_prefix = true;
    } else if (!cut && !strcmp(key, "token")) {
      if (!jstr(p, a->token, sizeof a->token, &cut) || cut) return false;
      a->have_token = true;
    } else if (!cut && !strcmp(key, "hosts")) {
      if (*p++ != '[') return false;
      p = ws(p);
      while (*p != ']') {
        char h[40];
        if (!jstr(p, h, sizeof h, &cut)) return false;
        if (!cut && a->nhosts < 6) snprintf(a->hosts[a->nhosts++], sizeof a->hosts[0], "%s", h);
        p = ws(p);
        if (*p == ',') p = ws(p + 1);
        else if (*p != ']') return false;
      }
      p++;
    } else if (!jskip(p, 0)) {
      return false;
    }
    p = ws(p);
    if (*p == '}') return true;
    if (*p++ != ',') return false;
  }
}

// The host of an https URL, lowercased, port dropped. False for anything else, userinfo included.
bool https_host(const char* url, char* out, size_t cap) {
  if (strncasecmp(url, "https://", 8) != 0) return false;
  const char* a = url + 8;
  size_t n = 0;
  while (a[n] && a[n] != '/' && a[n] != '?' && a[n] != '#') n++;  // the authority
  if (n == 0) return false;
  size_t hn = n;
  for (size_t i = 0; i < n; i++) {
    if (a[i] == '@' || a[i] == '\\' || (unsigned char)a[i] <= 0x20) return false;
    if (a[i] == ':') {
      hn = i;
      break;
    }
  }
  if (hn < n) {  // :port, digits only, 1 to 65535
    long port = 0;
    if (n - hn - 1 == 0 || n - hn - 1 > 5) return false;
    for (size_t i = hn + 1; i < n; i++) {
      if (a[i] < '0' || a[i] > '9') return false;
      port = port * 10 + (a[i] - '0');
    }
    if (port < 1 || port > 65535) return false;
  }
  if (hn == 0 || hn + 1 > cap) return false;
  for (size_t i = 0; i < hn; i++) out[i] = (char)tolower((unsigned char)a[i]);
  out[hn] = 0;
  return true;
}

bool header_name_ok(const char* s) {
  if (!*s) return false;
  for (; *s; s++)
    if (!isalnum((unsigned char)*s) && *s != '-') return false;
  return true;
}
bool value_ok(const char* s) {  // no control characters: a CR or LF would split the header
  for (; *s; s++)
    if ((unsigned char)*s < 0x20 || *s == 0x7f) return false;
  return true;
}

// ---------------------------------------------------------------- fetch

struct Coll {
  uint8_t* buf = nullptr;
  size_t n = 0, cap = 0;
  int err = 0;  // 1 too large, 2 low memory
};
bool coll_sink(void* ctx, const uint8_t* p, size_t n) {
  Coll* c = static_cast<Coll*>(ctx);
  if (c->n + n > budget::FETCH_RESPONSE_MAX) {
    c->err = 1;
    return false;
  }
  if (c->n + n > c->cap) {
    size_t nc = c->cap ? c->cap * 2 : 4096;
    while (nc < c->n + n) nc *= 2;
    if (nc > budget::FETCH_RESPONSE_MAX) nc = budget::FETCH_RESPONSE_MAX;
    // ponytail: alloc-copy-free growth (the HAL has no realloc), upgrade path: hal::power::psram_realloc.
    uint8_t* nb = static_cast<uint8_t*>(hal::power::psram_alloc(nc));
    if (!nb) {
      c->err = 2;
      return false;
    }
    if (c->buf) {
      memcpy(nb, c->buf, c->n);
      hal::power::psram_free_block(c->buf);
    }
    c->buf = nb;
    c->cap = nc;
  }
  memcpy(c->buf + c->n, p, n);
  c->n += n;
  return true;
}

// JSON text (already validated by net::jsonfilter) to a Lua value. null becomes nil (a hole in arrays). Numbers go
// through lua_stringtonumber: integers (64-bit) stay integers, anything else is a float.
struct JD {
  const char* s;
  size_t n, i;
};

void jd_utf8(luaL_Buffer* b, unsigned cp) {
  if (cp < 0x80) {
    luaL_addchar(b, (char)cp);
  } else if (cp < 0x800) {
    luaL_addchar(b, (char)(0xC0 | (cp >> 6)));
    luaL_addchar(b, (char)(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    luaL_addchar(b, (char)(0xE0 | (cp >> 12)));
    luaL_addchar(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
    luaL_addchar(b, (char)(0x80 | (cp & 0x3F)));
  } else {
    luaL_addchar(b, (char)(0xF0 | (cp >> 18)));
    luaL_addchar(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
    luaL_addchar(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
    luaL_addchar(b, (char)(0x80 | (cp & 0x3F)));
  }
}

unsigned jd_hex4(const JD& d, size_t at) {
  unsigned v = 0;
  for (int k = 0; k < 4; k++) {
    const char h = at + k < d.n ? d.s[at + k] : '0';
    v = v * 16 + (unsigned)(h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
  }
  return v;
}

void jd_ws(JD& d) {
  while (d.i < d.n && (d.s[d.i] == ' ' || d.s[d.i] == '\t' || d.s[d.i] == '\n' || d.s[d.i] == '\r')) d.i++;
}

void jd_string(lua_State* L, JD& d) {
  luaL_Buffer b;
  luaL_buffinit(L, &b);
  d.i++;  // opening quote
  while (d.i < d.n && d.s[d.i] != '"') {
    char c = d.s[d.i++];
    if (c != '\\') {
      luaL_addchar(&b, c);
      continue;
    }
    c = d.i < d.n ? d.s[d.i++] : '\\';
    switch (c) {
      case 'n': luaL_addchar(&b, '\n'); break;
      case 't': luaL_addchar(&b, '\t'); break;
      case 'r': luaL_addchar(&b, '\r'); break;
      case 'b': luaL_addchar(&b, '\b'); break;
      case 'f': luaL_addchar(&b, '\f'); break;
      case 'u': {
        unsigned cp = jd_hex4(d, d.i);
        d.i += 4;
        if (cp >= 0xD800 && cp < 0xDC00 && d.i + 6 <= d.n && d.s[d.i] == '\\' && d.s[d.i + 1] == 'u') {
          const unsigned lo = jd_hex4(d, d.i + 2);
          if (lo >= 0xDC00 && lo < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            d.i += 6;
          }
        }
        if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;  // lone surrogate
        jd_utf8(&b, cp);
        break;
      }
      default: luaL_addchar(&b, c); break;  // " \ /
    }
  }
  d.i++;  // closing quote
  luaL_pushresult(&b);
}

void jd_value(lua_State* L, JD& d) {
  jd_ws(d);
  luaL_checkstack(L, 8, "json depth");
  const char c = d.i < d.n ? d.s[d.i] : 'n';
  if (c == '{') {
    d.i++;
    lua_newtable(L);
    jd_ws(d);
    if (d.i < d.n && d.s[d.i] == '}') {
      d.i++;
      return;
    }
    for (;;) {
      jd_ws(d);
      jd_string(L, d);
      jd_ws(d);
      d.i++;  // ':'
      jd_value(L, d);
      if (lua_isnil(L, -1)) lua_pop(L, 2);
      else lua_rawset(L, -3);
      jd_ws(d);
      if (d.i < d.n && d.s[d.i] == ',') {
        d.i++;
        continue;
      }
      d.i++;  // '}'
      return;
    }
  }
  if (c == '[') {
    d.i++;
    lua_newtable(L);
    jd_ws(d);
    if (d.i < d.n && d.s[d.i] == ']') {
      d.i++;
      return;
    }
    lua_Integer k = 0;
    for (;;) {
      jd_value(L, d);
      lua_rawseti(L, -2, ++k);  // nil leaves a hole
      jd_ws(d);
      if (d.i < d.n && d.s[d.i] == ',') {
        d.i++;
        continue;
      }
      d.i++;  // ']'
      return;
    }
  }
  if (c == '"') {
    jd_string(L, d);
    return;
  }
  if (c == 't') {
    d.i += 4;
    lua_pushboolean(L, 1);
    return;
  }
  if (c == 'f') {
    d.i += 5;
    lua_pushboolean(L, 0);
    return;
  }
  if (c == 'n') {
    d.i += 4;
    lua_pushnil(L);
    return;
  }
  const size_t st = d.i;
  while (d.i < d.n && (strchr("+-.eE", d.s[d.i]) || (d.s[d.i] >= '0' && d.s[d.i] <= '9'))) d.i++;
  char tmp[48];
  const size_t len = d.i - st < sizeof tmp - 1 ? d.i - st : sizeof tmp - 1;
  memcpy(tmp, d.s + st, len);
  tmp[len] = 0;
  if (lua_stringtonumber(L, tmp) == 0) lua_pushnumber(L, 0);
}

int jd_cfunc(lua_State* L) {
  JD* d = static_cast<JD*>(lua_touserdata(L, 1));
  lua_settop(L, 0);
  jd_value(L, *d);
  return 1;
}

// Pushes the decoded value, or returns false (nothing pushed) when the Lua heap or stack gave out.
bool json_to_lua(lua_State* L, const char* json, size_t n) {
  JD d{json, n, 0};
  lua_pushcfunction(L, jd_cfunc);
  lua_pushlightuserdata(L, &d);
  if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
    lua_pop(L, 1);
    return false;
  }
  return true;
}

struct RowCtx {
  lua_State* L;
  int each_idx;
  bool raised = false;  // the callback raised: the error object is on the stack top
  bool no_mem = false;  // a row did not fit the Lua heap
};
bool row_cb(void* ctx, const char* json, size_t n) {
  RowCtx* rc = static_cast<RowCtx*>(ctx);
  lua_State* L = rc->L;
  lua_pushvalue(L, rc->each_idx);
  if (!json_to_lua(L, json, n)) {
    lua_pop(L, 1);
    rc->no_mem = true;
    return false;
  }
  if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
    rc->raised = true;
    return false;
  }
  const bool stop = lua_isboolean(L, -1) && !lua_toboolean(L, -1);
  lua_pop(L, 1);
  lua_gc(L, LUA_GCSTEP, 0);  // keep per-row garbage from piling up
  return !stop;
}

int ship_fetch(lua_State* L) {
  if (g_ctx == Ctx::Launch || g_ctx == Ctx::Render)
    return luaL_error(L, "ship.fetch cannot run inside launch or render; use ship.later");
  const char* url = luaL_checkstring(L, 1);
  if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)
    return luaL_argerror(L, 1, "url must start with http:// or https://");
  const char* method = "GET";
  const char* body = nullptr;
  size_t body_len = 0;
  const char* account_name = nullptr;  // stays on the Lua stack (the option value), so the pointer is valid
  net::jsonfilter::Picks picks;
  bool have_pick = false;
  const char* rows_path = nullptr;
  int each_idx = 0;
  if (!lua_isnoneornil(L, 2)) {
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_getfield(L, 2, "method");
    if (!lua_isnil(L, -1)) {
      method = luaL_checkstring(L, -1);
      if (strcmp(method, "GET") != 0 && strcmp(method, "POST") != 0) return luaL_argerror(L, 2, "method is GET or POST");
    }
    lua_getfield(L, 2, "body");
    if (!lua_isnil(L, -1)) {
      body = luaL_checklstring(L, -1, &body_len);
      if (body_len > budget::FETCH_REQUEST_BODY_MAX) return luaL_argerror(L, 2, "body is 65536 bytes at most");
    }
    lua_getfield(L, 2, "pick");
    if (!lua_isnil(L, -1)) {
      if (!lua_istable(L, -1)) return luaL_argerror(L, 2, "pick is a list of dotted field names");
      have_pick = true;
      const int pick_idx = lua_gettop(L);
      const size_t cnt = lua_rawlen(L, pick_idx);
      if (cnt == 0 || cnt > (size_t)net::jsonfilter::MAX_PICKS) return luaL_argerror(L, 2, "pick takes 1 to 16 field names");
      luaL_checkstack(L, (int)cnt + 8, "pick");
      for (size_t k = 1; k <= cnt; k++) {
        lua_rawgeti(L, pick_idx, (lua_Integer)k);  // stays on the stack: keeps the string alive
        const char* pth = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : nullptr;
        if (!net::jsonfilter::path_ok(pth)) return luaL_argerror(L, 2, "pick names are dotted paths of 64 characters at most");
        picks.path[picks.n++] = pth;
      }
    }
    lua_getfield(L, 2, "rows");
    if (!lua_isnil(L, -1)) {
      if (lua_type(L, -1) != LUA_TSTRING) return luaL_argerror(L, 2, "rows is a dotted field name");
      rows_path = lua_tostring(L, -1);
      if (*rows_path && strcmp(rows_path, ".") != 0 && !net::jsonfilter::path_ok(rows_path))
        return luaL_argerror(L, 2, "rows is a dotted field name of 64 characters at most");
    }
    lua_getfield(L, 2, "each");
    if (!lua_isnil(L, -1)) {
      if (!lua_isfunction(L, -1)) return luaL_argerror(L, 2, "each is a function");
      each_idx = lua_gettop(L);
    }
    if ((rows_path != nullptr) != (each_idx != 0)) return luaL_argerror(L, 2, "rows and each go together");
    lua_getfield(L, 2, "account");
    if (!lua_isnil(L, -1)) {
      if (lua_type(L, -1) != LUA_TSTRING) return luaL_argerror(L, 2, "account is a connection name such as \"github\"");
      account_name = lua_tostring(L, -1);
    }
  }
  const bool filtered = have_pick || rows_path;
  const char* err = nullptr;
  sys::radio::Status rs = sys::radio::Status::Ok;
  int status = 0;
  Coll c;
  // The auth header lives in this stack buffer only (never in a Lua string) and is wiped on every way out.
  struct AuthLine {
    char s[sys::secrets::kAcctValueMax + 64];
    AuthLine() { s[0] = 0; }
    ~AuthLine() { memset(s, 0, sizeof s); }
  } auth;
  if (account_name) {
    const int ar = account_header(account_name, url, auth.s, sizeof auth.s);
    if (ar == 1) err = "not linked";
    else if (ar == 2) err = "host not allowed";
  }
  if (err) {
    // refused before the radio is touched
  } else if (hal::power::psram_free() < budget::PSRAM_FREE_FLOOR) {
    err = "low memory";
  } else if ((rs = sys::radio::wifi_acquire()) != sys::radio::Status::Ok) {
    err = rs == sys::radio::Status::LowMemory ? "low memory" : "offline";  // StartFailed: the radio would not come up
  } else if (!hal::net::joined() && g_autojoin && !g_autojoin()) {
    sys::radio::wifi_release();
    err = "offline";
  } else {
    hal::net::Req rq{};
    rq.method = method;
    rq.url = url;
    rq.body = reinterpret_cast<const uint8_t*>(body);
    rq.body_len = body_len;
    static const char* const JSON_T = "Content-Type: application/json";
    static const char* const TEXT_T = "Content-Type: text/plain";
    if (body) rq.hdr[0] = (body_len && (body[0] == '{' || body[0] == '[')) ? JSON_T : TEXT_T;
    if (account_name) rq.hdr[1] = auth.s;
    status = hal::net::http(rq, coll_sink, &c, budget::FETCH_RESPONSE_MAX);
    sys::radio::wifi_release();  // the 60 s linger keeps repeated fetches cheap
    if (c.err == 1 || status == -3) err = "too large";
    else if (c.err == 2) err = "low memory";
    else if (status < 0) err = "offline";
    // A Lua string over what is left of the Lua heap cannot be built: report it, never crash. (A filtered response
    // never becomes one string.)
    else if (!filtered && c.n + 4096 > g_vm.heap_cap - g_vm.used) err = "low memory";
  }
  if (err) {
    if (c.buf) hal::power::psram_free_block(c.buf);
    lua_pushnil(L);
    lua_pushnil(L);
    lua_pushstring(L, err);
    return 3;
  }
  if (filtered && (status < 200 || status > 299)) {  // an error page is not JSON: let the ship look at the status
    if (c.buf) hal::power::psram_free_block(c.buf);
    lua_pushinteger(L, status);
    lua_pushnil(L);
    lua_pushnil(L);
    return 3;
  }
  if (filtered) {
    using namespace net::jsonfilter;
    const char* in = c.buf ? reinterpret_cast<const char*>(c.buf) : "";
    Result r;
    bool raised = false, pushed = false;
    if (rows_path) {
      size_t count = 0;
      RowCtx rc{L, each_idx};
      r = rows(in, c.n, rows_path, have_pick ? &picks : nullptr, row_cb, &rc, &count);
      raised = rc.raised;
      if (rc.no_mem) r = Result::NoMemory;
      if (r == Result::Ok && !raised) {
        lua_pushinteger(L, (lua_Integer)count);  // data is the number of rows delivered
        pushed = true;
      }
    } else {
      char* out = nullptr;
      size_t out_n = 0;
      r = pick(in, c.n, picks, &out, &out_n);
      if (r == Result::Ok) {
        if (json_to_lua(L, out, out_n)) pushed = true;
        else r = Result::NoMemory;
      }
      free_out(out);
    }
    if (c.buf) hal::power::psram_free_block(c.buf);
    if (raised) return lua_error(L);  // the callback's error object is on top; every buffer is already released
    lua_pushinteger(L, status);
    if (pushed) {
      lua_insert(L, -2);  // status, data
      lua_pushnil(L);
    } else {
      lua_pushnil(L);
      lua_pushstring(L, r == Result::TooLarge ? "too large" : r == Result::NoMemory ? "low memory" : "bad json");
    }
    return 3;
  }
  lua_pushinteger(L, status);
  lua_pushlstring(L, c.buf ? reinterpret_cast<const char*>(c.buf) : "", c.n);  // headroom checked above: cannot raise
  if (c.buf) hal::power::psram_free_block(c.buf);
  lua_pushnil(L);
  return 3;
}

// ---------------------------------------------------------------- the rest of ship.*

int ship_every(lua_State* L) {
  const lua_Integer v = luaL_checkinteger(L, 1);
  if (v <= 0) g_every = 0;
  else if (v < (lua_Integer)budget::EVERY_MS_MIN) g_every = budget::EVERY_MS_MIN;
  else if (v > (lua_Integer)budget::EVERY_MS_MAX) g_every = budget::EVERY_MS_MAX;
  else g_every = (uint32_t)v;
  g_every_at = hal::clock::millis();
  return 0;
}

// ship.tilt_enable(on): the ship asks the OS to power the IMU. No chip: stays off. Released in close() and on error.
int ship_tilt_enable(lua_State* L) {
  luaL_checktype(L, 1, LUA_TBOOLEAN);
  if (lua_toboolean(L, 1)) sys::tilt::service::hold(sys::tilt::service::Holder::Ship);
  else sys::tilt::service::release(sys::tilt::service::Holder::Ship);
  lua_pushboolean(L, sys::tilt::service::held(sys::tilt::service::Holder::Ship) ? 1 : 0);
  return 1;
}

// ship.tilt(): x (left/right roll) and y (forward/back pitch) in -1..1 with the dead zone applied, or nil, nil when the
// ship has not enabled the IMU (or the board has none).
int ship_tilt(lua_State* L) {
  if (!sys::tilt::service::held(sys::tilt::service::Holder::Ship)) {
    lua_pushnil(L);
    lua_pushnil(L);
    return 2;
  }
  sys::tilt::service::tick();  // 25 Hz rate-limited: current even if the shell loop has not sampled yet
  lua_pushnumber(L, (lua_Number)sys::tilt::service::x());
  lua_pushnumber(L, (lua_Number)sys::tilt::service::y());
  return 2;
}

int ship_later(lua_State* L) {
  luaL_checktype(L, 1, LUA_TFUNCTION);
  if (g_later_n >= LATER_MAX) return luaL_error(L, "too many pending ship.later calls (%d)", LATER_MAX);
  lua_getfield(L, LUA_REGISTRYINDEX, "sw_later");
  lua_pushvalue(L, 1);
  lua_rawseti(L, -2, ++g_later_n);
  return 0;
}

int ship_refresh(lua_State* L) {
  static const char* const opts[] = {"fast", "clean", nullptr};
  g_refresh = luaL_checkoption(L, 1, nullptr, opts) == 0 ? Refresh::Fast : Refresh::Clean;
  return 0;
}

int ship_exit(lua_State*) {
  g_exit = true;
  return 0;
}

int ship_link(lua_State* L) {
  if (g_ctx != Ctx::Press && g_ctx != Ctx::Later) return luaL_error(L, "ship.link only works inside press or later");
  const char* name = luaL_checkstring(L, 1);
  snprintf(g_link, sizeof g_link, "%s", name);
  g_link_pending = true;
  return 0;
}

int ship_account(lua_State* L) {
  const char* name = luaL_checkstring(L, 1);
  char key[sys::secrets::kAcctNameMax + 2];
  lua_pushboolean(L, acct_key(name, key, sizeof key) && sys::secrets::acct_exists(key));
  return 1;
}

int ship_now(lua_State* L) {
  lua_pushinteger(L, (lua_Integer)hal::clock::now());
  return 1;
}

// ship.random(n): an integer in 1..n from the hardware RNG (device) or the seeded host generator (drydock --seed).
// Rejection sampling, so every value is equally likely. n is 1..2^31-1; anything else raises.
int ship_random(lua_State* L) {
  const lua_Integer n = luaL_checkinteger(L, 1);
  luaL_argcheck(L, n >= 1 && n <= 0x7FFFFFFF, 1, "interval is empty or too large (1..2147483647)");
  const uint32_t un = (uint32_t)n;
  const uint32_t limit = 0xFFFFFFFFu - (0xFFFFFFFFu % un + 1) % un;  // largest multiple of n minus one
  uint32_t r;
  do r = hal::rng::next32();
  while (r > limit);
  lua_pushinteger(L, (lua_Integer)(r % un) + 1);
  return 1;
}

int ship_date(lua_State* L) {
  const int64_t t = (int64_t)luaL_optinteger(L, 1, (lua_Integer)hal::clock::now());
  const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(g_tz, t));
  lua_createtable(L, 0, 7);
  const struct {
    const char* k;
    int v;
  } f[] = {{"year", c.year}, {"month", c.month}, {"day", c.day},  {"hour", c.hour},
           {"min", c.minute}, {"sec", c.second},  {"wday", c.weekday + 1}};
  for (const auto& e : f) {
    lua_pushinteger(L, e.v);
    lua_setfield(L, -2, e.k);
  }
  return 1;
}

const luaL_Reg ship_funcs[] = {{"save", ship_save},       {"restore", ship_restore}, {"stash", ship_stash},
                               {"every", ship_every},     {"later", ship_later},     {"fetch", ship_fetch},
                               {"account", ship_account}, {"link", ship_link},       {"refresh", ship_refresh},
                               {"now", ship_now},         {"date", ship_date},       {"exit", ship_exit},
                               {"random", ship_random},   {"tilt", ship_tilt},       {"tilt_enable", ship_tilt_enable},
                               {nullptr, nullptr}};

void register_api(lua_State* L) {
  lua_newtable(L);
  luaL_setfuncs(L, ship_funcs, 0);
  lua_getglobal(L, "print");  // ship.log is the engine's print
  lua_setfield(L, -2, "log");
  lua_setglobal(L, "ship");
  lua_newtable(L);
  luaL_setfuncs(L, ui_funcs, 0);
  lua_setfield(L, LUA_REGISTRYINDEX, "sw_ui");
  lua_newtable(L);
  lua_setfield(L, LUA_REGISTRYINDEX, "sw_later");
}

// ---------------------------------------------------------------- engine

void make_id(const char* path) {
  const char* b = strrchr(path, '/');
  b = b ? b + 1 : path;
  size_t n = strlen(b);
  if (n > 4 && !strcmp(b + n - 4, ".lua")) n -= 4;
  if (n > ID_MAX) n = ID_MAX;
  if (n == 0) {
    strcpy(g_id, "ship");
    return;
  }
  for (size_t i = 0; i < n; i++) {
    const char c = b[i];
    g_id[i] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') ? c : '_';
  }
  g_id[n] = 0;
}

void fail_now() {
  g_failed = true;
  sys::tilt::service::release(sys::tilt::service::Holder::Ship);
  snprintf(g_err, sizeof g_err, "%s", g_vm.err[0] ? g_vm.err : "unknown error");
}

// Pushes ship.<name> when it is a function.
bool get_cb(const char* name) {
  lua_State* L = L_();
  // Raw reads only: a ship's __index must never run outside the budgeted pcall.
  lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
  lua_pushliteral(L, "ship");
  lua_rawget(L, -2);
  lua_remove(L, -2);
  if (!lua_istable(L, -1)) {
    lua_pop(L, 1);
    return false;
  }
  lua_pushstring(L, name);
  lua_rawget(L, -2);
  lua_remove(L, -2);
  if (!lua_isfunction(L, -1)) {
    lua_pop(L, 1);
    return false;
  }
  return true;
}

bool invoke(Ctx c, int nargs) {
  g_ctx = c;
  const bool ok = vm::pcall(g_vm, nargs, 0);
  g_ctx = Ctx::Idle;
  if (!ok) fail_now();
  return ok;
}

}  // namespace

int account_header(const char* account, const char* url, char* hdr, size_t cap) {
  if (hdr && cap) hdr[0] = 0;
  char key[sys::secrets::kAcctNameMax + 2];
  if (!hdr || !cap || !url || !acct_key(account, key, sizeof key)) return 1;
  char raw[sys::secrets::kAcctValueMax + 8];
  Acct a;
  int rc = 1;
  if (hal::kv::get(sys::secrets::kNs, key, raw, sizeof raw) && acct_parse(raw, &a) && a.have_token && a.nhosts > 0 &&
      header_name_ok(a.have_header ? a.header : "Authorization") && value_ok(a.token) && value_ok(a.prefix)) {
    char host[48];
    bool listed = false;
    if (https_host(url, host, sizeof host)) {
      for (int i = 0; i < a.nhosts && !listed; i++) listed = strcasecmp(a.hosts[i], host) == 0;
    }
    if (!listed) {
      rc = 2;
    } else {
      const int n = snprintf(hdr, cap, "%s: %s%s", a.have_header ? a.header : "Authorization", a.prefix, a.token);
      if (n > 0 && (size_t)n < cap) rc = 0;
      else memset(hdr, 0, cap);
    }
  }
  memset(raw, 0, sizeof raw);
  return rc;
}

namespace {
bool g_have_seed = false;
int64_t g_seed = 0;
}  // namespace

void set_seed(int64_t seed) {
  g_have_seed = true;
  g_seed = seed;
  hal::rng::seed((uint64_t)seed);
}

bool open(const char* path) {
  close();
  g_failed = false;
  g_err[0] = 0;
  make_id(path);
  g_every = g_every_at = 0;
  g_exit = false;
  g_refresh = Refresh::None;
  g_link_pending = false;
  g_later_n = 0;
  if (!vm::open(g_vm)) {
    fail_now();
    return false;
  }
  g_open = true;
  vm::set_print_sink(g_vm, g_sink ? g_sink : default_sink, g_sink ? g_sink_ctx : nullptr);
  register_api(g_vm.L);
  if (g_have_seed) {
    hal::rng::seed((uint64_t)g_seed);  // ship.random repeats per open, like math.random below
    lua_State* L = g_vm.L;
    lua_getglobal(L, "math");
    if (lua_istable(L, -1)) {
      lua_getfield(L, -1, "randomseed");
      lua_pushinteger(L, (lua_Integer)g_seed);
      if (lua_pcall(L, 1, 0, 0) != LUA_OK) lua_pop(L, 1);
    }
    lua_pop(L, 1);
  }
  if (!vm::load_file(g_vm, path)) {
    fail_now();
    return false;
  }
  g_ctx = Ctx::Launch;
  const bool ran = vm::run_chunk(g_vm);
  g_ctx = Ctx::Idle;
  if (!ran) {
    fail_now();
    return false;
  }
  if (!get_cb("render")) {
    snprintf(g_vm.err, vm::ERR_CAP, "%s: ship.render is required", path);
    fail_now();
    return false;
  }
  lua_pop(g_vm.L, 1);
  if (get_cb("launch")) return invoke(Ctx::Launch, 0);
  return true;
}

void close() {
  sys::tilt::service::release(sys::tilt::service::Holder::Ship);
  vm::close(g_vm);
  g_open = false;
  g_dl = nullptr;
  g_ctx = Ctx::Idle;
  g_later_n = 0;
}

bool active() { return g_open; }
bool failed() { return g_failed; }
const char* error() { return g_err; }
const char* ship_id() { return g_id; }
vm::Vm& vm() { return g_vm; }

bool press(const char* key, bool held) {
  if (!g_open || g_failed) return false;
  if (!get_cb("press")) return true;
  lua_pushstring(g_vm.L, key);
  lua_pushboolean(g_vm.L, held ? 1 : 0);
  return invoke(Ctx::Press, 2);
}

bool pulse() {
  if (!g_open || g_failed) return false;
  if (!get_cb("pulse")) return true;
  return invoke(Ctx::Pulse, 0);
}

bool dock() {
  if (!g_open || g_failed) return false;
  if (!get_cb("dock")) return true;
  return invoke(Ctx::Dock, 0);
}

bool render(ui::DisplayList& dl) {
  if (!g_open || g_failed) return false;
  if (!get_cb("render")) return true;
  lua_getfield(g_vm.L, LUA_REGISTRYINDEX, "sw_ui");
  g_dl = &dl;
  const bool ok = invoke(Ctx::Render, 1);
  g_dl = nullptr;
  return ok;
}

bool has_later() { return g_open && !g_failed && g_later_n > 0; }

bool run_later() {
  if (!g_open || g_failed) return false;
  lua_State* L = g_vm.L;
  const int n = g_later_n;
  if (n == 0) return true;
  // Take the queue: the running batch lives on the stack, new later() calls fill a fresh queue.
  lua_getfield(L, LUA_REGISTRYINDEX, "sw_later");
  const int batch = lua_gettop(L);
  lua_newtable(L);
  lua_setfield(L, LUA_REGISTRYINDEX, "sw_later");
  g_later_n = 0;
  for (int i = 1; i <= n; i++) {
    lua_rawgeti(L, batch, i);
    if (!invoke(Ctx::Later, 0)) {
      lua_settop(L, batch - 1);
      return false;
    }
  }
  lua_settop(L, batch - 1);
  return true;
}

uint32_t every_ms() { return g_every; }
bool pulse_due(uint32_t now_ms) {
  if (!g_every || (uint32_t)(now_ms - g_every_at) < g_every) return false;
  g_every_at = now_ms;
  return true;
}

bool exit_requested() { return g_exit; }
Refresh take_refresh() {
  const Refresh r = g_refresh;
  g_refresh = Refresh::None;
  return r;
}
bool take_link(char* name, size_t cap) {
  if (!g_link_pending) return false;
  g_link_pending = false;
  snprintf(name, cap, "%s", g_link);
  return true;
}

void set_tz(const timeutil::Tz& tz) { g_tz = tz; }
void set_autojoin(bool (*fn)()) { g_autojoin = fn; }
void set_log_sink(vm::PrintSink sink, void* ctx) {
  g_sink = sink;
  g_sink_ctx = ctx;
  if (g_open) vm::set_print_sink(g_vm, g_sink ? g_sink : default_sink, g_sink ? g_sink_ctx : nullptr);
}

}  // namespace lua::api
