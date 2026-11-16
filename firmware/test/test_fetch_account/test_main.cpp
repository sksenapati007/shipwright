// test_fetch_account (Phase 8, task 8B): ship.fetch{account=}, ship.account and ship.link against sys::secrets.
// The host net HAL records only method and URL, so the injected header line is checked through the engine's
// account_header() (same function the fetch uses). The token must never be in the Lua heap: a wrapping allocator
// scans every live block (and every block at the moment it is freed) for the token bytes.
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <map>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}
#include "apps/connections.h"
#include "apps/shell.h"
#include "budget.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/net.h"
#include "lua/api.h"
#include "lua/ship_screen.h"
#include "sys/radio.h"
#include "sys/secrets.h"

namespace lua::api {
// Test and engine seam (defined in api.cpp): 0 ok (hdr = "Name: prefix+token"), 1 not linked, 2 host not allowed.
int account_header(const char* account, const char* url, char* hdr, size_t cap);
}  // namespace lua::api

namespace api = lua::api;
namespace secrets = sys::secrets;
namespace sh = apps::shell;

static const char* const TOKEN = "ghp_SECRETtokenVALUE0123456789abcdef";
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

static std::string g_fx;
static void serve(const char* url, const std::string& body, int status = 200) {
  static int n = 0;
  const std::string file = "b" + std::to_string(n++) + ".json";
  put("/fx/" + file, body);
  if (!g_fx.empty()) g_fx += ",";
  g_fx += std::string("\"") + url + "\":{\"status\":" + std::to_string(status) + ",\"file\":\"" + file + "\"}";
  put("/fx/fx.json", "{" + g_fx + "}");
  TEST_ASSERT_TRUE(hal::host::net_load_fixtures((g_tmp + "/fx/fx.json").c_str()));
}

static void link_github() {
  TEST_ASSERT_EQUAL((int)secrets::Result::Ok,
                    (int)secrets::acct_put_bearer("acct.github", "GitHub", "api.github.com", TOKEN, 1700000000));
}

