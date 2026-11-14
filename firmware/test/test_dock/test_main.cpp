// test_dock (Phase 5, task 5F): catalogue parsing (300 items, validation, 1 MiB cap), staged installs (size + sha256,
// nothing left behind on failure, replace only after verification), the installed-version marker, the api gate and
// the Dock screens (goldens: dock_categories.png, dock_items.png, dock_detail.png, dock_detail_update.png,
// dock_busy.png, dock_nocatalog.png).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

extern "C" {
#include "sha256.h"
}

#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "net/dock_client.h"
#include "sys/fsutil.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "sys/settings.h"

namespace apps::shell {
extern const ui::Screen dock_screen;
int dock_mode();
int dock_category_count();
int dock_item_count();
int dock_selected();
const char* dock_message();
void dock_reset();
}  // namespace apps::shell

namespace sh = apps::shell;
namespace dk = net::dock;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;
static dk::Catalog g_loaded;  // released in tearDown, before the host HAL forgets its PSRAM blocks

// ---------------------------------------------------------------- helpers
static void mkdirs_for(const std::string& full) {
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
}
static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  mkdirs_for(full);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static bool get(const std::string& rel, std::string& out) {
  FILE* f = fopen((g_tmp + rel).c_str(), "rb");
  if (!f) return false;
  char b[4096];
  size_t n;
  out.clear();
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  fclose(f);
  return true;
}
static bool exists(const std::string& rel) {
  struct stat st;
  return stat((g_tmp + rel).c_str(), &st) == 0;
}
static std::string sha_hex(const std::string& s) {
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, (const BYTE*)s.data(), s.size());
  BYTE h[32];
  sha256_final(&c, h);
  char o[65];
  for (int i = 0; i < 32; i++) snprintf(o + 2 * i, 3, "%02x", h[i]);
  return o;
}
static bool ls_cb(void* ctx, const hal::fs::Ent& e) {
  ((std::vector<std::string>*)ctx)->push_back(e.name);
  return true;
}
static bool has_part(const char* dir) {
  std::vector<std::string> v;
  hal::fs::list(dir, ls_cb, &v);
  for (auto& n : v)
    if (n.size() > 5 && n.compare(n.size() - 5, 5, ".part") == 0) return true;
  return false;
}

// fixtures: URL -> served bytes
struct Fx {
  std::string url, body;
  int status;
};
static std::vector<Fx> g_fx;
static void fx_add(const std::string& url, const std::string& body, int status = 200) {
  for (auto& f : g_fx)
    if (f.url == url) {
      f.body = body;
      f.status = status;
      return;
    }
  g_fx.push_back({url, body, status});
}
static void fx_flush() {
  std::string js = "{";
  for (size_t i = 0; i < g_fx.size(); i++) {
    char name[32];
    snprintf(name, sizeof name, "/fx/f%zu.bin", i);
    put(name, g_fx[i].body);
    char buf[64];
    snprintf(buf, sizeof buf, "\"status\":%d,\"file\":\"f%zu.bin\"", g_fx[i].status, i);
    js += (i ? "," : "") + std::string("\"") + g_fx[i].url + "\":{" + buf + "}";
  }
  js += "}";
  put("/fx/fixtures.json", js);
  TEST_ASSERT_TRUE(hal::host::net_load_fixtures((g_tmp + "/fx/fixtures.json").c_str()));
}

static const char* BASE = "https://dock.test/dock/";
static const char* CATALOG_URL = "https://dock.test/dock/catalog.json";

static std::string jstr(const std::string& s) { return "\"" + s + "\""; }
// One ship/book item. `content` is registered as the served file (at BASE + path or the given absolute url).
static std::string item(const char* id, const char* kind, const char* title, const char* summary, const char* author,
                        const char* version, int api, const char* tags, const std::string& content,
                        const char* path, const char* url = nullptr, const std::string& assets = "") {
  char buf[1400];
  snprintf(buf, sizeof buf,
           "{\"id\":\"%s\",\"kind\":\"%s\",\"title\":\"%s\",\"summary\":\"%s\",\"author\":\"%s\",\"version\":\"%s\","
           "\"api\":%d,\"tags\":[%s],%s,\"size\":%zu,\"sha256\":\"%s\"%s}",
           id, kind, title, summary, author, version, api, tags,
           url ? (std::string("\"url\":") + jstr(url)).c_str() : (std::string("\"path\":") + jstr(path)).c_str(),
           content.size(), sha_hex(content).c_str(), assets.empty() ? "" : (",\"assets\":[" + assets + "]").c_str());
  fx_add(url ? url : std::string(BASE) + path, content);
  return buf;
}
static std::string asset(const char* path, const std::string& content) {
  char buf[300];
  snprintf(buf, sizeof buf, "{\"path\":\"%s\",\"size\":%zu,\"sha256\":\"%s\"}", path, content.size(), sha_hex(content).c_str());
  fx_add(std::string(BASE) + path, content);
  return buf;
}
static std::string catalog(const std::vector<std::string>& items, int dock = 1) {
  std::string o = "{\"dock\":" + std::to_string(dock) + ",\"updated\":\"2026-11-13T00:00:00Z\",\"base\":\"" + BASE + "\",\"items\":[";
  for (size_t i = 0; i < items.size(); i++) o += (i ? "," : "") + items[i];
  return o + "]}";
}

