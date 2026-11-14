// test_shipapi (Phase 4, task 4B): the ship.* / ui.* API against the real VM and the host HAL, plus the ship screen.
// Golden: test/golden/ship_error.png (byte-compared; mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites).
#include <climits>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}
#include "apps/shell.h"
#include "budget.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "hal/rng_dev.h"
#include "lua/api.h"
#include "lua/ship_screen.h"
#include "sys/tilt.h"
#include "ui/chrome.h"
#include "ui/dl.h"

namespace sh = apps::shell;
namespace api = lua::api;
using input::Key;

static std::string g_tmp;
static std::vector<std::string> g_log;
static std::vector<size_t> g_log_shows;  // display Show calls recorded when each line arrived
alignas(8) static uint8_t g_arena[ui::DisplayList::ARENA_BYTES];
static ui::DisplayList dl;

static void sink(void*, const char* line, size_t n) {
  g_log.emplace_back(line, n);
  g_log_shows.push_back(hal::host::display_calls().size());
}

static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}

void setUp() {
  hal::host::reset_all();
  sh::reset();
  lua::ship_screen::reset();
  api::close();
  api::set_tz(timeutil::Tz());
  api::set_log_sink(sink, nullptr);
  g_log.clear();
  g_log_shows.clear();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/shipapi_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  TEST_ASSERT_TRUE(dl.bind(g_arena, sizeof g_arena));
}
void tearDown() {
  lua::ship_screen::reset();
  api::close();
  hal::host::fs_set_root(nullptr);
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---------------- helpers ----------------
static bool open_ship(const char* src) {
  put("/ships/t.lua", src);
  return api::open("/ships/t.lua");
}
static bool g_bool(const char* name) {
  lua_getglobal(api::vm().L, name);
  const bool v = lua_toboolean(api::vm().L, -1) != 0;
  lua_pop(api::vm().L, 1);
  return v;
}
static std::string g_str(const char* name) {
  lua_getglobal(api::vm().L, name);
  size_t n = 0;
  const char* s = lua_tolstring(api::vm().L, -1, &n);
  std::string r = s ? std::string(s, n) : std::string("<nil>");
  lua_pop(api::vm().L, 1);
  return r;
}
static long g_int(const char* name) {
  lua_getglobal(api::vm().L, name);
  const long v = (long)lua_tointeger(api::vm().L, -1);
  lua_pop(api::vm().L, 1);
  return v;
}
static bool has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

// ---------------- goldens ----------------
typedef std::vector<uint8_t> Bytes;
static bool read_file(const std::string& p, Bytes& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[4096];
  size_t n;
  out.clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
  fclose(f);
  return true;
}
static void write_bytes(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  const size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_bytes(path, now);
    return;
  }
  Bytes want;
  if (!read_file(path, want)) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

// ---------------- ui.* ----------------
void test_ui_hints_join_slots_with_tabs() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui)
  ui.hints{"menu", "pause"}
  ui.hints{"menu", false, "left", nil}
  ui.hints{}
  ui.hints{"menu"}
  ui.hints{"menu", nil}
end)"));
  TEST_ASSERT_TRUE(api::render(dl));
  TEST_ASSERT_EQUAL(5, (int)dl.count());
  TEST_ASSERT_EQUAL_STRING("menu\t", dl.str(dl.at(3).s0));  // label stays in slot 0 (Back), not a centred legacy line
  TEST_ASSERT_EQUAL_STRING("menu\t", dl.str(dl.at(4).s0));
  TEST_ASSERT_EQUAL((int)ui::Op::Footer, (int)dl.at(0).op);
  TEST_ASSERT_EQUAL_STRING("menu\tpause", dl.str(dl.at(0).s0));
  TEST_ASSERT_EQUAL_STRING("menu\t\tleft", dl.str(dl.at(1).s0));
  TEST_ASSERT_EQUAL_STRING("\t", dl.str(dl.at(2).s0));
}

void test_ui_calls_append_expected_entries() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui)
  ui.status("st"); ui.heading("H"); ui.para("P"); ui.note("N")
  ui.item("A", {selected=true, value="v", icon="i"}); ui.item("B")
  ui.divider(); ui.space(10); ui.picture("pic"); ui.qr("hello"); ui.align("center")
  ui.grid{cols=2, rows=2, cells="#o@*", banner="Ban"}
  ui.hand{cards={"AS","10H","??"}, label="L"}
  ui.footer("F")
end)"));
  TEST_ASSERT_TRUE(api::render(dl));
  using ui::Op;
  const Op want[] = {Op::Status, Op::Heading, Op::Para,  Op::Note, Op::Item,   Op::Item, Op::Divider,
                     Op::Space,  Op::Picture, Op::Qr,    Op::Align, Op::Grid, Op::Hand, Op::Footer};
  TEST_ASSERT_EQUAL(14, (int)dl.count());
  for (size_t i = 0; i < 14; i++) TEST_ASSERT_EQUAL_MESSAGE((int)want[i], (int)dl.at(i).op, "op order");
  TEST_ASSERT_EQUAL_STRING("st", dl.str(dl.at(0).s0));
  TEST_ASSERT_EQUAL_STRING("H", dl.str(dl.at(1).s0));
  TEST_ASSERT_EQUAL_STRING("A", dl.str(dl.at(4).s0));
  TEST_ASSERT_EQUAL(ui::F_SELECTED, dl.at(4).flags);
  TEST_ASSERT_EQUAL_STRING("v", dl.str(dl.at(4).s1));
  TEST_ASSERT_EQUAL_STRING("i", dl.str(dl.at(4).s2));
  TEST_ASSERT_EQUAL(0, dl.at(5).flags);
  TEST_ASSERT_NULL(dl.str(dl.at(5).s1));
  TEST_ASSERT_EQUAL(10, dl.at(7).a);
  TEST_ASSERT_EQUAL_STRING("pic", dl.str(dl.at(8).s0));
  TEST_ASSERT_EQUAL_STRING("hello", dl.str(dl.at(9).s0));
  TEST_ASSERT_EQUAL((int)ui::Align::Center, dl.at(10).a);
  TEST_ASSERT_EQUAL(2, dl.at(11).a);
  TEST_ASSERT_EQUAL(2, dl.at(11).b);
  TEST_ASSERT_EQUAL_STRING("#o@*", dl.str(dl.at(11).s0));
  TEST_ASSERT_EQUAL_STRING("Ban", dl.str(dl.at(11).s1));
  TEST_ASSERT_EQUAL(3, dl.at(12).a);
  TEST_ASSERT_EQUAL_STRING("AS 10H ??", dl.str(dl.at(12).s0));
  TEST_ASSERT_EQUAL_STRING("L", dl.str(dl.at(12).s1));
  TEST_ASSERT_EQUAL_STRING("F", dl.str(dl.at(13).s0));
}

