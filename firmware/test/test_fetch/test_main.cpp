// test_fetch (Phase 5, task 5E): ship.fetch options pick / rows / each against net::jsonfilter and the host HAL.
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}
#include "budget.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "lua/api.h"
#include "net/jsonfilter.h"
#include "hal/net.h"
#include "sys/radio.h"

namespace hal::host {
void net_set_wifi_on_ok(bool);
}
namespace api = lua::api;
namespace jf = net::jsonfilter;

static std::string g_tmp;

static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}

// Serve `body` at https://x.test/<name> with `status`.
static std::string g_fx;
static void serve(const char* name, const std::string& body, int status = 200) {
  put(std::string("/fx/") + name + ".json", body);
  if (!g_fx.empty()) g_fx += ",";
  g_fx += std::string("\"https://x.test/") + name + "\":{\"status\":" + std::to_string(status) + ",\"file\":\"" + name + ".json\"}";
  put("/fx/fx.json", "{" + g_fx + "}");
  TEST_ASSERT_TRUE(hal::host::net_load_fixtures((g_tmp + "/fx/fx.json").c_str()));
}

void setUp() {
  hal::host::reset_all();
  sys::radio::reset();
  api::set_autojoin(nullptr);
  api::close();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/fetch_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  g_fx.clear();
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}
void tearDown() {
  api::close();
  hal::host::fs_set_root(nullptr);
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

static bool run_ship(const char* body) {  // body runs in ship.press
  std::string src = std::string("function ship.render(ui) end\nfunction ship.press()\n") + body + "\nend";
  put("/ships/t.lua", src);
  if (!api::open("/ships/t.lua")) return false;
  return api::press("ok", false);
}
static std::string g_str(const char* name) {
  lua_getglobal(api::vm().L, name);
  size_t n = 0;
  const char* s = lua_tolstring(api::vm().L, -1, &n);
  std::string r = s ? std::string(s, n) : std::string("<nil>");
  lua_pop(api::vm().L, 1);
  return r;
}
static long long g_int(const char* name) {
  lua_getglobal(api::vm().L, name);
  const long long v = (long long)lua_tointeger(api::vm().L, -1);
  lua_pop(api::vm().L, 1);
  return v;
}

// ---------------- jsonfilter unit tests ----------------
static std::string do_pick(const char* in, std::initializer_list<const char*> paths, jf::Result* rr = nullptr) {
  jf::Picks p;
  for (const char* s : paths) p.path[p.n++] = s;
  char* out;
  size_t n;
  jf::Result r = jf::pick(in, strlen(in), p, &out, &n);
  if (rr) *rr = r;
  std::string s = r == jf::Result::Ok ? std::string(out, n) : std::string();
  jf::free_out(out);
  return s;
}

void test_filter_pick_dotted_fields() {
  const char* doc = R"({"a":1,"b":{"c":"x","d":[1,2],"e":null},"list":[{"id":1,"n":"p","z":9},{"id":2,"n":"q"}],"skip":{"deep":[1,{"k":2}]}})";
  TEST_ASSERT_EQUAL_STRING("{\"a\":1}", do_pick(doc, {"a"}).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"b\":{\"c\":\"x\"}}", do_pick(doc, {"b.c"}).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"b\":{\"d\":[1,2]}}", do_pick(doc, {"b.d"}).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"a\":1,\"b\":{\"c\":\"x\"}}", do_pick(doc, {"a", "b.c"}).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"list\":[{\"id\":1},{\"id\":2}]}", do_pick(doc, {"list.id"}).c_str());
  TEST_ASSERT_EQUAL_STRING("{\"list\":[{\"id\":1,\"n\":\"p\"},{\"id\":2,\"n\":\"q\"}]}", do_pick(doc, {"list.id", "list.n"}).c_str());
  TEST_ASSERT_EQUAL_STRING("{}", do_pick(doc, {"nope"}).c_str());
  TEST_ASSERT_EQUAL_STRING("{}", do_pick(doc, {"a.deeper"}).c_str());  // path continues past a scalar: dropped
  TEST_ASSERT_EQUAL_STRING("{\"a\":1}", do_pick("{\"x\":{\"y\":1},\"a\":1,\"x2\":3}", {"a"}).c_str());
  TEST_ASSERT_EQUAL_STRING("null", do_pick("42", {"a"}).c_str());
}

void test_filter_bad_json() {
  jf::Result r;
  const char* bad[] = {"", "{", "{\"a\":}", "{\"a\":1,}", "[1,2", "{\"a\":01}", "{\"a\":\"x\ny\"}", "nul", "{\"a\":1} x",
                       "{\"a\":\"\\q\"}", "{a:1}", "{\"a\":1.}", "[1 2]"};
  for (const char* b : bad) {
    do_pick(b, {"a"}, &r);
    TEST_ASSERT_EQUAL_MESSAGE((int)jf::Result::BadJson, (int)r, b);
  }
  std::string deep(jf::MAX_DEPTH + 2, '[');
  deep += std::string(jf::MAX_DEPTH + 2, ']');
  do_pick(deep.c_str(), {"a"}, &r);
  TEST_ASSERT_EQUAL((int)jf::Result::BadJson, (int)r);
}

void test_filter_output_cap() {
  std::string doc = "{\"a\":\"" + std::string(jf::PICK_OUT_MAX + 10, 'a') + "\"}";
  jf::Result r;
  do_pick(doc.c_str(), {"a"}, &r);
  TEST_ASSERT_EQUAL((int)jf::Result::TooLarge, (int)r);
}

// ---------------- pick through ship.fetch ----------------
void test_fetch_pick_keeps_only_listed_fields() {
  serve("p", R"({"user":{"name":"Ada","age":36,"secret":"zzz"},"tags":["a","b"],"junk":[1,2,3],"n":null,"ok":true})");
  TEST_ASSERT_TRUE(run_ship(R"(
    local s, d, e = ship.fetch("https://x.test/p", {pick = {"user.name", "tags", "ok", "n"}})
    S, E = s, e
    NAME = d.user.name; AGE = tostring(d.user.age); SECRET = tostring(d.user.secret)
    JUNK = tostring(d.junk); TAGS = #d.tags .. d.tags[2]; OK = tostring(d.ok); NN = tostring(d.n)
  )"));
  TEST_ASSERT_EQUAL(200, (int)g_int("S"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("E").c_str());
  TEST_ASSERT_EQUAL_STRING("Ada", g_str("NAME").c_str());
  TEST_ASSERT_EQUAL_STRING("nil", g_str("AGE").c_str());
  TEST_ASSERT_EQUAL_STRING("nil", g_str("SECRET").c_str());
  TEST_ASSERT_EQUAL_STRING("nil", g_str("JUNK").c_str());
  TEST_ASSERT_EQUAL_STRING("2b", g_str("TAGS").c_str());
  TEST_ASSERT_EQUAL_STRING("true", g_str("OK").c_str());
  TEST_ASSERT_EQUAL_STRING("nil", g_str("NN").c_str());
}

void test_fetch_big_integers_survive_and_strings_decode() {
  serve("i", R"({"big":9007199254740993,"neg":-4294967296,"u32":4294967295,"f":1.5,"e":1e3,"s":"a\u00e9\ud83d\ude00\n\"q\"\\"})");
  TEST_ASSERT_TRUE(run_ship(R"(
    local _, d = ship.fetch("https://x.test/i", {pick = {"big", "neg", "u32", "f", "e", "s"}})
    BIG = tostring(d.big); BIGT = math.type(d.big); NEG = tostring(d.neg); U32 = tostring(d.u32)
    F = math.type(d.f); E = math.type(d.e); S = d.s
  )"));
  TEST_ASSERT_EQUAL_STRING("9007199254740993", g_str("BIG").c_str());  // not representable as a double
  TEST_ASSERT_EQUAL_STRING("integer", g_str("BIGT").c_str());
  TEST_ASSERT_EQUAL_STRING("-4294967296", g_str("NEG").c_str());
  TEST_ASSERT_EQUAL_STRING("4294967295", g_str("U32").c_str());
  TEST_ASSERT_EQUAL_STRING("float", g_str("F").c_str());
  TEST_ASSERT_EQUAL_STRING("float", g_str("E").c_str());
  TEST_ASSERT_EQUAL_STRING("a\xC3\xA9\xF0\x9F\x98\x80\n\"q\"\\", g_str("S").c_str());
}

void test_fetch_bad_json_and_status() {
  serve("bad", "{\"a\": [1, 2");
  serve("err", "<html>oops</html>", 500);
  TEST_ASSERT_TRUE(run_ship(R"(
    S1, D1, E1 = ship.fetch("https://x.test/bad", {pick = {"a"}})
    S2, D2, E2 = ship.fetch("https://x.test/bad", {rows = "a", each = function() end})
    S3, D3, E3 = ship.fetch("https://x.test/err", {pick = {"a"}})
  )"));
  TEST_ASSERT_EQUAL(200, (int)g_int("S1"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("D1").c_str());
  TEST_ASSERT_EQUAL_STRING("bad json", g_str("E1").c_str());
  TEST_ASSERT_EQUAL_STRING("bad json", g_str("E2").c_str());
  TEST_ASSERT_EQUAL(500, (int)g_int("S3"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("E3").c_str());
}

void test_fetch_option_validation_raises() {
  serve("p", "{}");
  TEST_ASSERT_TRUE(run_ship(R"(
    local f = function() end
    local u = "https://x.test/p"
    R1 = pcall(ship.fetch, u, {pick = "a"})
    R2 = pcall(ship.fetch, u, {pick = {}})
    R3 = pcall(ship.fetch, u, {pick = {"a..b"}})
    R4 = pcall(ship.fetch, u, {pick = {1}})
    R5 = pcall(ship.fetch, u, {rows = "a"})
    R6 = pcall(ship.fetch, u, {each = f})
    R7 = pcall(ship.fetch, u, {rows = "a", each = 3})
    R8 = pcall(ship.fetch, u, {rows = 3, each = f})
  )"));
  for (const char* n : {"R1", "R2", "R3", "R4", "R5", "R6", "R7", "R8"}) {
    lua_getglobal(api::vm().L, n);
    TEST_ASSERT_FALSE_MESSAGE(lua_toboolean(api::vm().L, -1), n);
    lua_pop(api::vm().L, 1);
  }
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

// ---------------- rows / each ----------------
static std::string big_rows(int n, bool nested) {
  std::string s = nested ? "{\"meta\":{\"n\":" + std::to_string(n) + "},\"data\":{\"items\":[" : "[";
  for (int i = 0; i < n; i++) {
    if (i) s += ",";
    s += "{\"id\":" + std::to_string(i) + ",\"title\":\"item " + std::to_string(i) + " " + std::string(60, 'x') +
         "\",\"junk\":{\"a\":[1,2,3],\"b\":\"" + std::string(40, 'j') + "\"}}";
  }
  s += nested ? "]},\"tail\":true}" : "]";
  return s;
}

void test_fetch_rows_each_2000_rows_keeps_heap_flat() {
  serve("r", big_rows(2000, true));
  const size_t doc = big_rows(2000, true).size();
  TEST_ASSERT_TRUE(doc > 300000);
  TEST_ASSERT_TRUE(run_ship(R"(
    SUM = 0; CNT = 0
    local s, n, e = ship.fetch("https://x.test/r", {rows = "data.items", each = function(row)
      SUM = SUM + row.id; CNT = CNT + 1; LAST = row.title
    end})
    S, N, E = s, n, e
  )"));
  TEST_ASSERT_EQUAL(200, (int)g_int("S"));
  TEST_ASSERT_EQUAL(2000, (int)g_int("N"));
  TEST_ASSERT_EQUAL(2000, (int)g_int("CNT"));
  TEST_ASSERT_EQUAL((int)(1999LL * 2000 / 2), (int)g_int("SUM"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("E").c_str());
  // The document is >300 KB; if rows were materialised the peak would exceed it. Per-row garbage keeps the peak tiny.
  TEST_ASSERT_TRUE_MESSAGE(api::vm().peak < 100 * 1024, "Lua heap peak stays flat");
}

void test_fetch_rows_with_pick_and_root_array() {
  serve("a", big_rows(5, false));
  TEST_ASSERT_TRUE(run_ship(R"(
    T = ""
    S, N = ship.fetch("https://x.test/a", {rows = "", pick = {"id", "junk.b"}, each = function(row)
      T = T .. row.id .. ":" .. #row.junk.b .. ":" .. tostring(row.title) .. ";"
    end})
  )"));
  TEST_ASSERT_EQUAL(5, (int)g_int("N"));
  TEST_ASSERT_EQUAL_STRING("0:40:nil;1:40:nil;2:40:nil;3:40:nil;4:40:nil;", g_str("T").c_str());
}

void test_fetch_rows_return_false_stops() {
  serve("r", big_rows(50, true));
  TEST_ASSERT_TRUE(run_ship(R"(
    SEEN = 0
    S, N = ship.fetch("https://x.test/r", {rows = "data.items", each = function(row)
      SEEN = SEEN + 1
      if row.id == 6 then return false end
    end})
  )"));
  TEST_ASSERT_EQUAL(7, (int)g_int("SEEN"));
  TEST_ASSERT_EQUAL(7, (int)g_int("N"));
}

void test_fetch_rows_errors() {
  serve("r", "{\"data\":{\"items\":[1,2]},\"x\":1}");
  serve("o", "{\"data\":{\"other\":[1,2]}}");
  serve("s", "{\"data\":5}");
  serve("e", "{\"data\":{\"items\":[]}}");
  TEST_ASSERT_TRUE(run_ship(R"(
    local f = function() end
    _, _, E1 = ship.fetch("https://x.test/o", {rows = "data.items", each = f})
    _, _, E2 = ship.fetch("https://x.test/s", {rows = "data.items", each = f})
    _, N3, E3 = ship.fetch("https://x.test/e", {rows = "data.items", each = f})
    _, N4, E4 = ship.fetch("https://x.test/r", {rows = "data", each = f})
    VALS = ""
    _, N5 = ship.fetch("https://x.test/r", {rows = "data.items", each = function(v) VALS = VALS .. tostring(v) end})
  )"));
  TEST_ASSERT_EQUAL_STRING("bad json", g_str("E1").c_str());
  TEST_ASSERT_EQUAL_STRING("bad json", g_str("E2").c_str());
  TEST_ASSERT_EQUAL(0, (int)g_int("N3"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("E3").c_str());
  TEST_ASSERT_EQUAL_STRING("bad json", g_str("E4").c_str());  // "data" is an object, not an array
  TEST_ASSERT_EQUAL_STRING("12", g_str("VALS").c_str());
}

static bool join_home() { return hal::net::join("Home", "pw", 1000); }
static bool join_never() { return false; }

void test_fetch_holds_radio_and_autojoins() {
  serve("a", "{\"x\":1}");
  api::set_autojoin(join_home);
  TEST_ASSERT_FALSE(hal::net::joined());
  TEST_ASSERT_TRUE(run_ship("S, B, E = ship.fetch('https://x.test/a')"));
  TEST_ASSERT_EQUAL(200, (int)g_int("S"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("E").c_str());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  TEST_ASSERT_TRUE(hal::net::joined());
}

void test_fetch_radio_start_failed_is_offline() {
  serve("a", "{\"x\":1}");
  hal::host::net_set_wifi_on_ok(false);
  TEST_ASSERT_TRUE(run_ship("S, B, E = ship.fetch('https://x.test/a')"));
  TEST_ASSERT_EQUAL_STRING("offline", g_str("E").c_str());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_fetch_offline_when_autojoin_fails_releases_radio() {
  serve("a", "{\"x\":1}");
  api::set_autojoin(join_never);
  TEST_ASSERT_TRUE(run_ship("S, B, E = ship.fetch('https://x.test/a')"));
  TEST_ASSERT_EQUAL_STRING("offline", g_str("E").c_str());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
}

void test_fetch_each_error_stops_ship_without_leak() {
  serve("r", big_rows(10, true));
  const uint32_t before = hal::power::psram_free();
  TEST_ASSERT_FALSE(run_ship(R"(
    ship.fetch("https://x.test/r", {rows = "data.items", each = function(row) error("boom " .. row.id) end})
  )"));
  TEST_ASSERT_TRUE(api::failed());
  TEST_ASSERT_NOT_NULL(strstr(api::error(), "boom 0"));
  api::close();
  TEST_ASSERT_EQUAL((int)before, (int)hal::power::psram_free());
}

void test_fetch_each_instruction_budget_still_applies() {
  serve("r", big_rows(10, true));
  TEST_ASSERT_FALSE(run_ship(R"(
    ship.fetch("https://x.test/r", {rows = "data.items", each = function(row) while true do end end})
  )"));
  TEST_ASSERT_TRUE(api::failed());
}

void test_fetch_large_rows_do_not_fit() {
  // A single row over ROW_MAX is "too large"; the earlier rows were still delivered.
  std::string doc = "[{\"id\":1},{\"id\":2,\"blob\":\"" + std::string(jf::ROW_MAX + 5, 'b') + "\"}]";
  serve("big", doc);
  TEST_ASSERT_TRUE(run_ship(R"(
    SEEN = 0
    S, N, E = ship.fetch("https://x.test/big", {rows = "", pick = {"id", "blob"}, each = function() SEEN = SEEN + 1 end})
  )"));
  TEST_ASSERT_EQUAL(1, (int)g_int("SEEN"));
  TEST_ASSERT_EQUAL_STRING("too large", g_str("E").c_str());
}

// ---------------- limits ----------------
void test_fetch_over_2mib_is_too_large() {
  serve("huge", std::string(budget::FETCH_RESPONSE_MAX + 1, ' ') + "{}");
  TEST_ASSERT_TRUE(run_ship(R"(
    _, D1, E1 = ship.fetch("https://x.test/huge", {pick = {"a"}})
    _, D2, E2 = ship.fetch("https://x.test/huge", {rows = "", each = function() end})
    _, D3, E3 = ship.fetch("https://x.test/huge")
  )"));
  TEST_ASSERT_EQUAL_STRING("too large", g_str("E1").c_str());
  TEST_ASSERT_EQUAL_STRING("too large", g_str("E2").c_str());
  TEST_ASSERT_EQUAL_STRING("too large", g_str("E3").c_str());
}

void test_fetch_psram_floor_gives_low_memory() {
  serve("p", "{\"a\":1}");
  put("/ships/t.lua", "function ship.render(ui) end\nfunction ship.press()\n"
                      "E1 = select(3, ship.fetch('https://x.test/p', {pick = {'a'}}))\n"
                      "E2 = select(3, ship.fetch('https://x.test/p', {rows = '', each = function() end}))\nend");
  TEST_ASSERT_TRUE(api::open("/ships/t.lua"));
  const uint32_t used = 8u * 1024 * 1024 - hal::power::psram_free();
  hal::host::power_set_psram_total(used + 512 * 1024);  // less than the 1 MiB floor left
  TEST_ASSERT_TRUE(api::press("ok", false));
  TEST_ASSERT_EQUAL_STRING("low memory", g_str("E1").c_str());
  TEST_ASSERT_EQUAL_STRING("low memory", g_str("E2").c_str());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_fetch_pick_result_over_lua_heap_is_low_memory() {
  // The filtered document fits the 512 KB pick cap but not the 1 MiB Lua heap once decoded.
  std::string doc = "{\"l\":[";
  for (int i = 0; i < 30000; i++) {
    if (i) doc += ",";
    doc += "{\"k\":" + std::to_string(i) + ",\"name\":\"abcdefghij\"}";
  }
  doc += "]}";
  TEST_ASSERT_TRUE(doc.size() > 400000);
  serve("m", doc);
  TEST_ASSERT_TRUE(run_ship(R"(
    S, D, E = ship.fetch("https://x.test/m", {pick = {"l"}})
  )"));
  TEST_ASSERT_EQUAL(200, (int)g_int("S"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("D").c_str());
  TEST_ASSERT_TRUE(g_str("E") == "low memory" || g_str("E") == "too large");
  TEST_ASSERT_FALSE(api::failed());
  // and the ship keeps working afterwards
  TEST_ASSERT_TRUE(api::press("ok", false));
}

void test_plain_fetch_unchanged() {
  serve("p", "{\"a\":1}");
  TEST_ASSERT_TRUE(run_ship("S, D, E = ship.fetch('https://x.test/p')"));
  TEST_ASSERT_EQUAL_STRING("{\"a\":1}", g_str("D").c_str());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_filter_pick_dotted_fields);
  RUN_TEST(test_filter_bad_json);
  RUN_TEST(test_filter_output_cap);
  RUN_TEST(test_fetch_pick_keeps_only_listed_fields);
  RUN_TEST(test_fetch_big_integers_survive_and_strings_decode);
  RUN_TEST(test_fetch_bad_json_and_status);
  RUN_TEST(test_fetch_option_validation_raises);
  RUN_TEST(test_fetch_rows_each_2000_rows_keeps_heap_flat);
  RUN_TEST(test_fetch_rows_with_pick_and_root_array);
  RUN_TEST(test_fetch_rows_return_false_stops);
  RUN_TEST(test_fetch_rows_errors);
  RUN_TEST(test_fetch_holds_radio_and_autojoins);
  RUN_TEST(test_fetch_offline_when_autojoin_fails_releases_radio);
  RUN_TEST(test_fetch_radio_start_failed_is_offline);
  RUN_TEST(test_fetch_each_error_stops_ship_without_leak);
  RUN_TEST(test_fetch_each_instruction_budget_still_applies);
  RUN_TEST(test_fetch_large_rows_do_not_fit);
  RUN_TEST(test_fetch_over_2mib_is_too_large);
  RUN_TEST(test_fetch_psram_floor_gives_low_memory);
  RUN_TEST(test_fetch_pick_result_over_lua_heap_is_low_memory);
  RUN_TEST(test_plain_fetch_unchanged);
  return UNITY_END();
}