static const std::string SNAKE_V1 = "-- @ship Snake\n-- @api 1\nship.render = function() end\n-- v1\n";
static const std::string SNAKE_V2 = "-- @ship Snake\n-- @api 1\nship.render = function() end\n-- v2 with more\n";
static const std::string ART = std::string("SBM1") + std::string(60, '\x55');

// A realistic six-item catalogue for the screen tests.
static std::string demo_catalog(const std::string& snake = SNAKE_V1, const char* snake_ver = "1.0.0") {
  std::vector<std::string> it;
  it.push_back(item("snake", "ship", "Snake", "Classic snake on a dot grid. Arrows steer, OK pauses.", "Shipwright", snake_ver, 1,
                    "\"game\",\"arcade\"", snake, "ships/snake.lua", nullptr, asset("art/snake.sbm", ART)));
  it.push_back(item("blackjack", "ship", "Blackjack", "Beat the dealer to 21.", "Shipwright", "1.2.0", 1, "\"game\",\"cards\"",
                    "-- @ship Blackjack\n-- @api 1\nship.render = function() end\n", "ships/blackjack.lua"));
  it.push_back(item("pg1342", "book", "Pride and Prejudice", "Jane Austen's comedy of manners, from Project Gutenberg.", "Jane Austen",
                    "1", 1, "\"book\"", std::string(2000, 'b'), "", "https://books.test/pg1342.epub"));
  it.push_back(item("clock2", "ship", "Pocket Clock", "A big clock with the date.", "Anon", "0.3.0", 1, "\"tool\"",
                    "-- @ship Pocket Clock\n-- @api 1\nship.render = function() end\n", "ships/clock2.lua"));
  it.push_back(item("future", "ship", "From The Future", "Needs a newer Shipwright than this one.", "Anon", "9.0.0", 2, "\"tool\"",
                    "-- @ship Future\n-- @api 2\nship.render = function() end\n", "ships/future.lua"));
  it.push_back(item("untagged", "ship", "Untagged Thing", "No tags at all.", "", "1.0.0", 1, "",
                    "-- @ship Untagged\n-- @api 1\nship.render = function() end\n", "ships/untagged.lua"));
  return catalog(it);
}

static void join_wifi() {
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
}
static void use_catalog(const std::string& cat) {
  fx_add(CATALOG_URL, cat);
  fx_flush();
}

void setUp() {
  hal::host::reset_all();
  sys::radio::reset();
  sys::settings::reset();
  sys::settings::set_str("dock_url", "https://dock.test/dock/");
  sh::dock_reset();
  sh::reset();
  g_fx.clear();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/dock_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}
void tearDown() {
  sh::dock_reset();
  g_loaded.release();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
}

// ---- goldens ----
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
static void write_file(const std::string& p, const Bytes& b) {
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
    write_file(path, now);
    return;
  }
  Bytes want;
  if (!read_file(path, want)) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