void test_entry_257_raises_and_bad_args_raise() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui)
  local ok, err = pcall(function() for i = 1, 257 do ui.note("x") end end)
  OK1 = ok; ERR1 = err
  local ok2, err2 = pcall(ui.space, 201)
  OK2 = ok2
  local ok3 = pcall(ui.grid, {cols=2, rows=2, cells="abc"})
  OK3 = ok3
  local ok4 = pcall(ui.hand, {cards={"A"}})
  OK4 = ok4
end)"));
  TEST_ASSERT_TRUE(api::render(dl));
  TEST_ASSERT_EQUAL(256, (int)dl.count());
  TEST_ASSERT_FALSE(g_bool("OK1"));
  TEST_ASSERT_TRUE(has(g_str("ERR1"), "display list full"));
  TEST_ASSERT_FALSE(g_bool("OK2"));
  TEST_ASSERT_FALSE(g_bool("OK3"));
  TEST_ASSERT_FALSE(g_bool("OK4"));
}

void test_string_budget_raises() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui)
  local s = string.rep("y", 4000)
  local n = 0
  local ok, err = pcall(function() for i = 1, 20 do ui.para(s); n = n + 1 end end)
  OK1 = ok; N1 = n
end)"));
  TEST_ASSERT_TRUE(api::render(dl));
  TEST_ASSERT_FALSE(g_bool("OK1"));
  TEST_ASSERT_EQUAL(8, (int)g_int("N1"));  // 8 x 4001 bytes fit in 32 KB, the 9th does not
}

void test_ui_outside_render_raises() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) U = ui end
function ship.press() U.note("late") end)"));
  TEST_ASSERT_TRUE(api::render(dl));
  TEST_ASSERT_FALSE(api::press("ok", false));
  TEST_ASSERT_TRUE(api::failed());
  TEST_ASSERT_TRUE(has(api::error(), "only valid inside ship.render"));
}

void test_missing_render_is_an_error() {
  TEST_ASSERT_FALSE(open_ship("function ship.press() end"));
  TEST_ASSERT_TRUE(api::failed());
  TEST_ASSERT_TRUE(has(api::error(), "ship.render is required"));
}

static void hostile_ship_index(const char* body) {
  std::string src = std::string("setmetatable(ship, {__index = function() ") + body +
                    " end})\nfunction ship.render(ui) ui.heading('ok') end\n";
  TEST_ASSERT_TRUE(open_ship(src.c_str()));
  // Optional callbacks are absent: the engine must not run ship.__index for them.
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(api::pulse());
  TEST_ASSERT_TRUE(api::dock());
  dl.clear();
  TEST_ASSERT_TRUE(api::render(dl));
}
void test_ship_index_that_raises_is_not_run_by_engine() { hostile_ship_index("error('boom')"); }
void test_ship_index_that_loops_is_not_run_by_engine() { hostile_ship_index("while true do end"); }
void test_globals_index_that_raises_with_ship_nil() {
  // ship is gone and _G.__index raises: open fails as a ship error and the host survives every later call.
  TEST_ASSERT_FALSE(open_ship("setmetatable(_G, {__index = function() error('boom') end})\n"
                              "rawset(_G, 'ship', nil)\n"));
  TEST_ASSERT_TRUE(api::failed());
  dl.clear();
  TEST_ASSERT_FALSE(api::render(dl));
  TEST_ASSERT_FALSE(api::dock());
}

// ---------------- save / restore ----------------
void test_save_restore_nested_tables() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  OK1 = ship.save({n=1, f=1.5, f2=2.0, big=9007199254740993, s="a\"b\n\u{e9}\0z", b=true,
                   list={1, 2, {x="y"}}, nested={a={b={c=1}}}, empty={}})
  T = ship.restore()
  CHECK = T ~= nil and T.n == 1 and math.type(T.n) == "integer" and T.f == 1.5 and T.f2 == 2.0
    and math.type(T.f2) == "float" and T.big == 9007199254740993 and T.s == "a\"b\n\u{e9}\0z" and T.b == true
    and #T.list == 3 and T.list[1] == 1 and T.list[3].x == "y" and T.nested.a.b.c == 1 and next(T.empty) == nil
end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(g_bool("OK1"));
  TEST_ASSERT_TRUE_MESSAGE(g_bool("CHECK"), "restored table equals what was saved");
  // survives a VM restart (same ship id)
  api::close();
  TEST_ASSERT_TRUE(api::open("/ships/t.lua"));
  lua_getglobal(api::vm().L, "ship");
  lua_getfield(api::vm().L, -1, "restore");
  TEST_ASSERT_TRUE(lua::vm::pcall(api::vm(), 0, 1));
  TEST_ASSERT_TRUE(lua_istable(api::vm().L, -1));
  lua_pop(api::vm().L, 2);
  struct stat st;
  TEST_ASSERT_EQUAL(0, stat((g_tmp + "/data/ships/t/state.json").c_str(), &st));
}

