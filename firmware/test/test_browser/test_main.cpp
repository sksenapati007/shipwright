// test_browser (Phase 5, task 5D): the browser app through the shell loop on the host HAL, fixture pages served by the
// host net HAL (test/fixtures/web/fixtures.json). Bookmarks to page golden; Ok opens the link list; follow; back
// history; reopening offline serves the cache; /cache/web/index.txt updated; URL / search entry with the search
// template. Goldens: test/golden/browser_*.png (UPDATE_GOLDEN=1 rewrites).
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/browser.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/net.h"
#include "hal/power.h"
#include "net/http_util.h"
#include "sys/fsutil.h"
#include "sys/otadata.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "sys/sleep.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

typedef std::vector<uint8_t> Bytes;
namespace H = hal::host;
namespace sh = apps::shell;
namespace bw = apps::browser;
using apps::Flow;
using hal::display::Mode;

static std::string g_tmp, g_sd;

// ---- fixture images and otadata (same construction as test_boot) ----
static Bytes build_image(int markers) {
  Bytes seg;
  for (int i = 0; i < 300; i++) seg.push_back((uint8_t)(i * 7 + 3));
  std::string tag = SHIPWRIGHT_BOARD_TAG;
  for (int m = 0; m < markers; m++) {
    seg.push_back('.');
    seg.insert(seg.end(), tag.begin(), tag.end());
    seg.push_back(0);
  }
  while (seg.size() % 4) seg.push_back(0);
  Bytes img(24, 0);
  img[0] = 0xE9;
  img[1] = 1;
  img[12] = 9;
  img[23] = 1;
  uint32_t load = 0x3C010020, len = (uint32_t)seg.size();
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(load >> (8 * i)));
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(len >> (8 * i)));
  img.insert(img.end(), seg.begin(), seg.end());
  uint8_t x = 0xEF;
  for (uint8_t b : seg) x ^= b;
  while ((img.size() & 15) != 15) img.push_back(0);
  img.push_back(x);
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, img.data(), img.size());
  uint8_t h[32];
  sha256_final(&c, h);
  img.insert(img.end(), h, h + 32);
  return img;
}
static void write_file(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}

// Running Shipwright in app1 (seq 6 selects bank 1), CrossPoint-like image in app0 when `other_valid`.
static void setup_banks(bool other_valid) {
  write_file(g_tmp + "/app1.bin", build_image(1));
  if (other_valid) write_file(g_tmp + "/app0.bin", build_image(0));
  else remove((g_tmp + "/app0.bin").c_str());
  Bytes od(0x2000, 0xFF);
  uint8_t e[32];
  sys::otadata::make_entry(6, sys::otadata::New, e);
  memcpy(od.data() + 0x1000, e, 32);
  write_file(g_tmp + "/otadata.bin", od);
  H::ota_set_running(1);
}