// ---------------------------------------------------------------- catalogue parsing
void test_300_item_catalogue() {
  const char* tags[] = {"game", "book", "tool", "weather", "clock", "news"};
  std::vector<std::string> v;
  for (int i = 0; i < 300; i++) {
    char id[16], title[32], path[48];
    snprintf(id, sizeof id, "item%03d", i);
    snprintf(title, sizeof title, "Item number %d", 299 - i);
    snprintf(path, sizeof path, "ships/item%03d.lua", i);
    char tg[48];
    snprintf(tg, sizeof tg, "\"%s\",\"extra\"", tags[i % 6]);
    std::string content = "-- ship " + std::to_string(i) + "\n";
    char js[900];
    snprintf(js, sizeof js,
             "{\"id\":\"%s\",\"kind\":\"ship\",\"title\":\"%s\",\"summary\":\"s\",\"author\":\"a\",\"version\":\"1.0.%d\",\"api\":1,"
             "\"tags\":[%s],\"accounts\":[],\"path\":\"%s\",\"size\":%zu,\"sha256\":\"%s\"}",
             id, title, i, tg, path, content.size(), sha_hex(content).c_str());
    v.push_back(js);
  }
  const std::string c = catalog(v);
  dk::Catalog cat;
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::parse_copy(cat, c.data(), c.size()));
  TEST_ASSERT_EQUAL(300, cat.n_items);
  TEST_ASSERT_EQUAL(0, cat.skipped);
  TEST_ASSERT_EQUAL_STRING("item000", cat.items[0].id);
  TEST_ASSERT_EQUAL_STRING("game", cat.items[0].tag);
  TEST_ASSERT_EQUAL_STRING("item299", cat.items[299].id);
  TEST_ASSERT_EQUAL_STRING(BASE, cat.base);
  // the screen groups them by first tag, A-Z
  use_catalog(c);
  join_wifi();
  sh::dock_screen.enter();
  sh::dock_screen.draw();
  sh::dock_screen.tick();  // first visit fetches
  TEST_ASSERT_EQUAL(0, sh::dock_mode());
  TEST_ASSERT_EQUAL(6, sh::dock_category_count());
  sh::dock_screen.leave();
}

void test_validation_skips_bad_items() {
  const std::string good = std::string("\"size\":10,\"sha256\":\"") + std::string(64, 'a') + "\"";
  const std::string c =
      "{\"dock\":1,\"base\":\"https://x.test/d/\",\"items\":["
      "{\"id\":\"ok\",\"kind\":\"ship\",\"title\":\"Fine\",\"version\":\"1\",\"path\":\"ships/ok.lua\"," + good + "},"
      "{\"id\":\"../evil\",\"kind\":\"ship\",\"title\":\"x\",\"version\":\"1\",\"path\":\"ships/e.lua\"," + good + "},"
      "{\"id\":\"badsha\",\"kind\":\"ship\",\"title\":\"x\",\"version\":\"1\",\"path\":\"p\",\"size\":10,\"sha256\":\"zz\"},"
      "{\"id\":\"zero\",\"kind\":\"ship\",\"title\":\"x\",\"version\":\"1\",\"path\":\"p\",\"size\":0,\"sha256\":\"" + std::string(64, 'a') + "\"},"
      "{\"id\":\"big\",\"kind\":\"ship\",\"title\":\"x\",\"version\":\"1\",\"path\":\"p\",\"size\":200000,\"sha256\":\"" + std::string(64, 'a') + "\"},"
      "{\"id\":\"kind\",\"kind\":\"zip\",\"title\":\"x\",\"version\":\"1\",\"path\":\"p\"," + good + "},"
      "{\"id\":\"ok\",\"kind\":\"ship\",\"title\":\"Dup\",\"version\":\"1\",\"path\":\"p\"," + good + "},"
      "{\"id\":\"nopath\",\"kind\":\"ship\",\"title\":\"x\",\"version\":\"1\"," + good + "},"
      "{\"id\":\"newer\",\"kind\":\"ship\",\"title\":\"N\",\"version\":\"1\",\"api\":2,\"path\":\"p\"," + good + "},"
      "{\"id\":\"esc\",\"kind\":\"ship\",\"title\":\"Caf\\u00e9 \\\"Q\\\" \\ud83d\\ude00\",\"version\":\"1\",\"path\":\"p\",\"unknown\":{\"a\":[1,2,{\"b\":null}]}," + good + "},"
      "42,"
      "{\"id\":\"upper\",\"kind\":\"art\",\"title\":\"Art\",\"version\":\"1\",\"path\":\"art/a.sbm\",\"size\":10,\"sha256\":\"" + std::string(64, 'A') + "\"}"
      "]}";
  dk::Catalog cat;
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::parse_copy(cat, c.data(), c.size()));
  TEST_ASSERT_EQUAL(4, cat.n_items);  // ok, newer, esc, upper
  TEST_ASSERT_EQUAL(8, cat.skipped);
  TEST_ASSERT_EQUAL_STRING("ok", cat.items[0].id);
  TEST_ASSERT_EQUAL(2, cat.items[1].api);
  TEST_ASSERT_TRUE(dk::needs_newer_os(cat.items[1]));
  TEST_ASSERT_EQUAL_STRING("Caf\xC3\xA9 \"Q\" \xF0\x9F\x98\x80", cat.items[2].title);
  TEST_ASSERT_EQUAL_STRING("other", cat.items[0].tag);
  TEST_ASSERT_EQUAL_STRING(std::string(64, 'a').c_str(), cat.items[3].sha);  // lower-cased
}