void test_save_over_16k_and_bad_values_return_false() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  OK_FIT, E_FIT = ship.save({s = string.rep("x", 16000)})
  OK_BIG, E_BIG = ship.save({s = string.rep("x", 16384)})
  OK_FN, E_FN = ship.save({f = print})
  local c = {}; c.self = c
  OK_CYC, E_CYC = ship.save(c)
  OK_NAN, E_NAN = ship.save({v = 0/0})
  OK_KEYS, E_KEYS = ship.save({[1] = "a", x = "b"})
  OK_AFTER = ship.save({kept = true})
  T = ship.restore()
end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(g_bool("OK_FIT"));
  TEST_ASSERT_FALSE(g_bool("OK_BIG"));
  TEST_ASSERT_TRUE(has(g_str("E_BIG"), "too large"));
  TEST_ASSERT_FALSE(g_bool("OK_FN"));
  TEST_ASSERT_FALSE(g_bool("OK_CYC"));
  TEST_ASSERT_TRUE(has(g_str("E_CYC"), "nested"));
  TEST_ASSERT_FALSE(g_bool("OK_NAN"));
  TEST_ASSERT_FALSE(g_bool("OK_KEYS"));
  TEST_ASSERT_TRUE_MESSAGE(g_bool("OK_AFTER"), "a failed save leaves the ship working");
  lua_getglobal(api::vm().L, "T");
  lua_getfield(api::vm().L, -1, "kept");
  TEST_ASSERT_TRUE(lua_toboolean(api::vm().L, -1));
  lua_pop(api::vm().L, 2);
}

void test_save_of_a_huge_string_is_refused_before_it_is_built() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  OK1, E1 = ship.save({string.rep("x", 500000)})
  OK2, E2 = ship.save({[string.rep("k", 500000)] = 1})
  OK3 = ship.save({kept = true})
end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_FALSE(g_bool("OK1"));
  TEST_ASSERT_TRUE(has(g_str("E1"), "too large"));
  TEST_ASSERT_FALSE(g_bool("OK2"));
  TEST_ASSERT_TRUE(has(g_str("E2"), "too large"));
  TEST_ASSERT_TRUE(g_bool("OK3"));
}

void test_restore_missing_or_corrupt_is_nil() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press() A = ship.restore() == nil end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(g_bool("A"));
  put("/data/ships/t/state.json", "{\"a\": [1, 2");
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(g_bool("A"));
  put("/data/ships/t/state.json", "[1,2,3] trailing");
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(g_bool("A"));
}

void test_save_without_card_returns_false() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press() OK1, E1 = ship.save({a=1}); R = ship.restore() end)"));
  hal::host::fs_set_root(nullptr);
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_FALSE(g_bool("OK1"));
  TEST_ASSERT_TRUE(has(g_str("E1"), "no card"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("R").c_str());
}

// ---------------- stash ----------------
void test_stash_basics_and_key_count() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  A = ship.stash("nokey") == nil
  local all = true
  for i = 1, 16 do all = all and ship.stash("k" .. i, "v" .. i) end
  ALL16 = all
  OK17, E17 = ship.stash("k17", "v")
  REPL = ship.stash("k3", "new")
  G3 = ship.stash("k3")
  G16 = ship.stash("k16")
  DEL = ship.stash("k3", nil)
  GONE = ship.stash("k3") == nil
  OK17B = ship.stash("k17", "v")
  OKNUM = ship.stash("num", 42)
  BADKEY = pcall(ship.stash, "../x", "v")
  BADKEY2 = pcall(ship.stash, "", "v")
  BADKEY3 = pcall(ship.stash, string.rep("k", 33), "v")
end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(g_bool("A"));
  TEST_ASSERT_TRUE(g_bool("ALL16"));
  TEST_ASSERT_FALSE(g_bool("OK17"));
  TEST_ASSERT_TRUE(has(g_str("E17"), "too many keys"));
  TEST_ASSERT_TRUE_MESSAGE(g_bool("REPL"), "replacing an existing key is not a new key");
  TEST_ASSERT_EQUAL_STRING("new", g_str("G3").c_str());
  TEST_ASSERT_EQUAL_STRING("v16", g_str("G16").c_str());
  TEST_ASSERT_TRUE(g_bool("DEL"));
  TEST_ASSERT_TRUE(g_bool("GONE"));
  TEST_ASSERT_TRUE_MESSAGE(g_bool("OK17B"), "deleting frees a slot");
  TEST_ASSERT_FALSE_MESSAGE(g_bool("OKNUM"), "16 keys are full again");
  TEST_ASSERT_FALSE(g_bool("BADKEY"));
  TEST_ASSERT_FALSE(g_bool("BADKEY2"));
  TEST_ASSERT_FALSE(g_bool("BADKEY3"));
  struct stat st;
  TEST_ASSERT_NOT_EQUAL(0, stat((g_tmp + "/data/ships/t/stash/k3").c_str(), &st));
}

void test_stash_value_size_and_quota() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  local v = string.rep("x", 262144)
  OKMAX = ship.stash("max", v)
  GOT = #ship.stash("max")
  OKOVER, EOVER = ship.stash("over", v .. "y")
  for i = 1, 7 do assert(ship.stash("q" .. i, v)) end   -- 8 x 256 KiB = the 2 MiB quota
  OKFULL, EFULL = ship.stash("one_more", "x")
  OKREPL = ship.stash("q1", "tiny")
  OKNOW = ship.stash("one_more", "x")
end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(g_bool("OKMAX"));
  TEST_ASSERT_EQUAL(262144, (int)g_int("GOT"));
  TEST_ASSERT_FALSE(g_bool("OKOVER"));
  TEST_ASSERT_TRUE(has(g_str("EOVER"), "too large"));
  TEST_ASSERT_FALSE(g_bool("OKFULL"));
  TEST_ASSERT_TRUE(has(g_str("EFULL"), "stash full"));
  TEST_ASSERT_TRUE_MESSAGE(g_bool("OKREPL"), "shrinking a value stays within quota");
  TEST_ASSERT_TRUE(g_bool("OKNOW"));
}