void setUp() {
  hal::host::reset_all();
  sys::radio::reset();
  api::set_autojoin(nullptr);
  api::close();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/facct_XXXXXX";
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

static bool run_ship(const char* body) {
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
  const long long v = lua_isnil(api::vm().L, -1) ? -1 : (long long)lua_tointeger(api::vm().L, -1);
  lua_pop(api::vm().L, 1);
  return v;
}
static int g_bool(const char* name) {
  lua_getglobal(api::vm().L, name);
  const int v = lua_isnil(api::vm().L, -1) ? -1 : lua_toboolean(api::vm().L, -1);
  lua_pop(api::vm().L, 1);
  return v;
}

// ---------------- account_header ----------------

void test_header_injected_for_https_listed_host() {
  link_github();
  char h[512];
  TEST_ASSERT_EQUAL(0, api::account_header("github", "https://api.github.com/user", h, sizeof h));
  TEST_ASSERT_EQUAL_STRING((std::string("Authorization: Bearer ") + TOKEN).c_str(), h);
  TEST_ASSERT_EQUAL(0, api::account_header("acct.github", "https://API.GitHub.com:443/search/issues?q=a#x", h, sizeof h));
  TEST_ASSERT_EQUAL(0, api::account_header("github", "https://api.github.com", h, sizeof h));
}

void test_header_refused_for_plain_http_other_host_and_tricks() {
  link_github();
  char h[512];
  const char* bad[] = {"http://api.github.com/user",
                       "https://evil.test/user",
                       "https://api.github.com.evil.test/user",
                       "https://evil.test/api.github.com",
                       "https://api.github.com@evil.test/user",
                       "https://evil.test@api.github.com/user",
                       "https://api.github.com:evil@evil.test/",
                       "https://xapi.github.com/user",
                       "https://github.com/user",
                       "https://api.github.com:99999999/",
                       "https:///user",
                       "ftp://api.github.com/"};
  for (const char* u : bad) {
    memset(h, 'x', sizeof h);
    TEST_ASSERT_EQUAL_MESSAGE(2, api::account_header("github", u, h, sizeof h), u);
    TEST_ASSERT_EQUAL_MESSAGE(0, h[0], u);  // nothing of the token is left in the buffer
  }
}

void test_header_not_linked_and_bad_names() {
  char h[512];
  TEST_ASSERT_EQUAL(1, api::account_header("github", "https://api.github.com/", h, sizeof h));
  link_github();
  TEST_ASSERT_EQUAL(1, api::account_header("gitlab", "https://api.github.com/", h, sizeof h));
  TEST_ASSERT_EQUAL(1, api::account_header("", "https://api.github.com/", h, sizeof h));
  TEST_ASSERT_EQUAL(1, api::account_header("GitHub", "https://api.github.com/", h, sizeof h));
  TEST_ASSERT_EQUAL(1, api::account_header("acct.", "https://api.github.com/", h, sizeof h));
  TEST_ASSERT_EQUAL(1, api::account_header("github", "https://api.github.com/", h, 20));  // buffer too small
}

void test_header_custom_account_header_prefix_and_many_hosts() {
  TEST_ASSERT_EQUAL((int)secrets::Result::Ok,
                    (int)secrets::acct_set("acct.api", "{\"label\":\"X\",\"hosts\":[\"a.test\",\"b.test\"],\"header\":\"X-Api-Key\",\"prefix\":\"\",\"token\":\"k\\\"ey\",\"added\":1}"));
  char h[256];
  TEST_ASSERT_EQUAL(0, api::account_header("api", "https://b.test/x", h, sizeof h));
  TEST_ASSERT_EQUAL_STRING("X-Api-Key: k\"ey", h);
  TEST_ASSERT_EQUAL(2, api::account_header("api", "https://c.test/x", h, sizeof h));
}

void test_header_refuses_control_characters_in_record() {
  // A record Harbor could have written with a newline in the token would split the header: refuse it.
  TEST_ASSERT_EQUAL((int)secrets::Result::Ok,
                    (int)secrets::acct_set("acct.bad", "{\"label\":\"X\",\"hosts\":[\"a.test\"],\"header\":\"Authorization\",\"prefix\":\"Bearer \",\"token\":\"ab\\r\\nX-Evil: 1\",\"added\":1}"));
  char h[256];
  TEST_ASSERT_EQUAL(1, api::account_header("bad", "https://a.test/", h, sizeof h));
  TEST_ASSERT_EQUAL((int)secrets::Result::Ok,
                    (int)secrets::acct_set("acct.bad", "{\"label\":\"X\",\"hosts\":[\"a.test\"],\"header\":\"Bad Name\",\"prefix\":\"\",\"token\":\"t\",\"added\":1}"));
  TEST_ASSERT_EQUAL(1, api::account_header("bad", "https://a.test/", h, sizeof h));
}

void test_header_token_text_inside_other_fields_cannot_confuse_the_parser() {
  // The label contains text that looks like a token field; the real token is the top-level one.
  TEST_ASSERT_EQUAL((int)secrets::Result::Ok,
                    (int)secrets::acct_set("acct.trick", "{\"label\":\"\\\"token\\\":\\\"fake\\\"\",\"hosts\":[\"a.test\"],\"header\":\"Authorization\",\"prefix\":\"Bearer \",\"token\":\"real\",\"added\":1}"));
  char h[256];
  TEST_ASSERT_EQUAL(0, api::account_header("trick", "https://a.test/", h, sizeof h));
  TEST_ASSERT_EQUAL_STRING("Authorization: Bearer real", h);
}

// ---------------- Lua surface ----------------

void test_ship_account_reports_link() {
  TEST_ASSERT_TRUE(run_ship("A = ship.account('github'); B = ship.account('acct.github'); C = ship.account('nope!')"));
  TEST_ASSERT_EQUAL(0, g_bool("A"));
  TEST_ASSERT_EQUAL(0, g_bool("B"));
  TEST_ASSERT_EQUAL(0, g_bool("C"));
  api::close();
  link_github();
  TEST_ASSERT_TRUE(run_ship("A = ship.account('github'); B = ship.account('acct.github'); C = ship.account('gitlab'); D = ship.account('')"));
  TEST_ASSERT_EQUAL(1, g_bool("A"));
  TEST_ASSERT_EQUAL(1, g_bool("B"));
  TEST_ASSERT_EQUAL(0, g_bool("C"));
  TEST_ASSERT_EQUAL(0, g_bool("D"));
}

void test_fetch_account_not_linked() {
  serve("https://api.github.com/user", "{\"login\":\"me\"}");
  TEST_ASSERT_TRUE(run_ship("S, D, E = ship.fetch('https://api.github.com/user', {account='github'})"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("S").c_str());
  TEST_ASSERT_EQUAL_STRING("not linked", g_str("E").c_str());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_fetch_account_host_not_allowed_makes_no_request() {
  link_github();
  serve("https://evil.test/user", "{}");
  serve("http://api.github.com/user", "{}");
  TEST_ASSERT_TRUE(run_ship("S1, D1, E1 = ship.fetch('https://evil.test/user', {account='github'})\n"
                            "S2, D2, E2 = ship.fetch('http://api.github.com/user', {account='github'})"));
  TEST_ASSERT_EQUAL_STRING("host not allowed", g_str("E1").c_str());
  TEST_ASSERT_EQUAL_STRING("host not allowed", g_str("E2").c_str());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
  TEST_ASSERT_FALSE(sys::radio::wifi_up());  // refused before the radio was touched
}

void test_fetch_account_ok_with_pick_and_rows() {
  link_github();
  serve("https://api.github.com/user", "{\"login\":\"me\",\"id\":7,\"extra\":1}");
  serve("https://api.github.com/issues", "[{\"title\":\"a\",\"n\":1},{\"title\":\"b\",\"n\":2}]");
  TEST_ASSERT_TRUE(run_ship("S, D, E = ship.fetch('https://api.github.com/user', {account='github', pick={'login','id'}})\n"
                            "L = D.login; I = D.id\n"
                            "local t = {}\n"
                            "S2, N, E2 = ship.fetch('https://api.github.com/issues', {account='github', rows='.', each=function(r) t[#t+1]=r.title end})\n"
                            "T = table.concat(t, ',')\n"
                            "S3, D3, E3 = ship.fetch('https://api.github.com/user', {account='github'})"));
  TEST_ASSERT_EQUAL(200, g_int("S"));
  TEST_ASSERT_EQUAL_STRING("me", g_str("L").c_str());
  TEST_ASSERT_EQUAL(7, g_int("I"));
  TEST_ASSERT_EQUAL(2, g_int("N"));
  TEST_ASSERT_EQUAL_STRING("a,b", g_str("T").c_str());
  TEST_ASSERT_EQUAL(200, g_int("S3"));
  TEST_ASSERT_EQUAL_STRING("<nil>", g_str("E3").c_str());
  TEST_ASSERT_EQUAL(3, (int)hal::host::net_calls().size());
  // On-device bug (session 1): a GET leaves hdr[0] empty, and the HTTP layer stopped at the first empty slot, so the
  // token in hdr[1] never went out (GitHub then answered 422 to the anonymous @me search). Every call must carry it.
  for (const auto& c : hal::host::net_calls()) {
    bool auth = false;
    for (const auto& h : c.hdrs) auth = auth || h.rfind("Authorization: ", 0) == 0;
    TEST_ASSERT_TRUE_MESSAGE(auth, "the GET carries the account's Authorization header");
  }
}

void test_fetch_account_option_must_be_a_string() {
  link_github();
  TEST_ASSERT_FALSE(run_ship("ship.fetch('https://api.github.com/user', {account=true})"));
  TEST_ASSERT_TRUE(strstr(api::error(), "account") != nullptr);
}

void test_fetch_account_releases_radio() {
  link_github();
  serve("https://api.github.com/user", "{}");
  TEST_ASSERT_TRUE(run_ship("ship.fetch('https://api.github.com/user', {account='github'})"));
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
}

void test_link_requests_connections_and_only_in_press_or_later() {
  TEST_ASSERT_TRUE(run_ship("ship.link('github')"));
  char nm[24] = {0};
  TEST_ASSERT_TRUE(api::take_link(nm, sizeof nm));
  TEST_ASSERT_EQUAL_STRING("github", nm);
  TEST_ASSERT_FALSE(api::take_link(nm, sizeof nm));  // consumed
  api::close();
  put("/ships/l.lua", "function ship.render(ui) end\nfunction ship.launch() ship.link('github') end");
  TEST_ASSERT_FALSE(api::open("/ships/l.lua"));
  TEST_ASSERT_TRUE(strstr(api::error(), "ship.link") != nullptr);
}

// The wiring that does something visible: ship_screen turns a pending ship.link into a pushed Connections screen.
static void open_ship_screen(const char* src) {
  put("/ships/w.lua", src);
  sh::reset();
  lua::ship_screen::set_ship("/ships/w.lua");
  sh::push(&lua::ship_screen::screen);
}

void test_ship_link_from_key_pushes_connections() {
  open_ship_screen("function ship.render(ui) end\nfunction ship.press() ship.link('github') end");
  TEST_ASSERT_TRUE(sh::stack().top() == &lua::ship_screen::screen);
  sh::stack().key(input::Key::Ok, false);
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::shell::connections_screen);
  lua::ship_screen::reset();
}

void test_ship_link_from_later_pushes_connections_on_tick() {
  open_ship_screen("function ship.render(ui) end\nfunction ship.press() ship.later(function() ship.link('github') end) end");
  sh::stack().draw();  // the frame must be on the panel before later() functions run
  sh::stack().key(input::Key::Ok, false);
  TEST_ASSERT_TRUE(sh::stack().top() == &lua::ship_screen::screen);  // later() has not run yet
  sh::stack().draw();
  sh::stack().tick();
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::shell::connections_screen);
  lua::ship_screen::reset();
}

void test_ship_link_from_launch_or_render_pushes_nothing() {
  open_ship_screen("function ship.render(ui) end\nfunction ship.launch() ship.link('github') end");
  TEST_ASSERT_TRUE(sh::stack().top() == &lua::ship_screen::screen);
  sh::stack().draw();
  sh::stack().tick();
  TEST_ASSERT_TRUE(sh::stack().top() == &lua::ship_screen::screen);
  lua::ship_screen::reset();
  open_ship_screen("function ship.render(ui) ship.link('github') end");
  sh::stack().draw();
  sh::stack().tick();
  TEST_ASSERT_TRUE(sh::stack().top() == &lua::ship_screen::screen);
  lua::ship_screen::reset();
}

// ---------------- the token is not in the Lua heap ----------------

namespace {
struct Scan {
  lua_Alloc inner = nullptr;
  void* inner_ud = nullptr;
  std::map<void*, size_t> live;
  int hits = 0;
  size_t seen_free = 0;
};
Scan g_scan;

bool has_token(const void* p, size_t n) {
  const size_t tl = strlen(TOKEN);
  if (n < tl) return false;
  const char* c = static_cast<const char*>(p);
  for (size_t i = 0; i + tl <= n; i++)
    if (memcmp(c + i, TOKEN, tl) == 0) return true;
  return false;
}
void* scan_alloc(void*, void* ptr, size_t osize, size_t nsize) {
  auto it = g_scan.live.find(ptr);
  if (ptr && it != g_scan.live.end()) {  // freed or about to be moved: look at it one last time
    if (has_token(ptr, it->second)) g_scan.hits++;
    g_scan.seen_free++;
    g_scan.live.erase(it);
  }
  void* np = g_scan.inner(g_scan.inner_ud, ptr, osize, nsize);
  if (np && nsize) g_scan.live[np] = nsize;
  return np;
}
}  // namespace

void test_token_never_reaches_the_lua_heap() {
  link_github();
  serve("https://api.github.com/user", "{\"login\":\"me\"}");
  serve("https://api.github.com/big", std::string("[") + "{\"a\":\"x\"}," + "{\"a\":\"y\"}]");
  put("/ships/t.lua",
      "function ship.render(ui) end\n"
      "function ship.press()\n"
      "  for i = 1, 3 do\n"
      "    S, D, E = ship.fetch('https://api.github.com/user', {account='github'})\n"
      "    S2, D2, E2 = ship.fetch('https://api.github.com/user', {account='github', pick={'login'}})\n"
      "    S3, N3 = ship.fetch('https://api.github.com/big', {account='github', rows='.', each=function(r) end})\n"
      "    S4, D4, E4 = ship.fetch('https://evil.test/x', {account='github'})\n"
      "    A = ship.account('github')\n"
      "  end\n"
      "end\n");
  TEST_ASSERT_TRUE(api::open("/ships/t.lua"));
  lua_State* L = api::vm().L;
  g_scan = Scan();
  g_scan.inner = lua_getallocf(L, &g_scan.inner_ud);
  lua_setallocf(L, scan_alloc, nullptr);
  const bool ok = api::press("ok", false);
  lua_gc(L, LUA_GCCOLLECT, 0);
  TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_EQUAL(200, g_int("S"));
  TEST_ASSERT_TRUE(g_scan.seen_free + g_scan.live.size() > 50);  // the scan really watched the heap
  int live_hits = 0;
  for (const auto& kv : g_scan.live)
    if (has_token(kv.first, kv.second)) live_hits++;
  TEST_ASSERT_EQUAL(0, live_hits);
  TEST_ASSERT_EQUAL(0, g_scan.hits);
  // restore the original allocator before close() frees everything through it
  lua_setallocf(L, g_scan.inner, g_scan.inner_ud);
}

void test_scanner_would_catch_a_leak() {  // the scan is not vacuous
  put("/ships/t.lua", "function ship.render(ui) end\nfunction ship.press() LEAK = string.rep('ghp_SECRET', 1) .. 'tokenVALUE0123456789abcdef' end\n");
  TEST_ASSERT_TRUE(api::open("/ships/t.lua"));
  lua_State* L = api::vm().L;
  g_scan = Scan();
  g_scan.inner = lua_getallocf(L, &g_scan.inner_ud);
  lua_setallocf(L, scan_alloc, nullptr);
  TEST_ASSERT_TRUE(api::press("ok", false));
  int live_hits = 0;
  for (const auto& kv : g_scan.live)
    if (has_token(kv.first, kv.second)) live_hits++;
  TEST_ASSERT_TRUE(live_hits >= 1);
  lua_setallocf(L, g_scan.inner, g_scan.inner_ud);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_header_injected_for_https_listed_host);
  RUN_TEST(test_header_refused_for_plain_http_other_host_and_tricks);
  RUN_TEST(test_header_not_linked_and_bad_names);
  RUN_TEST(test_header_custom_account_header_prefix_and_many_hosts);
  RUN_TEST(test_header_refuses_control_characters_in_record);
  RUN_TEST(test_header_token_text_inside_other_fields_cannot_confuse_the_parser);
  RUN_TEST(test_ship_account_reports_link);
  RUN_TEST(test_fetch_account_not_linked);
  RUN_TEST(test_fetch_account_host_not_allowed_makes_no_request);
  RUN_TEST(test_fetch_account_ok_with_pick_and_rows);
  RUN_TEST(test_fetch_account_option_must_be_a_string);
  RUN_TEST(test_fetch_account_releases_radio);
  RUN_TEST(test_link_requests_connections_and_only_in_press_or_later);
  RUN_TEST(test_ship_link_from_key_pushes_connections);
  RUN_TEST(test_ship_link_from_later_pushes_connections_on_tick);
  RUN_TEST(test_ship_link_from_launch_or_render_pushes_nothing);
  RUN_TEST(test_token_never_reaches_the_lua_heap);
  RUN_TEST(test_scanner_would_catch_a_leak);
  return UNITY_END();
}