void test_bad_catalogues_refused() {
  dk::Catalog cat;
  const std::string a = "{\"dock\":2,\"items\":[]}";
  TEST_ASSERT_EQUAL(dk::Err::BadFormat, dk::parse_copy(cat, a.data(), a.size()));
  const std::string b = "{\"items\":[]}";
  TEST_ASSERT_EQUAL(dk::Err::BadFormat, dk::parse_copy(cat, b.data(), b.size()));
  const std::string c = "{\"dock\":1}";
  TEST_ASSERT_EQUAL(dk::Err::BadFormat, dk::parse_copy(cat, c.data(), c.size()));
  const std::string d = "{\"dock\":1,\"items\":[}";
  TEST_ASSERT_EQUAL(dk::Err::BadJson, dk::parse_copy(cat, d.data(), d.size()));
  const std::string e = "{\"dock\":1,\"items\":[]} trailing";
  TEST_ASSERT_EQUAL(dk::Err::BadJson, dk::parse_copy(cat, e.data(), e.size()));
  TEST_ASSERT_EQUAL(dk::Err::BadJson, dk::parse_copy(cat, "", 0));
  const std::string f = "{\"dock\":1,\"items\":[\"unterminated]}";
  TEST_ASSERT_EQUAL(dk::Err::BadJson, dk::parse_copy(cat, f.data(), f.size()));
  TEST_ASSERT_FALSE(cat.loaded());
}

void test_catalogue_over_1mib_refused() {
  // parse level
  std::string big(dk::kMaxCatalogBytes + 1, ' ');
  dk::Catalog cat;
  TEST_ASSERT_EQUAL(dk::Err::TooLarge, dk::parse_copy(cat, big.data(), big.size()));
  // exactly 1 MiB (padded with blanks) is fine
  std::string ok = "{\"dock\":1,\"items\":[]}";
  ok.resize(dk::kMaxCatalogBytes, ' ');
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::parse_copy(cat, ok.data(), ok.size()));
  // transport level: the body is cut at the cap and refused
  std::string over = "{\"dock\":1,\"items\":[]}";
  over.resize(dk::kMaxCatalogBytes + 1, ' ');
  fx_add(CATALOG_URL, over);
  fx_flush();
  join_wifi();
  int st = 0;
  TEST_ASSERT_EQUAL(dk::Err::TooLarge, dk::fetch(CATALOG_URL, cat, &st));
  TEST_ASSERT_FALSE(exists("/cache/dock/catalog.json"));
  // and the screen says so
  sh::dock_screen.enter();
  sh::dock_screen.draw();
  sh::dock_screen.tick();
  TEST_ASSERT_EQUAL_STRING("Catalogue too large", sh::dock_message());
  sh::dock_screen.leave();
}

void test_fetch_caches_and_reloads() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog cat;
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::fetch(CATALOG_URL, cat));
  TEST_ASSERT_EQUAL(6, cat.n_items);
  TEST_ASSERT_TRUE(exists("/cache/dock/catalog.json"));
  TEST_ASSERT_FALSE(exists("/cache/dock/catalog.part"));
  dk::Catalog again;
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::load_cached(again));
  TEST_ASSERT_EQUAL(6, again.n_items);
  // a bad document does not replace the cache
  fx_add(CATALOG_URL, "{not json");
  fx_flush();
  TEST_ASSERT_EQUAL(dk::Err::BadJson, dk::fetch(CATALOG_URL, cat));
  TEST_ASSERT_FALSE(exists("/cache/dock/catalog.part"));
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::load_cached(again));
  fx_add(CATALOG_URL, "", 503);
  fx_flush();
  int st = 0;
  TEST_ASSERT_EQUAL(dk::Err::Http, dk::fetch(CATALOG_URL, cat, &st));
  TEST_ASSERT_EQUAL(503, st);
  TEST_ASSERT_EQUAL(dk::Err::Offline, dk::fetch("https://other.test/x.json", cat));
  TEST_ASSERT_EQUAL(dk::Err::Offline, dk::fetch("ftp://dock.test/x.json", cat));
}