// ---------------- every / pulse ----------------
void test_every_clamps() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press(k) ship.every(tonumber(k)) end)"));
  api::press("10", false);
  TEST_ASSERT_EQUAL(250, (int)api::every_ms());
  api::press("100000", false);
  TEST_ASSERT_EQUAL(60000, (int)api::every_ms());
  api::press("1500", false);
  TEST_ASSERT_EQUAL(1500, (int)api::every_ms());
  api::press("0", false);
  TEST_ASSERT_EQUAL(0, (int)api::every_ms());
  api::press("-5", false);
  TEST_ASSERT_EQUAL(0, (int)api::every_ms());
  api::press("250", false);
  TEST_ASSERT_EQUAL(250, (int)api::every_ms());
}

void test_pulse_due_follows_the_interval() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.launch() ship.every(1000) end
function ship.pulse() PULSES = (PULSES or 0) + 1 end)"));
  TEST_ASSERT_FALSE(api::pulse_due(hal::clock::millis()));
  hal::host::advance_ms(999);
  TEST_ASSERT_FALSE(api::pulse_due(hal::clock::millis()));
  hal::host::advance_ms(1);
  TEST_ASSERT_TRUE(api::pulse_due(hal::clock::millis()));
  TEST_ASSERT_FALSE(api::pulse_due(hal::clock::millis()));
  TEST_ASSERT_TRUE(api::pulse());
  TEST_ASSERT_EQUAL(1, (int)g_int("PULSES"));
}

// ---------------- later / fetch ----------------
static void load_fixtures() {
  put("/fx/a.json", "{\"hello\":\"world\"}");
  put("/fx/fx.json", "{\"https://example.test/a\":{\"status\":200,\"file\":\"a.json\"},"
                     "\"https://example.test/nf\":{\"status\":404,\"file\":\"a.json\"}}");
  TEST_ASSERT_TRUE(hal::host::net_load_fixtures((g_tmp + "/fx/fx.json").c_str()));
}

void test_later_runs_only_when_asked_and_may_fetch() {
  load_fixtures();
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  ship.later(function()
    ST, DATA, ERR = ship.fetch("https://example.test/a")
    ship.later(function() SECOND = true end)
  end)
end)"));
  TEST_ASSERT_FALSE(api::has_later());
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE(api::has_later());
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("DATA").c_str());
  TEST_ASSERT_TRUE(api::run_later());
  TEST_ASSERT_EQUAL(200, (int)g_int("ST"));
  TEST_ASSERT_EQUAL_STRING("{\"hello\":\"world\"}", g_str("DATA").c_str());
  TEST_ASSERT_FALSE_MESSAGE(g_bool("SECOND"), "a later() queued by a later() waits for the next call");
  TEST_ASSERT_TRUE(api::has_later());
  TEST_ASSERT_TRUE(api::run_later());
  TEST_ASSERT_TRUE(g_bool("SECOND"));
  TEST_ASSERT_FALSE(api::has_later());
}

void test_fetch_from_launch_raises() {
  load_fixtures();
  TEST_ASSERT_FALSE(open_ship(R"(
function ship.render(ui) end
function ship.launch() ship.fetch("https://example.test/a") end)"));
  TEST_ASSERT_TRUE(api::failed());
  TEST_ASSERT_TRUE(has(api::error(), "ship.later"));
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_fetch_from_render_raises() {
  load_fixtures();
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) ship.fetch("https://example.test/a") end)"));
  TEST_ASSERT_FALSE(api::render(dl));
  TEST_ASSERT_TRUE(api::failed());
  TEST_ASSERT_TRUE(has(api::error(), "cannot run inside launch or render"));
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_fetch_results_and_errors() {
  load_fixtures();
  put("/fx/big.json", std::string(budget::FETCH_RESPONSE_MAX + 1, 'z'));
  put("/fx/mid.json", std::string(1500000, 'm'));
  put("/fx/fx2.json", "{\"https://example.test/big\":{\"status\":200,\"file\":\"big.json\"},"
                      "\"https://example.test/mid\":{\"status\":200,\"file\":\"mid.json\"}}");
  TEST_ASSERT_TRUE(hal::host::net_load_fixtures((g_tmp + "/fx/fx2.json").c_str()));
  load_fixtures();
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  S1, D1, E1 = ship.fetch("https://example.test/a")
  S2, D2, E2 = ship.fetch("https://example.test/nf")
  S3, D3, E3 = ship.fetch("https://nowhere.test/x")
  S4, D4, E4 = ship.fetch("https://example.test/a", {method = "POST", body = '{"a":1}'})
  S5, D5, E5 = ship.fetch("https://example.test/a", {account = "github"})
  S6, D6, E6 = ship.fetch("https://example.test/big")
  S7, D7, E7 = ship.fetch("https://example.test/mid")
  P1 = pcall(ship.fetch, "https://example.test/a", {body = string.rep("b", 65537)})
  P2 = pcall(ship.fetch, "ftp://example.test/a")
  P3 = pcall(ship.fetch, "https://example.test/a", {rows = "items"})
  P4 = pcall(ship.fetch, "https://example.test/a", {method = "DELETE"})
  S8 = ship.fetch("https://example.test/a", {method = "POST", body = "plain"})
end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_EQUAL(200, (int)g_int("S1"));
  TEST_ASSERT_EQUAL_STRING("{\"hello\":\"world\"}", g_str("D1").c_str());
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("E1").c_str());
  TEST_ASSERT_EQUAL(404, (int)g_int("S2"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("E2").c_str());
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("S3").c_str());
  TEST_ASSERT_EQUAL_STRING("offline", g_str("E3").c_str());
  TEST_ASSERT_EQUAL(200, (int)g_int("S4"));
  TEST_ASSERT_EQUAL_STRING("not linked", g_str("E5").c_str());
  TEST_ASSERT_EQUAL_STRING("too large", g_str("E6").c_str());
  TEST_ASSERT_EQUAL_STRING("low memory", g_str("E7").c_str());  // 1.5 MB does not fit the 1 MiB Lua heap
  TEST_ASSERT_FALSE(g_bool("P1"));
  TEST_ASSERT_FALSE(g_bool("P2"));
  TEST_ASSERT_FALSE(g_bool("P3"));
  TEST_ASSERT_FALSE(g_bool("P4"));
  TEST_ASSERT_EQUAL(200, (int)g_int("S8"));
  TEST_ASSERT_EQUAL_STRING("POST", hal::host::net_calls()[3].method.c_str());
}