// ---- fixtures ----
static void copy_file(const std::string& from, const std::string& to) {
  FILE* a = fopen(from.c_str(), "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(a, from.c_str());
  FILE* b = fopen(to.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(b);
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, n, b);
  fclose(a);
  fclose(b);
}

// ---- goldens (same scheme as test_shell) ----
static void write_bytes(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static bool read_bytes(const std::string& p, Bytes& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[4096];
  size_t n;
  out.clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
  fclose(f);
  return true;
}
static Bytes encode_screen() {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes out(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, out.data(), out.size());
  TEST_ASSERT_TRUE(n > 0);
  out.resize(n);
  return out;
}
static void check_golden(const char* name) {
  Bytes now = encode_screen();
  std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_bytes(path, now);
    return;
  }
  Bytes want;
  if (!read_bytes(path, want)) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

// ---- driving the shell ----
static void step(int n = 1) {
  for (int i = 0; i < n; i++) {
    TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::loop_once());
    hal::power::idle(10);
  }
}
static void tap(uint8_t mask) {
  H::input_push(mask, 8);
  H::input_push(0, 5);
  step(14);
}
static void hold(uint8_t mask) {  // past HOLD_MS (600 ms); the event arrives while the key is down
  H::input_push(mask, 80);
  H::input_push(0, 5);
  step(86);
}
static const uint8_t NEXT = hal::input::Next, PREV = hal::input::Prev, OK = hal::input::Ok, BACK = hal::input::Back;

static void use_card() {
  mkdir(g_sd.c_str(), 0755);
  H::fs_set_root(g_sd.c_str());
}
static void boot_shell() {
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  step(3);
}

static const char* ARTICLE = "https://example.com/news/";
static const char* TWO = "https://example.com/news/two.html";

static void online() {
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "secret", 1000));
}
static void go_offline() { hal::net::wifi_off(); }
static void boot_browser() {
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  step(3);
}
static void open_browser_url(const char* url) {
  TEST_ASSERT_TRUE(bw::open_url(url));
  step(3);
}
static std::string read_card(const std::string& path) {
  std::string s;  // `path` is g_sd + a card path; the HAL wants the card path
  TEST_ASSERT_TRUE_MESSAGE(sys::fsutil::read_file(path.substr(g_sd.size()).c_str(), s), path.c_str());
  return s;
}
static std::string slurp(const char* path) {
  std::string s;
  FILE* f = fopen(path, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
  char b[4096];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
  fclose(f);
  return s;
}
static int calls_to(const char* url) {
  int n = 0;
  for (auto& c : H::net_calls()) n += c.url == url;
  return n;
}
static std::string page_text() {
  freeink::book::Page pg;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)bw::session().page(bw::page_at(), &pg));
  std::string t;
  for (uint16_t i = 0; i < pg.runCount; i++) {
    t.append(pg.runs[i].text, pg.runs[i].len);
    t.push_back(' ');
  }
  return t;
}
// Text of the middle line of the page on screen (lines wrap at the same width in every browser layout).
static std::string middle_line() {
  freeink::book::Page pg;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)bw::session().page(bw::page_at(), &pg));
  TEST_ASSERT_TRUE(pg.runCount > 0);
  return std::string(pg.runs[pg.runCount / 2].text, pg.runs[pg.runCount / 2].len);
}
static void write_card(const char* rel, const std::string& body) {
  std::string path = g_sd + rel;
  for (size_t i = g_sd.size() + 1; i < path.size(); i++)
    if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(body.data(), 1, body.size(), f);
  fclose(f);
}