void test_catalog_url_setting() {
  char u[300];
  sys::settings::reset();
  dk::catalog_url(u, sizeof u);
  TEST_ASSERT_EQUAL_STRING("https://sksenapati007.github.io/shipwright-harbor/dock/catalog.json", u);
  sys::settings::set_str("dock_url", "https://me.test/stuff");
  dk::catalog_url(u, sizeof u);
  TEST_ASSERT_EQUAL_STRING("https://me.test/stuff/catalog.json", u);
  sys::settings::set_str("dock_url", "https://me.test/x/list.json");
  dk::catalog_url(u, sizeof u);
  TEST_ASSERT_EQUAL_STRING("https://me.test/x/list.json", u);
}

// ---------------------------------------------------------------- installs
static dk::Catalog* load(const std::string& cat) {
  dk::Catalog& c = g_loaded;
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::parse_copy(c, cat.data(), cat.size()));
  return &c;
}
static const dk::Item* find(const dk::Catalog* c, const char* id) {
  for (int i = 0; i < c->n_items; i++)
    if (!strcmp(c->items[i].id, id)) return &c->items[i];
  TEST_FAIL_MESSAGE("item not found");
  return nullptr;
}

void test_install_ship_with_art() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  const dk::Item* it = find(c, "snake");
  TEST_ASSERT_EQUAL(dk::State::New, dk::state_of(*it));
  TEST_ASSERT_EQUAL(dk::InstallErr::Ok, dk::install(*c, *it));
  std::string got;
  TEST_ASSERT_TRUE(get("/ships/snake.lua", got));
  TEST_ASSERT_EQUAL_STRING(SNAKE_V1.c_str(), got.c_str());
  TEST_ASSERT_TRUE(get("/ships/art/snake.sbm", got));
  TEST_ASSERT_TRUE(got == ART);
  TEST_ASSERT_FALSE(has_part("/ships"));
  TEST_ASSERT_FALSE(has_part("/ships/art"));
  char v[32];
  TEST_ASSERT_TRUE(dk::installed_version("snake", v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("1.0.0", v);
  TEST_ASSERT_EQUAL(dk::State::Installed, dk::state_of(*it));
}

void test_install_book_goes_to_books() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  TEST_ASSERT_EQUAL(dk::InstallErr::Ok, dk::install(*c, *find(c, "pg1342")));
  std::string got;
  TEST_ASSERT_TRUE(get("/books/pg1342.epub", got));
  TEST_ASSERT_EQUAL(2000, (int)got.size());
}

void test_size_mismatch_leaves_nothing() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  fx_add(std::string(BASE) + "ships/clock2.lua", "-- short\n");  // served size differs from the catalogue
  fx_flush();
  const dk::Item* it = find(c, "clock2");
  TEST_ASSERT_EQUAL(dk::InstallErr::SizeMismatch, dk::install(*c, *it));
  TEST_ASSERT_FALSE(exists("/ships/clock2.lua"));
  TEST_ASSERT_FALSE(has_part("/ships"));
  char mv[32];
  TEST_ASSERT_FALSE(dk::installed_version("clock2", mv, sizeof mv));
  // longer than declared
  fx_add(std::string(BASE) + "ships/clock2.lua", std::string(it->size + 50, 'x'));
  fx_flush();
  TEST_ASSERT_EQUAL(dk::InstallErr::SizeMismatch, dk::install(*c, *it));
  TEST_ASSERT_FALSE(exists("/ships/clock2.lua"));
  TEST_ASSERT_FALSE(has_part("/ships"));
}

void test_hash_mismatch_keeps_old_file() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  put("/ships/clock2.lua", "-- my own edit\n");
  std::string wrong = "-- @ship Pocket Clock\n-- @api 1\nship.render = function() end\n";
  wrong[3] = 'X';  // same size, other bytes
  fx_add(std::string(BASE) + "ships/clock2.lua", wrong);
  fx_flush();
  TEST_ASSERT_EQUAL(dk::InstallErr::HashMismatch, dk::install(*c, *find(c, "clock2")));
  std::string got;
  TEST_ASSERT_TRUE(get("/ships/clock2.lua", got));
  TEST_ASSERT_EQUAL_STRING("-- my own edit\n", got.c_str());  // replaced only after verification
  TEST_ASSERT_FALSE(has_part("/ships"));
}

void test_art_failure_installs_no_ship() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  std::string bad = ART;
  bad[10] = 'Z';
  fx_add(std::string(BASE) + "art/snake.sbm", bad);
  fx_flush();
  TEST_ASSERT_EQUAL(dk::InstallErr::HashMismatch, dk::install(*c, *find(c, "snake")));
  TEST_ASSERT_FALSE(exists("/ships/snake.lua"));
  TEST_ASSERT_FALSE(exists("/ships/art/snake.sbm"));
  TEST_ASSERT_FALSE(has_part("/ships"));
  TEST_ASSERT_FALSE(has_part("/ships/art"));
}