void test_fetch_low_memory_precheck() {
  load_fixtures();
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press() S1, D1, E1 = ship.fetch("https://example.test/a") end)"));
  const uint32_t used = 8u * 1024 * 1024 - hal::power::psram_free();
  hal::host::power_set_psram_total(used + 512 * 1024);  // less than the 1 MiB floor left
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_EQUAL_STRING("low memory", g_str("E1").c_str());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

// ---------------- date / now / link / log ----------------
void test_date_matches_timezone() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  D = ship.date(1700000000)
  Y, M, DAY, H, MIN, S, W = D.year, D.month, D.day, D.hour, D.min, D.sec, D.wday
  NOW = ship.now()
  D2 = ship.date()
end)"));
  hal::clock::set(1700000000);
  timeutil::Tz tz;
  tz.offset_min = 330;  // UTC+5:30
  api::set_tz(tz);
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_EQUAL(2023, (int)g_int("Y"));
  TEST_ASSERT_EQUAL(11, (int)g_int("M"));
  TEST_ASSERT_EQUAL(15, (int)g_int("DAY"));
  TEST_ASSERT_EQUAL(3, (int)g_int("H"));
  TEST_ASSERT_EQUAL(43, (int)g_int("MIN"));
  TEST_ASSERT_EQUAL(20, (int)g_int("S"));
  TEST_ASSERT_EQUAL_MESSAGE(4, (int)g_int("W"), "Wednesday, Sunday = 1");
  TEST_ASSERT_EQUAL(1700000000, (long)g_int("NOW"));
  lua_getglobal(api::vm().L, "D2");
  lua_getfield(api::vm().L, -1, "hour");
  TEST_ASSERT_EQUAL(3, (int)lua_tointeger(api::vm().L, -1));
  lua_pop(api::vm().L, 2);
}

// ---------------- ship.random ----------------
void test_random_range_and_distribution() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  C = {0, 0, 0, 0, 0, 0}
  for i = 1, 6000 do
    local r = ship.random(6)
    assert(math.type(r) == "integer" and r >= 1 and r <= 6, "out of range")
    C[r] = C[r] + 1
  end
  ONE = ship.random(1)
  BIG = ship.random(2147483647)
end)"));
  TEST_ASSERT_TRUE_MESSAGE(api::press("ok", false), api::error());
  TEST_ASSERT_EQUAL(1, (int)g_int("ONE"));
  TEST_ASSERT_TRUE(g_int("BIG") >= 1);
  lua_State* L = api::vm().L;
  lua_getglobal(L, "C");
  int total = 0;
  for (int i = 1; i <= 6; i++) {
    lua_rawgeti(L, -1, i);
    const int n = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);
    total += n;
    TEST_ASSERT_TRUE_MESSAGE(n > 800 && n < 1200, "each face of a fair die lands about 1000 times in 6000");
  }
  lua_pop(L, 1);
  TEST_ASSERT_EQUAL(6000, total);
}

void test_random_rejects_bad_arguments() {
  const char* bad[] = {"ship.random(0)", "ship.random(-3)", "ship.random(2147483648)", "ship.random()",
                       "ship.random('x')", "ship.random(1.5)"};
  for (const char* expr : bad) {
    std::string src = std::string("function ship.render(ui) end\nfunction ship.press() ") + expr + " end";
    TEST_ASSERT_TRUE(open_ship(src.c_str()));
    TEST_ASSERT_FALSE_MESSAGE(api::press("ok", false), expr);
    TEST_ASSERT_TRUE_MESSAGE(api::failed(), expr);
  }
}

// ---------------- ship.tilt ----------------
static void settle(int n = 30) {
  for (int i = 0; i < n; i++) {
    hal::host::advance_ms(40);
    sys::tilt::service::tick();
  }
}

void test_tilt_is_nil_unless_enabled() {
  TEST_ASSERT_TRUE(open_ship("function ship.render(ui) end\nA, B = ship.tilt()"));
  lua_getglobal(api::vm().L, "A");
  TEST_ASSERT_TRUE(lua_isnil(api::vm().L, -1));
  lua_pop(api::vm().L, 1);
  TEST_ASSERT_FALSE(sys::tilt::service::held(sys::tilt::service::Holder::Ship));
  TEST_ASSERT_FALSE(hal::host::imu_is_awake());
}

void test_tilt_nil_without_imu() {
  hal::host::imu_set_present(false);
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press()
  EN = ship.tilt_enable(true)
  A, B = ship.tilt()
end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_FALSE(g_bool("EN"));
  lua_getglobal(api::vm().L, "A");
  TEST_ASSERT_TRUE(lua_isnil(api::vm().L, -1));
  lua_pop(api::vm().L, 1);
  TEST_ASSERT_FALSE(hal::host::imu_is_awake());
}