void setUp() {
  H::reset_all();
  sys::settings::reset();
  sys::radio::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/browser_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  g_sd = g_tmp + "/sd";
  mkdir(g_sd.c_str(), 0755);
  H::ota_set_dir(g_tmp.c_str());
  sh::reset();
  bw::reset();
  sleepmgr::resume_clear();
  hal::clock::set(1794571200);
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
  setup_banks(true);
  use_card();
  TEST_ASSERT_TRUE(H::net_load_fixtures("test/fixtures/web/fixtures.json"));
  // known bookmarks (the defaults would make the golden depend on the starter list)
  write_card("/data/browser/bookmarks.txt", std::string(ARTICLE) + "\tHarbor News\n" + TWO + "\tSecond page\n");
  online();
}
void tearDown() {
  bw::reset();
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---------------------------------------------------------------------------------------------- tests

void test_url_from_input() {
  char u[net::kMaxUrl];
  TEST_ASSERT_TRUE(bw::url_from_input("https://a.org/x?y=1", u, sizeof u));
  TEST_ASSERT_EQUAL_STRING("https://a.org/x?y=1", u);
  TEST_ASSERT_TRUE(bw::url_from_input("  HTTP://A.ORG  ", u, sizeof u));
  TEST_ASSERT_EQUAL_STRING("HTTP://A.ORG", u);
  TEST_ASSERT_TRUE(bw::url_from_input("example.com/news", u, sizeof u));
  TEST_ASSERT_EQUAL_STRING("https://example.com/news", u);
  TEST_ASSERT_TRUE(bw::url_from_input("tall ships", u, sizeof u));
  TEST_ASSERT_EQUAL_STRING("https://lite.duckduckgo.com/lite/?q=tall+ships", u);  // default template
  TEST_ASSERT_TRUE(bw::url_from_input("caf\xC3\xA9 & rum?", u, sizeof u));
  TEST_ASSERT_EQUAL_STRING("https://lite.duckduckgo.com/lite/?q=caf%C3%A9+%26+rum%3F", u);
  TEST_ASSERT_TRUE(bw::url_from_input("singleword", u, sizeof u));  // no dot: a search
  TEST_ASSERT_EQUAL_STRING("https://lite.duckduckgo.com/lite/?q=singleword", u);
  sys::settings::set_str("browser.search", "https://search.example.org/?query=%s&format=text");
  TEST_ASSERT_TRUE(bw::url_from_input("a b", u, sizeof u));
  TEST_ASSERT_EQUAL_STRING("https://search.example.org/?query=a+b&format=text", u);
  sys::settings::set_str("browser.search", "https://search.example.org/?q=");
  TEST_ASSERT_TRUE(bw::url_from_input("a b", u, sizeof u));  // no %s: the query is appended
  TEST_ASSERT_EQUAL_STRING("https://search.example.org/?q=a+b", u);
  TEST_ASSERT_FALSE(bw::url_from_input("", u, sizeof u));
  TEST_ASSERT_FALSE(bw::url_from_input("   ", u, sizeof u));
  TEST_ASSERT_FALSE(bw::url_from_input("ftp://x.org/f", u, sizeof u));
  TEST_ASSERT_FALSE(bw::url_from_input("javascript:alert(1)", u, sizeof u));
  TEST_ASSERT_FALSE(bw::url_from_input("mailto:a@b.c", u, sizeof u));
  TEST_ASSERT_EQUAL_STRING("", u);
}

void test_home_lists_bookmarks_and_recent_golden() {
  boot_browser();
  TEST_ASSERT_TRUE(bw::open());
  step(3);
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
  // address row, "Bookmarks" section, 2 bookmarks
  TEST_ASSERT_EQUAL(4, bw::list_count());
  TEST_ASSERT_EQUAL(0, bw::list_selected());
  check_golden("browser_home");
}

void test_bookmark_opens_the_page_golden() {
  boot_browser();
  TEST_ASSERT_TRUE(bw::open());
  step(3);
  tap(NEXT);  // the first bookmark (the section header is skipped)
  TEST_ASSERT_EQUAL(2, bw::list_selected());
  H::display_clear_calls();
  tap(OK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  TEST_ASSERT_EQUAL_STRING(ARTICLE, bw::url());
  TEST_ASSERT_EQUAL_STRING("Harbor News & Notes", bw::page_title());
  TEST_ASSERT_FALSE(bw::cached());
  TEST_ASSERT_EQUAL(1, calls_to(ARTICLE));
  TEST_ASSERT_EQUAL(3, bw::link_count());
  TEST_ASSERT_EQUAL_STRING("https://example.com/news/two.html", bw::link_url(0));
  TEST_ASSERT_EQUAL_STRING("https://other.example.org/page?a=1&b=2", bw::link_url(1));
  TEST_ASSERT_EQUAL_STRING("https://example.com/news/three.html", bw::link_url(2));
  // "Loading..." went to the panel before the page
  int shows = 0;
  for (auto& c : H::display_calls()) shows += c.kind == H::DisplayCall::Show;
  TEST_ASSERT_TRUE_MESSAGE(shows >= 2, "a Loading frame and the page");
  TEST_ASSERT_TRUE(page_text().find("Tall Ships Gather") != std::string::npos);
  check_golden("browser_page");
}

void test_fetch_writes_text_links_and_index() {
  boot_browser();
  open_browser_url(ARTICLE);
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  char tp[64], lp[64];
  bw::cache_path(ARTICLE, ".txt", tp, sizeof tp);
  bw::cache_path(ARTICLE, ".lnk", lp, sizeof lp);
  TEST_ASSERT_EQUAL_STRING(slurp("test/fixtures/web/article.txt").c_str(), read_card(g_sd + tp).c_str());
  TEST_ASSERT_EQUAL_STRING(slurp("test/fixtures/web/article.lnk").c_str(), read_card(g_sd + lp).c_str());
  const std::string idx = read_card(g_sd + "/cache/web/index.txt");
  TEST_ASSERT_TRUE(idx.find("\tHarbor News & Notes\thttps://example.com/news/\n") != std::string::npos);
  TEST_ASSERT_EQUAL(0, (int)idx.find(std::string(tp + 11, 8) + "\t"));  // "<hash8>\t..." (tp = /cache/web/<hash8>.txt)
  TEST_ASSERT_EQUAL_STRING("https://example.com/news/\n", read_card(g_sd + "/data/browser/history.txt").c_str());
  TEST_ASSERT_EQUAL(0, access((g_sd + tp + ".part").c_str(), F_OK) == 0);  // no .part left behind
  // the wifi hold is released after the request
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
}

void test_ok_opens_links_follow_and_back_keeps_history() {
  boot_browser();
  open_browser_url(ARTICLE);
  tap(OK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Links, (int)bw::mode());
  // bookmark row, address row, reload row, section, 3 links
  TEST_ASSERT_EQUAL(7, bw::list_count());
  check_golden("browser_links");
  tap(NEXT);
  tap(NEXT);
  tap(NEXT);  // 0 -> 1 -> 2 -> 4 (section skipped)
  TEST_ASSERT_EQUAL(4, bw::list_selected());
  tap(OK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  TEST_ASSERT_EQUAL_STRING(TWO, bw::url());
  TEST_ASSERT_EQUAL_STRING("Second Page", bw::page_title());
  TEST_ASSERT_EQUAL(1, bw::history_depth());
  TEST_ASSERT_EQUAL(2, bw::link_count());
  // follow the next link too
  tap(OK);
  tap(NEXT); tap(NEXT); tap(NEXT);
  tap(OK);
  TEST_ASSERT_EQUAL_STRING("https://example.com/news/three.html", bw::url());
  TEST_ASSERT_EQUAL(2, bw::history_depth());
  // back, back: from the cache, no new requests
  const size_t before = H::net_calls().size();
  tap(BACK);
  TEST_ASSERT_EQUAL_STRING(TWO, bw::url());
  TEST_ASSERT_TRUE(bw::cached());
  tap(BACK);
  TEST_ASSERT_EQUAL_STRING(ARTICLE, bw::url());
  TEST_ASSERT_EQUAL(0, bw::history_depth());
  TEST_ASSERT_EQUAL((int)before, (int)H::net_calls().size());
  check_golden("browser_page_cached");
  // Back with an empty history leaves for the browser Home, and Back again leaves the browser
  tap(BACK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
  tap(BACK);
  TEST_ASSERT_TRUE(sh::stack().top() != &bw::browser_screen);
}

void test_back_restores_the_reading_position() {
  boot_browser();
  open_browser_url("https://example.com/long.html");
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  tap(NEXT);
  tap(NEXT);
  TEST_ASSERT_EQUAL_UINT32(2, bw::page_at().page);
  const std::string here = middle_line();
  tap(OK);
  // the link is the last row: 3 action rows + section + 1 link -> index 4
  tap(NEXT); tap(NEXT); tap(NEXT);
  tap(OK);
  TEST_ASSERT_EQUAL_STRING(TWO, bw::url());
  tap(BACK);
  TEST_ASSERT_EQUAL_STRING("https://example.com/long.html", bw::url());
  TEST_ASSERT_EQUAL_UINT32(2, bw::page_at().page);
  // The page was laid out fresh and comes back from the cache with the "cached" status line reserved (a slightly
  // shorter page), so its first line may differ; the position is the same: the line that was mid-page is still on it.
  TEST_ASSERT_TRUE_MESSAGE(page_text().find(here) != std::string::npos, "the reading position is restored");
  tap(PREV);
  TEST_ASSERT_EQUAL_UINT32(1, bw::page_at().page);
}

static hal::net::Ap home_ap() {
  hal::net::Ap a{};
  strncpy(a.ssid, "home", 32);
  a.rssi = -50;
  return a;
}

void test_fetch_autojoins_remembered_network() {
  boot_browser();
  go_offline();
  H::net_set_aps({home_ap()});
  TEST_ASSERT_EQUAL((int)sys::secrets::Result::Ok, (int)sys::secrets::wifi_save("home", "password123"));
  TEST_ASSERT_FALSE(hal::net::joined());
  open_browser_url(ARTICLE);
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  TEST_ASSERT_TRUE(hal::net::joined());
  TEST_ASSERT_EQUAL(1, calls_to(ARTICLE));
}

void test_reopening_offline_serves_the_cache() {
  boot_browser();
  open_browser_url(ARTICLE);
  const std::string online_text = page_text();
  tap(BACK);  // Home
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
  go_offline();
  // a bookmark opened with no connection: the cache answers, with its own marker
  tap(NEXT);
  tap(OK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  TEST_ASSERT_TRUE(bw::cached());
  TEST_ASSERT_EQUAL_STRING(online_text.c_str(), page_text().c_str());
  TEST_ASSERT_EQUAL(1, calls_to(ARTICLE));  // no second request
  // a page that was never cached cannot open offline
  tap(BACK);
  tap(NEXT);
  tap(NEXT);
  TEST_ASSERT_EQUAL(3, bw::list_selected());
  tap(OK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Error, (int)bw::mode());
  TEST_ASSERT_EQUAL_STRING("Not connected to Wi-Fi", bw::error_text());
  check_golden("browser_error");
  tap(BACK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
}

void test_reopen_after_restart_and_recent_list() {
  boot_browser();
  open_browser_url(ARTICLE);
  tap(BACK);
  tap(BACK);  // out of the browser
  bw::reset();
  go_offline();
  // a fresh visit: the recent list shows the page and opens it from the cache
  TEST_ASSERT_TRUE(bw::open());
  step(3);
  // address, Bookmarks, 2 marks, Recent pages, 1 recent
  TEST_ASSERT_EQUAL(6, bw::list_count());
  tap(PREV);  // wraps to the last row: the recent page
  TEST_ASSERT_EQUAL(5, bw::list_selected());
  check_golden("browser_home_recent");
  tap(OK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  TEST_ASSERT_TRUE(bw::cached());
  TEST_ASSERT_EQUAL_STRING("Harbor News & Notes", bw::page_title());
}

void test_refetch_updates_index_without_duplicates() {
  boot_browser();
  open_browser_url(ARTICLE);
  tap(OK);  // links
  tap(NEXT);
  tap(NEXT);  // Reload page
  tap(OK);
  TEST_ASSERT_EQUAL(2, calls_to(ARTICLE));
  TEST_ASSERT_FALSE(bw::cached());
  open_browser_url(TWO);  // pushes a second browser screen on the stack; the first one's state is replaced
  const std::string idx = read_card(g_sd + "/cache/web/index.txt");
  int lines = 0;
  for (char c : idx) lines += c == '\n';
  TEST_ASSERT_EQUAL(2, lines);
  TEST_ASSERT_TRUE(idx.find("https://example.com/news/two.html") < idx.find("https://example.com/news/\n"));  // newest first
}

void test_bookmark_add_remove_and_hold_delete() {
  boot_browser();
  open_browser_url(TWO);
  tap(OK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Links, (int)bw::mode());
  // TWO is already bookmarked: the first row removes it
  tap(OK);
  TEST_ASSERT_EQUAL_STRING(std::string(ARTICLE).append("\tHarbor News\n").c_str(),
                           read_card(g_sd + "/data/browser/bookmarks.txt").c_str());
  tap(OK);  // and adds it again, with the page title
  TEST_ASSERT_EQUAL_STRING((std::string(ARTICLE) + "\tHarbor News\n" + TWO + "\tSecond Page\n").c_str(),
                           read_card(g_sd + "/data/browser/bookmarks.txt").c_str());
  tap(BACK);  // page
  tap(BACK);  // Home
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
  tap(NEXT);
  hold(OK);   // deletes the first bookmark
  TEST_ASSERT_EQUAL_STRING((std::string(TWO) + "\tSecond Page\n").c_str(),
                           read_card(g_sd + "/data/browser/bookmarks.txt").c_str());
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
}

void test_address_entry_and_search() {
  boot_browser();
  TEST_ASSERT_TRUE(bw::open());
  step(3);
  tap(OK);  // the address row
  TEST_ASSERT_EQUAL((int)bw::Mode::Entry, (int)bw::mode());
  check_golden("browser_entry");
  tap(BACK);  // cancel
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
  tap(OK);
  bw::test_submit_address("tall ships");
  step(3);
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  TEST_ASSERT_EQUAL_STRING("https://lite.duckduckgo.com/lite/?q=tall+ships", bw::url());
  TEST_ASSERT_EQUAL_STRING("tall ships at DuckDuckGo", bw::page_title());
  TEST_ASSERT_EQUAL(1, calls_to("https://lite.duckduckgo.com/lite/?q=tall+ships"));
  // an address typed from a page extends the history
  hold(OK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Entry, (int)bw::mode());
  bw::test_submit_address("example.com/news/two.html");
  step(3);
  TEST_ASSERT_EQUAL_STRING(TWO, bw::url());
  TEST_ASSERT_EQUAL(1, bw::history_depth());
  // a bad scheme shows an error
  hold(OK);
  bw::test_submit_address("ftp://example.com/f");
  TEST_ASSERT_EQUAL((int)bw::Mode::Error, (int)bw::mode());
}

void test_http_errors_and_network_failure() {
  boot_browser();
  TEST_ASSERT_TRUE(bw::open());
  step(3);
  bw::test_submit_address("https://example.com/missing.html");
  step(3);
  TEST_ASSERT_EQUAL((int)bw::Mode::Error, (int)bw::mode());
  TEST_ASSERT_EQUAL_STRING("HTTP 404", bw::error_text());
  char tp[64];
  bw::cache_path("https://example.com/missing.html", ".txt", tp, sizeof tp);
  TEST_ASSERT_EQUAL(-1, access((g_sd + tp).c_str(), F_OK));  // nothing cached for an error status
  tap(BACK);
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
  bw::test_submit_address("https://example.com/unknown-to-the-fixtures");
  step(3);
  TEST_ASSERT_EQUAL((int)bw::Mode::Error, (int)bw::mode());
  TEST_ASSERT_EQUAL_STRING("Network error", bw::error_text());
}

void test_refetch_failure_keeps_the_cached_copy() {
  boot_browser();
  open_browser_url(ARTICLE);
  const std::string first = page_text();
  hal::net::wifi_off();  // link drops
  tap(OK);
  tap(NEXT);
  tap(NEXT);
  tap(OK);  // Reload: offline, so the cache stands in
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  TEST_ASSERT_TRUE(bw::cached());
  TEST_ASSERT_EQUAL_STRING(first.c_str(), page_text().c_str());
}

void test_no_card_reports_a_message() {
  boot_browser();
  H::fs_set_root(nullptr);
  TEST_ASSERT_TRUE(bw::open_url(ARTICLE));
  step(3);
  TEST_ASSERT_EQUAL((int)bw::Mode::Error, (int)bw::mode());
  TEST_ASSERT_EQUAL_STRING("Insert card", bw::error_text());
}

void test_radio_refused_under_the_heap_floor() {
  boot_browser();
  go_offline();
  sys::radio::reset();
  H::power_set_heap(40 * 1024, 20 * 1024);  // under budget::INTERNAL_FREE_FLOOR
  TEST_ASSERT_TRUE(bw::open_url(ARTICLE));  // the fetch runs inside enter()
  H::power_set_heap(212 * 1024, 96 * 1024);
  step(3);
  TEST_ASSERT_EQUAL((int)bw::Mode::Error, (int)bw::mode());
  TEST_ASSERT_EQUAL_STRING("Low memory", bw::error_text());
  TEST_ASSERT_EQUAL(0, (int)H::net_calls().size());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_url_from_input);
  RUN_TEST(test_home_lists_bookmarks_and_recent_golden);
  RUN_TEST(test_bookmark_opens_the_page_golden);
  RUN_TEST(test_fetch_writes_text_links_and_index);
  RUN_TEST(test_ok_opens_links_follow_and_back_keeps_history);
  RUN_TEST(test_back_restores_the_reading_position);
  RUN_TEST(test_fetch_autojoins_remembered_network);
  RUN_TEST(test_reopening_offline_serves_the_cache);
  RUN_TEST(test_reopen_after_restart_and_recent_list);
  RUN_TEST(test_refetch_updates_index_without_duplicates);
  RUN_TEST(test_bookmark_add_remove_and_hold_delete);
  RUN_TEST(test_address_entry_and_search);
  RUN_TEST(test_http_errors_and_network_failure);
  RUN_TEST(test_refetch_failure_keeps_the_cached_copy);
  RUN_TEST(test_no_card_reports_a_message);
  RUN_TEST(test_radio_refused_under_the_heap_floor);
  return UNITY_END();
}