void test_first_asset_failure_with_two_assets_cleans_up() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  fx_add(std::string(BASE) + "ships/snake.lua", "gone", 500);  // the first download fails, the art is never reached
  fx_flush();
  TEST_ASSERT_EQUAL(dk::InstallErr::Network, dk::install(*c, *find(c, "snake")));
  TEST_ASSERT_FALSE(exists("/ships/snake.lua"));
  TEST_ASSERT_FALSE(exists("/ships/art/snake.sbm"));
  TEST_ASSERT_FALSE(has_part("/ships"));
  TEST_ASSERT_FALSE(has_part("/ships/art"));
}

void test_http_error_and_offline() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  fx_add(std::string(BASE) + "ships/clock2.lua", "gone", 404);
  fx_flush();
  int st = 0;
  TEST_ASSERT_EQUAL(dk::InstallErr::Network, dk::install(*c, *find(c, "clock2"), nullptr, nullptr, &st));
  TEST_ASSERT_EQUAL(404, st);
  TEST_ASSERT_FALSE(exists("/ships/clock2.lua"));
  TEST_ASSERT_FALSE(has_part("/ships"));
}

void test_api_above_one_refused_without_traffic() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  hal::host::net_set_live(false);
  const size_t before = hal::host::net_calls().size();
  TEST_ASSERT_EQUAL(dk::InstallErr::ApiTooNew, dk::install(*c, *find(c, "future")));
  TEST_ASSERT_EQUAL(before, hal::host::net_calls().size());
  TEST_ASSERT_FALSE(exists("/ships/future.lua"));
}

void test_unsafe_items_refused() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  dk::Item bad = *find(c, "clock2");
  const size_t before = hal::host::net_calls().size();
  bad.id = "../etc";
  TEST_ASSERT_EQUAL(dk::InstallErr::BadItem, dk::install(*c, bad));
  bad = *find(c, "pg1342");
  bad.url = "https://books.test/run.exe";
  TEST_ASSERT_EQUAL(dk::InstallErr::BadItem, dk::install(*c, bad));
  bad.url = "file:///etc/passwd";
  TEST_ASSERT_EQUAL(dk::InstallErr::BadItem, dk::install(*c, bad));
  // asset names are restricted to a plain *.sbm file name
  dk::Asset evil[1];
  evil[0].path = "art/../../evil.lua";
  evil[0].size = 4;
  memcpy(evil[0].sha, std::string(64, 'a').c_str(), 65);
  dk::Catalog cc;
  const std::string one = demo_catalog();
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::parse_copy(cc, one.data(), one.size()));
  cc.assets[0] = evil[0];
  TEST_ASSERT_EQUAL(dk::InstallErr::BadItem, dk::install(cc, *find(&cc, "snake")));
  TEST_ASSERT_EQUAL(before, hal::host::net_calls().size());
  TEST_ASSERT_FALSE(exists("/evil.lua"));
}