void test_tilt_returns_scripted_values_and_enable_toggles_the_hold() {
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press(k)
  if k == "up" then EN = ship.tilt_enable(true) end
  if k == "down" then EN = ship.tilt_enable(false) end
  A, B = ship.tilt()
end)"));
  TEST_ASSERT_TRUE(api::press("up", false));
  TEST_ASSERT_TRUE(g_bool("EN"));
  TEST_ASSERT_TRUE(hal::host::imu_is_awake());
  TEST_ASSERT_TRUE(sys::tilt::service::held(sys::tilt::service::Holder::Ship));
  settle(5);  // rest pose: flat
  hal::host::imu_set_accel(0.5f, 0.0f, 0.866f);  // 30 degrees roll: full scale
  settle();
  TEST_ASSERT_TRUE(api::press("left", false));
  lua_getglobal(api::vm().L, "A");
  TEST_ASSERT_TRUE(lua_isnumber(api::vm().L, -1));
  const double x = lua_tonumber(api::vm().L, -1);
  lua_pop(api::vm().L, 1);
  TEST_ASSERT_TRUE_MESSAGE(x > 0.9 && x <= 1.0, "roll of 30 deg is about +1");
  lua_getglobal(api::vm().L, "B");
  TEST_ASSERT_TRUE(fabs(lua_tonumber(api::vm().L, -1)) < 0.05);
  lua_pop(api::vm().L, 1);
  TEST_ASSERT_TRUE(api::press("down", false));  // disable: releases, values nil again
  TEST_ASSERT_FALSE(hal::host::imu_is_awake());
  lua_getglobal(api::vm().L, "A");
  TEST_ASSERT_TRUE(lua_isnil(api::vm().L, -1));
  lua_pop(api::vm().L, 1);
}

void test_tilt_released_on_close_and_on_error() {
  TEST_ASSERT_TRUE(open_ship("function ship.render(ui) end\nship.tilt_enable(true)"));
  TEST_ASSERT_TRUE(hal::host::imu_is_awake());
  api::close();
  TEST_ASSERT_FALSE(hal::host::imu_is_awake());
  TEST_ASSERT_FALSE(sys::tilt::service::held(sys::tilt::service::Holder::Ship));

  TEST_ASSERT_TRUE(open_ship("function ship.render(ui) end\nfunction ship.press() error('boom') end\nship.tilt_enable(true)"));
  TEST_ASSERT_TRUE(hal::host::imu_is_awake());
  TEST_ASSERT_FALSE(api::press("ok", false));
  TEST_ASSERT_TRUE(api::failed());
  TEST_ASSERT_FALSE(hal::host::imu_is_awake());
}

void test_tilt_released_when_the_screen_leaves() {
  put("/ships/t.lua", "function ship.render(ui) ui.heading('t') end\nship.tilt_enable(true)");
  lua::ship_screen::set_ship("/ships/t.lua");
  sh::push(&lua::ship_screen::screen);
  for (int i = 0; i < 5; i++) sh::loop_once();
  TEST_ASSERT_TRUE(hal::host::imu_is_awake());
  lua::ship_screen::dock_for_sleep();
  TEST_ASSERT_FALSE(hal::host::imu_is_awake());
}

void test_tilt_enable_rejects_non_boolean() {
  TEST_ASSERT_TRUE(open_ship("function ship.render(ui) end\nfunction ship.press() ship.tilt_enable(1) end"));
  TEST_ASSERT_FALSE(api::press("ok", false));
}

void test_random_is_repeatable_under_a_seed() {
  const char* src = R"(
function ship.render(ui) end
function ship.press()
  local t = {}
  for i = 1, 20 do t[#t + 1] = ship.random(1000) end
  SEQ = table.concat(t, ",")
end)";
  api::set_seed(7);
  TEST_ASSERT_TRUE(open_ship(src));
  TEST_ASSERT_TRUE(api::press("ok", false));
  const std::string a = g_str("SEQ");
  TEST_ASSERT_TRUE(open_ship(src));  // a new open restarts the seeded sequence
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_EQUAL_STRING(a.c_str(), g_str("SEQ").c_str());
  api::set_seed(8);
  TEST_ASSERT_TRUE(open_ship(src));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_TRUE_MESSAGE(a != g_str("SEQ"), "a different seed gives a different sequence");
  TEST_ASSERT_TRUE(a.find(',') != std::string::npos);
}

void test_rng_hal_seed_is_deterministic() {
  hal::rng::seed(42);
  const uint32_t a = hal::rng::next32(), b = hal::rng::next32();
  hal::rng::seed(42);
  TEST_ASSERT_EQUAL_UINT32(a, hal::rng::next32());
  TEST_ASSERT_EQUAL_UINT32(b, hal::rng::next32());
  TEST_ASSERT_TRUE(a != b);
}

void test_link_and_log_and_refresh() {
  TEST_ASSERT_FALSE(open_ship(R"(
function ship.render(ui) end
function ship.launch() ship.link("github") end)"));
  TEST_ASSERT_TRUE(has(api::error(), "ship.link only works inside press or later"));
  TEST_ASSERT_TRUE(open_ship(R"(
function ship.render(ui) end
function ship.press(k) ship.log("key", k, 1); print("printed"); ship.link("github"); ship.refresh("clean") end)"));
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_EQUAL(2, (int)g_log.size());
  TEST_ASSERT_EQUAL_STRING("key\tok\t1", g_log[0].c_str());
  TEST_ASSERT_EQUAL_STRING("printed", g_log[1].c_str());
  char name[24];
  TEST_ASSERT_TRUE(api::take_link(name, sizeof name));
  TEST_ASSERT_EQUAL_STRING("github", name);
  TEST_ASSERT_FALSE(api::take_link(name, sizeof name));
  TEST_ASSERT_EQUAL((int)api::Refresh::Clean, (int)api::take_refresh());
  TEST_ASSERT_EQUAL((int)api::Refresh::None, (int)api::take_refresh());
}

// ---------------- errors ----------------
void test_error_latches_with_line_and_budget_stops() {
  TEST_ASSERT_TRUE(open_ship("function ship.render(ui) end\nfunction ship.press(k)\n  error('boom')\nend\n"));
  TEST_ASSERT_FALSE(api::press("ok", false));
  TEST_ASSERT_TRUE(api::failed());
  TEST_ASSERT_EQUAL_STRING("/ships/t.lua:3: boom", api::error());
  TEST_ASSERT_FALSE_MESSAGE(api::press("ok", false), "a stopped ship is never called again");
  TEST_ASSERT_FALSE(api::render(dl));

  TEST_ASSERT_TRUE(open_ship("function ship.render(ui) end\nfunction ship.press(k) while true do end end\n"));
  TEST_ASSERT_FALSE(api::press("ok", false));
  TEST_ASSERT_TRUE(has(api::error(), "instruction budget exceeded"));

  TEST_ASSERT_FALSE(open_ship("function ship.render(ui) end\nfunction ship.launch() local x = nil + 1 end\n"));
  TEST_ASSERT_TRUE(has(api::error(), "t.lua:2:"));
  TEST_ASSERT_FALSE(open_ship("this is not lua"));
  TEST_ASSERT_TRUE(has(api::error(), "t.lua:1:"));
  api::close();
  TEST_ASSERT_EQUAL_UINT32(8u * 1024 * 1024, hal::power::psram_free());  // everything returned to PSRAM
}

// ---------------- the ship screen ----------------
static const ui::Screen kRoot = {nullptr, nullptr, nullptr, nullptr, nullptr};

static void frame() {  // what the shell does: draw, then show
  sh::stack().draw();
  uint32_t busy = 0;
  hal::display::show(hal::display::Mode::Fast, &busy);
}
static void start_screen(const char* src) {
  put("/ships/t.lua", src);
  sh::stack().push(&kRoot);
  lua::ship_screen::set_ship("/ships/t.lua");
  sh::push(&lua::ship_screen::screen);
}

void test_screen_back_calls_dock_then_pops_and_keys_map() {
  start_screen(R"(
function ship.render(ui) ui.heading("Hi") end
function ship.press(k, held) ship.log("press", k, tostring(held)) end
function ship.dock() ship.log("dock") end)");
  TEST_ASSERT_EQUAL(2, sh::stack().depth());
  TEST_ASSERT_TRUE(lua::ship_screen::active());
  frame();
  const Key keys[] = {Key::Prev, Key::Next, Key::Left, Key::Right, Key::Ok};
  for (Key k : keys) sh::stack().key(k, false);
  sh::stack().key(Key::Ok, true);
  sh::stack().key(Key::Power, false);  // never delivered
  const char* want[] = {"press\tup\tfalse", "press\tdown\tfalse", "press\tleft\tfalse", "press\tright\tfalse",
                        "press\tok\tfalse", "press\tok\ttrue"};
  TEST_ASSERT_EQUAL(6, (int)g_log.size());
  for (int i = 0; i < 6; i++) TEST_ASSERT_EQUAL_STRING(want[i], g_log[i].c_str());
  sh::stack().key(Key::Back, false);
  TEST_ASSERT_EQUAL(7, (int)g_log.size());
  TEST_ASSERT_EQUAL_STRING("dock", g_log[6].c_str());
  TEST_ASSERT_EQUAL_MESSAGE(1, sh::stack().depth(), "Back popped the ship");
  TEST_ASSERT_FALSE(api::active());
  TEST_ASSERT_EQUAL_UINT32(8u * 1024 * 1024, hal::power::psram_free());
}

void test_screen_exit_docks_and_pops() {
  start_screen(R"(
function ship.render(ui) ui.heading("Hi") end
function ship.press(k) ship.exit() end
function ship.dock() ship.log("dock") end)");
  frame();
  sh::stack().key(Key::Ok, false);
  TEST_ASSERT_EQUAL(1, sh::stack().depth());
  TEST_ASSERT_EQUAL(1, (int)g_log.size());
  TEST_ASSERT_EQUAL_STRING("dock", g_log[0].c_str());
}

void test_screen_later_runs_after_the_frame_is_shown() {
  start_screen(R"(
function ship.render(ui) ui.heading("Hi") end
function ship.press(k) ship.later(function() ship.log("later") end) end)");
  frame();
  sh::stack().key(Key::Ok, false);
  sh::stack().tick();
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)g_log.size(), "not before the new frame is painted");
  TEST_ASSERT_TRUE(sh::stack().dirty());
  frame();
  const size_t shows = hal::host::display_calls().size();
  sh::stack().tick();
  TEST_ASSERT_EQUAL(1, (int)g_log.size());
  TEST_ASSERT_EQUAL_STRING("later", g_log[0].c_str());
  TEST_ASSERT_EQUAL_MESSAGE((int)shows, (int)g_log_shows[0], "ran after the Show reached the panel");
  TEST_ASSERT_TRUE_MESSAGE(sh::stack().dirty(), "a later() redraws");
}

void test_screen_pulse_runs_on_the_interval() {
  start_screen(R"(
function ship.render(ui) ui.heading("Hi") end
function ship.launch() ship.every(500) end
function ship.pulse() ship.log("pulse") end)");
  frame();
  hal::host::advance_ms(499);
  sh::stack().tick();
  TEST_ASSERT_EQUAL(0, (int)g_log.size());
  hal::host::advance_ms(1);
  sh::stack().tick();
  TEST_ASSERT_EQUAL(1, (int)g_log.size());
  TEST_ASSERT_TRUE(sh::stack().dirty());
}