void test_update_marker_and_versions() {
  use_catalog(demo_catalog());
  join_wifi();
  dk::Catalog* c = load(demo_catalog());
  TEST_ASSERT_EQUAL(dk::InstallErr::Ok, dk::install(*c, *find(c, "snake")));
  TEST_ASSERT_EQUAL(dk::State::Installed, dk::state_of(*find(c, "snake")));
  // the catalogue moves on to 1.1.0
  const std::string v2 = demo_catalog(SNAKE_V2, "1.1.0");
  dk::Catalog c2;
  TEST_ASSERT_EQUAL(dk::Err::Ok, dk::parse_copy(c2, v2.data(), v2.size()));
  fx_flush();
  TEST_ASSERT_EQUAL(dk::State::Update, dk::state_of(*find(&c2, "snake")));
  TEST_ASSERT_EQUAL_STRING("update", dk::state_label(dk::State::Update));
  TEST_ASSERT_EQUAL(dk::InstallErr::Ok, dk::install(c2, *find(&c2, "snake")));
  std::string got;
  TEST_ASSERT_TRUE(get("/ships/snake.lua", got));
  TEST_ASSERT_TRUE(got == SNAKE_V2);
  TEST_ASSERT_EQUAL(dk::State::Installed, dk::state_of(*find(&c2, "snake")));
  // another item's marker survives
  TEST_ASSERT_EQUAL(dk::InstallErr::Ok, dk::install(c2, *find(&c2, "blackjack")));
  char v[32];
  TEST_ASSERT_TRUE(dk::installed_version("snake", v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("1.1.0", v);
  TEST_ASSERT_TRUE(dk::installed_version("blackjack", v, sizeof v));
  // a file deleted by hand is "new" again
  remove((g_tmp + "/ships/snake.lua").c_str());
  TEST_ASSERT_EQUAL(dk::State::New, dk::state_of(*find(&c2, "snake")));
  // dotted compare
  TEST_ASSERT_TRUE(dk::version_cmp("1.10.0", "1.9.9") > 0);
  TEST_ASSERT_TRUE(dk::version_cmp("1.0", "1.0.0") < 0);
  TEST_ASSERT_EQUAL(0, dk::version_cmp("2.0.1", "2.0.1"));
  TEST_ASSERT_TRUE(dk::version_cmp("1", "2") < 0);
}

// ---------------------------------------------------------------- screens
static void press(Key k) { sh::dock_screen.key(k, false); }
static void settle() {  // draw the busy frame, then let the job run
  sh::dock_screen.draw();
  sh::dock_screen.tick();
}

void test_screen_categories_items_detail() {
  use_catalog(demo_catalog());
  join_wifi();
  sh::push(&sh::home_screen);
  sh::push(&sh::dock_screen);
  TEST_ASSERT_EQUAL(3, sh::dock_mode());  // first visit: fetching
  sh::dock_screen.draw();
  check_golden("dock_busy");
  sh::dock_screen.tick();
  TEST_ASSERT_EQUAL(0, sh::dock_mode());
  TEST_ASSERT_EQUAL(4, sh::dock_category_count());  // Book, Game, Other, Tool
  sh::dock_screen.draw();
  check_golden("dock_categories");
  // Book, Games (2), Other, Tool
  press(Key::Right);
  press(Key::Ok);
  TEST_ASSERT_EQUAL(1, sh::dock_mode());
  TEST_ASSERT_EQUAL(2, sh::dock_item_count());
  sh::dock_screen.draw();
  check_golden("dock_items");
  press(Key::Ok);  // Blackjack (A-Z)
  TEST_ASSERT_EQUAL(2, sh::dock_mode());
  sh::dock_screen.draw();
  check_golden("dock_detail");
  press(Key::Back);
  TEST_ASSERT_EQUAL(1, sh::dock_mode());
  press(Key::Back);
  TEST_ASSERT_EQUAL(0, sh::dock_mode());
  TEST_ASSERT_EQUAL(1, sh::dock_selected());  // remembered
  press(Key::Back);                           // leaves the Dock
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_screen_install_and_update() {
  use_catalog(demo_catalog());
  join_wifi();
  sh::push(&sh::home_screen);
  sh::push(&sh::dock_screen);
  settle();
  press(Key::Right);
  press(Key::Ok);   // Games
  press(Key::Right);
  press(Key::Ok);   // Snake
  TEST_ASSERT_EQUAL(2, sh::dock_mode());
  press(Key::Ok);   // install
  TEST_ASSERT_EQUAL(3, sh::dock_mode());
  settle();
  TEST_ASSERT_EQUAL(2, sh::dock_mode());
  TEST_ASSERT_EQUAL_STRING("Installed", sh::dock_message());
  TEST_ASSERT_TRUE(exists("/ships/snake.lua"));
  sh::dock_screen.draw();
  check_golden("dock_detail_installed");
  press(Key::Back);
  sh::dock_screen.draw();  // the row now says "installed"
  check_golden("dock_items_installed");
  // the catalogue gains 1.1.0: refresh shows "update"
  fx_add(CATALOG_URL, demo_catalog(SNAKE_V2, "1.1.0"));
  fx_flush();
  press(Key::Back);
  press(Key::Left);
  press(Key::Left);  // wraps to "Refresh catalogue"
  TEST_ASSERT_EQUAL(4, sh::dock_selected());
  press(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL(0, sh::dock_mode());
  press(Key::Right);
  press(Key::Right);  // Games is row 1: Right from Book(0) went to Game(1) earlier; selection reset to 0 after refresh
  press(Key::Left);
  press(Key::Ok);
  press(Key::Right);
  press(Key::Ok);
  TEST_ASSERT_EQUAL(2, sh::dock_mode());
  sh::dock_screen.draw();
  check_golden("dock_detail_update");
}

void test_screen_api_too_new() {
  use_catalog(demo_catalog());
  join_wifi();
  sh::push(&sh::home_screen);
  sh::push(&sh::dock_screen);
  settle();
  press(Key::Left);  // Refresh
  press(Key::Left);  // Tool
  press(Key::Ok);
  press(Key::Ok);    // "From The Future" sorts before "Pocket Clock"
  TEST_ASSERT_EQUAL(2, sh::dock_mode());
  press(Key::Ok);
  TEST_ASSERT_EQUAL(2, sh::dock_mode());  // no install started
  TEST_ASSERT_EQUAL_STRING("Needs a newer Shipwright", sh::dock_message());
  sh::dock_screen.draw();
  check_golden("dock_detail_newer");
  TEST_ASSERT_FALSE(exists("/ships/future.lua"));
}

static hal::net::Ap home_ap() {
  hal::net::Ap a{};
  strncpy(a.ssid, "home", 32);
  a.rssi = -50;
  return a;
}

void test_screen_autojoins_remembered_network_on_refresh() {
  use_catalog(demo_catalog());
  hal::host::net_set_aps({home_ap()});
  TEST_ASSERT_EQUAL((int)sys::secrets::Result::Ok, (int)sys::secrets::wifi_save("home", "password123"));
  TEST_ASSERT_FALSE(hal::net::joined());
  sh::push(&sh::home_screen);
  sh::push(&sh::dock_screen);
  settle();
  press(Key::Ok);  // Refresh
  settle();
  TEST_ASSERT_TRUE(hal::net::joined());
  TEST_ASSERT_EQUAL(4, sh::dock_category_count());
}

void test_screen_not_connected_and_offline_cache() {
  // no Wi-Fi: first visit explains
  sh::push(&sh::home_screen);
  sh::push(&sh::dock_screen);
  settle();
  TEST_ASSERT_EQUAL(0, sh::dock_mode());
  TEST_ASSERT_EQUAL_STRING("Not connected to Wi-Fi", sh::dock_message());
  sh::dock_screen.draw();
  check_golden("dock_nocatalog");
  // fetch once while joined, leave, come back offline: the saved list shows
  use_catalog(demo_catalog());
  join_wifi();
  press(Key::Ok);  // the only row: Refresh
  settle();
  TEST_ASSERT_EQUAL(4, sh::dock_category_count());
  press(Key::Back);
  hal::net::wifi_off();
  sh::push(&sh::dock_screen);
  TEST_ASSERT_EQUAL(0, sh::dock_mode());  // straight from the cache, no fetch
  TEST_ASSERT_EQUAL(4, sh::dock_category_count());
}

void test_screen_no_card() {
  hal::fs::unmount();
  sh::push(&sh::home_screen);
  sh::push(&sh::dock_screen);
  TEST_ASSERT_EQUAL(0, sh::dock_mode());
  TEST_ASSERT_EQUAL_STRING("Insert a card to use the Dock", sh::dock_message());
  press(Key::Ok);  // Refresh does nothing useful without a card, but must not crash
  settle();
  TEST_ASSERT_EQUAL_STRING("Insert a card to use the Dock", sh::dock_message());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_300_item_catalogue);
  RUN_TEST(test_validation_skips_bad_items);
  RUN_TEST(test_bad_catalogues_refused);
  RUN_TEST(test_catalogue_over_1mib_refused);
  RUN_TEST(test_fetch_caches_and_reloads);
  RUN_TEST(test_catalog_url_setting);
  RUN_TEST(test_install_ship_with_art);
  RUN_TEST(test_install_book_goes_to_books);
  RUN_TEST(test_size_mismatch_leaves_nothing);
  RUN_TEST(test_hash_mismatch_keeps_old_file);
  RUN_TEST(test_art_failure_installs_no_ship);
  RUN_TEST(test_first_asset_failure_with_two_assets_cleans_up);
  RUN_TEST(test_http_error_and_offline);
  RUN_TEST(test_api_above_one_refused_without_traffic);
  RUN_TEST(test_unsafe_items_refused);
  RUN_TEST(test_update_marker_and_versions);
  RUN_TEST(test_screen_categories_items_detail);
  RUN_TEST(test_screen_install_and_update);
  RUN_TEST(test_screen_api_too_new);
  RUN_TEST(test_screen_autojoins_remembered_network_on_refresh);
  RUN_TEST(test_screen_not_connected_and_offline_cache);
  RUN_TEST(test_screen_no_card);
  return UNITY_END();
}