void test_screen_error_golden_and_leave() {
  start_screen("function ship.render(ui) ui.heading('Boom') end\nfunction ship.press(k)\n  error('boom')\nend\n");
  frame();
  sh::stack().key(Key::Ok, false);
  TEST_ASSERT_TRUE(api::failed());
  TEST_ASSERT_TRUE(sh::stack().dirty());
  frame();
  check_golden("ship_error");
  sh::stack().key(Key::Left, false);
  TEST_ASSERT_EQUAL_MESSAGE(2, sh::stack().depth(), "only Back or Ok leave the error screen");
  sh::stack().key(Key::Back, false);
  TEST_ASSERT_EQUAL(1, sh::stack().depth());
  TEST_ASSERT_FALSE(api::active());
}

void test_screen_launch_error_shows_error_screen() {
  start_screen("function ship.render(ui) end\nfunction ship.launch() error('no launch') end\n");
  TEST_ASSERT_EQUAL(2, sh::stack().depth());
  TEST_ASSERT_TRUE(api::failed());
  frame();
  TEST_ASSERT_TRUE(has(api::error(), "no launch"));
  sh::stack().key(Key::Ok, false);
  TEST_ASSERT_EQUAL(1, sh::stack().depth());
}

// Content must not run under the chrome bars: a long selectable list plus ui.status, last item selected.
static int ink_rows(const uint8_t* lg, int y0, int y1) {  // rows in [y0,y1) holding any black pixel
  int n = 0;
  for (int y = y0; y < y1; y++) {
    bool any = false;
    for (int b = 0; b < gfx::LOGICAL_STRIDE; b++)
      if (lg[y * gfx::LOGICAL_STRIDE + b] != 0xFF) any = true;
    if (any) n++;
  }
  return n;
}

void test_screen_list_with_status_stays_inside_content_rect() {
  start_screen(R"(
local sel = 1
function ship.render(ui)
  ui.status("")
  for i = 1, 40 do ui.item("Row number " .. i, {selected = (i == sel)}) end
  ui.hints({"A", "B", "C", "D"})
end
function ship.press(k) if k == "down" then sel = math.min(40, sel + 1) end end)");
  frame();
  for (int i = 0; i < 39; i++) sh::stack().key(Key::Next, false);
  frame();
  check_golden("ship_list_status");
  static uint8_t lg[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), lg);
  const ui::chrome::Rect cr = ui::chrome::Painter::content_rect(true);
  // The selected last row is drawn (ink) right down to the bottom of the content rect ...
  TEST_ASSERT_TRUE_MESSAGE(ink_rows(lg, cr.y + cr.h - 40, cr.y + cr.h) > 8, "selected row inside content rect");
  // ... and the (empty) status line band between content and hint bar holds no content ink.
  TEST_ASSERT_EQUAL_MESSAGE(0, ink_rows(lg, cr.y + cr.h + 2, gfx::H - ui::chrome::HINT_H - 1), "status band clean");
  // The first content rows under the title bar are clear of ink (air below the hairline).
  TEST_ASSERT_EQUAL_MESSAGE(0, ink_rows(lg, ui::chrome::TOP_H, ui::chrome::TOP_H + 4), "no content under top bar");
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_ui_calls_append_expected_entries);
  RUN_TEST(test_ui_hints_join_slots_with_tabs);
  RUN_TEST(test_entry_257_raises_and_bad_args_raise);
  RUN_TEST(test_string_budget_raises);
  RUN_TEST(test_ui_outside_render_raises);
  RUN_TEST(test_missing_render_is_an_error);
  RUN_TEST(test_save_restore_nested_tables);
  RUN_TEST(test_save_over_16k_and_bad_values_return_false);
  RUN_TEST(test_save_of_a_huge_string_is_refused_before_it_is_built);
  RUN_TEST(test_restore_missing_or_corrupt_is_nil);
  RUN_TEST(test_save_without_card_returns_false);
  RUN_TEST(test_stash_basics_and_key_count);
  RUN_TEST(test_stash_value_size_and_quota);
  RUN_TEST(test_every_clamps);
  RUN_TEST(test_pulse_due_follows_the_interval);
  RUN_TEST(test_later_runs_only_when_asked_and_may_fetch);
  RUN_TEST(test_fetch_from_launch_raises);
  RUN_TEST(test_fetch_from_render_raises);
  RUN_TEST(test_fetch_results_and_errors);
  RUN_TEST(test_fetch_low_memory_precheck);
  RUN_TEST(test_date_matches_timezone);
  RUN_TEST(test_link_and_log_and_refresh);
  RUN_TEST(test_error_latches_with_line_and_budget_stops);
  RUN_TEST(test_screen_back_calls_dock_then_pops_and_keys_map);
  RUN_TEST(test_screen_exit_docks_and_pops);
  RUN_TEST(test_screen_later_runs_after_the_frame_is_shown);
  RUN_TEST(test_ship_index_that_raises_is_not_run_by_engine);
  RUN_TEST(test_ship_index_that_loops_is_not_run_by_engine);
  RUN_TEST(test_globals_index_that_raises_with_ship_nil);
  RUN_TEST(test_screen_pulse_runs_on_the_interval);
  RUN_TEST(test_random_range_and_distribution);
  RUN_TEST(test_random_rejects_bad_arguments);
  RUN_TEST(test_random_is_repeatable_under_a_seed);
  RUN_TEST(test_rng_hal_seed_is_deterministic);
  RUN_TEST(test_tilt_is_nil_unless_enabled);
  RUN_TEST(test_tilt_nil_without_imu);
  RUN_TEST(test_tilt_returns_scripted_values_and_enable_toggles_the_hold);
  RUN_TEST(test_tilt_released_on_close_and_on_error);
  RUN_TEST(test_tilt_released_when_the_screen_leaves);
  RUN_TEST(test_tilt_enable_rejects_non_boolean);
  RUN_TEST(test_screen_error_golden_and_leave);
  RUN_TEST(test_screen_launch_error_shows_error_screen);
  RUN_TEST(test_screen_list_with_status_stays_inside_content_rect);
  return UNITY_END();
}
