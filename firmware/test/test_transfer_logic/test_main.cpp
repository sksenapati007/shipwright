// test_transfer_logic (Phase 5, task 5C): path rules, PIN gate and lockout, streamed uploads (.part then rename),
// listing, download, delete, and the Wi-Fi transfer screen (state machine + goldens). Goldens in test/golden/*.png,
// byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/sysui.h"
#include "apps/transfer.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/display.h"
#include "hal/host/hooks.h"
#include "sys/fsutil.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "sys/transfer_http.h"
#include "sys/transfer_logic.h"

namespace sys::transfer_http {
void host_set_random(uint32_t);
void host_set_fail_start(bool);
int host_poll_count();
void host_reset();
}  // namespace sys::transfer_http

namespace H = hal::host;
namespace T = sys::transfer;
using T::Auth;
using T::Up;

// Per-process directory: concurrent test runs (parallel agents) must not rm -rf each other's card mid-test.
static char kSd[64];

static void sh(const char* cmd) { (void)!system(cmd); }

void setUp() {
  H::reset_all();
  sys::radio::reset();
  sys::transfer_http::host_reset();
  if (!kSd[0]) snprintf(kSd, sizeof kSd, "/tmp/sw_test_transfer_sd_%d", (int)getpid());
  std::string cmd = std::string("rm -rf '") + kSd + "'; mkdir -p '" + kSd + "'";
  sh(cmd.c_str());
  H::fs_set_root(kSd);
  hal::fs::mount();
}
void tearDown() {
  if (kSd[0]) {
    std::string cmd = std::string("rm -rf '") + kSd + "'";
    sh(cmd.c_str());
  }
}

static std::string slurp(const char* path) {
  hal::fs::File* f = hal::fs::open(path, "r");
  std::string s;
  if (!f) return "<missing>";
  char b[256];
  size_t n;
  while ((n = hal::fs::read(f, b, sizeof b)) > 0) s.append(b, n);
  hal::fs::close(f);
  return s;
}
static void put(const char* path, const char* data) {
  hal::fs::mkdirs("/books");
  hal::fs::File* f = hal::fs::open(path, "w");
  TEST_ASSERT_NOT_NULL(f);
  hal::fs::write(f, data, strlen(data));
  hal::fs::close(f);
}

// ---- names and paths ----
void test_name_ok() {
  TEST_ASSERT_TRUE(T::name_ok("book.epub"));
  TEST_ASSERT_TRUE(T::name_ok("My Book (2).txt"));
  TEST_ASSERT_TRUE(T::name_ok("caf\xC3\xA9.txt"));
  const char* bad[] = {"", ".", "..", "a/b", "/a", "a\\b", "a..b", "..x", "x..", ".hidden", "a.part", "a\x01z",
                       "a:b", "a*b", "a?b", "a\"b", "a<b", "a>b", "a|b", "a\nb", "a\x7f"};
  for (const char* b : bad) TEST_ASSERT_FALSE_MESSAGE(T::name_ok(b), b);
  TEST_ASSERT_FALSE(T::name_ok(nullptr));
}

void test_join_path_goes_through_path_ok() {
  char out[130];
  TEST_ASSERT_TRUE(T::join_path("/books", "a.epub", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("/books/a.epub", out);
  TEST_ASSERT_TRUE(T::join_path("/books/sub", "a.epub", out, sizeof out));
  TEST_ASSERT_FALSE(T::join_path("/books/", "a.epub", out, sizeof out));  // no "//"
  TEST_ASSERT_FALSE(T::join_path("/books/../etc", "a", out, sizeof out));
  TEST_ASSERT_FALSE(T::join_path("books", "a", out, sizeof out));
  TEST_ASSERT_FALSE(T::join_path("/nope", "a", out, sizeof out));
  TEST_ASSERT_FALSE(T::join_path("/books", "../x", out, sizeof out));
  TEST_ASSERT_FALSE(T::join_path("/books", "a/b", out, sizeof out));
  std::string longname(120, 'x');
  TEST_ASSERT_FALSE(T::join_path("/books", longname.c_str(), out, sizeof out));
  TEST_ASSERT_FALSE(T::join_path("/books", "a", out, 5));
}

void test_path_classes() {
  TEST_ASSERT_TRUE(T::writable_path("/books/a.epub"));
  TEST_ASSERT_TRUE(T::writable_path("/ships/s.lua"));
  TEST_ASSERT_TRUE(T::writable_path("/books"));
  TEST_ASSERT_FALSE(T::writable_path("/data/settings.json"));
  TEST_ASSERT_FALSE(T::writable_path("/update/fw.bin"));
  TEST_ASSERT_FALSE(T::writable_path("/cache/x"));
  TEST_ASSERT_FALSE(T::writable_path("/log.txt"));
  TEST_ASSERT_FALSE(T::writable_path("/books/../data/x"));
  TEST_ASSERT_FALSE(T::writable_path("/bookshelf/a"));
  TEST_ASSERT_TRUE(T::readable_path("/log.txt"));
  TEST_ASSERT_TRUE(T::readable_path("/books/a"));
  TEST_ASSERT_FALSE(T::readable_path("/data/settings.json"));
  TEST_ASSERT_FALSE(T::readable_path("/log.txt.bak"));
  TEST_ASSERT_FALSE(T::readable_path(nullptr));
  TEST_ASSERT_FALSE(T::readable_path("/log.txt/../data/x"));
}

// ---- PIN gate ----
void test_format_pin() {
  char p[8];
  T::format_pin(0, p);
  TEST_ASSERT_EQUAL_STRING("0000", p);
  T::format_pin(4271, p);
  TEST_ASSERT_EQUAL_STRING("4271", p);
  T::format_pin(0xFFFFFFFFu, p);
  TEST_ASSERT_EQUAL_STRING("7295", p);  // 4294967295 % 10000
  T::format_pin(70007, p);
  TEST_ASSERT_EQUAL_STRING("0007", p);
}

void test_pin_required_on_every_request() {
  T::Logic l;
  l.begin(4271);
  TEST_ASSERT_EQUAL_STRING("4271", l.pin());
  TEST_ASSERT_EQUAL(Auth::Ok, l.check("4271"));
  TEST_ASSERT_EQUAL(Auth::Ok, l.check("4271"));
  TEST_ASSERT_EQUAL(Auth::BadPin, l.check(""));
  TEST_ASSERT_EQUAL(Auth::BadPin, l.check(nullptr));
  TEST_ASSERT_EQUAL(Auth::BadPin, l.check("427"));
  TEST_ASSERT_EQUAL(Auth::Ok, l.check("4271"));  // resets the count: five failures in a row would lock
  TEST_ASSERT_EQUAL(Auth::BadPin, l.check("42711"));
  TEST_ASSERT_EQUAL(Auth::BadPin, l.check("4272"));
  TEST_ASSERT_EQUAL(Auth::BadPin, l.check(" 4271"));
  TEST_ASSERT_FALSE(l.locked());
}

void test_lockout_after_five_failures() {
  T::Logic l;
  l.begin(1234);
  for (int i = 0; i < 4; i++) TEST_ASSERT_EQUAL(Auth::BadPin, l.check("0000"));
  TEST_ASSERT_FALSE(l.locked());
  TEST_ASSERT_EQUAL(Auth::Ok, l.check("1234"));  // a right PIN resets the count
  TEST_ASSERT_EQUAL_INT(0, l.failures());
  for (int i = 0; i < 4; i++) TEST_ASSERT_EQUAL(Auth::BadPin, l.check("9999"));
  TEST_ASSERT_EQUAL(Auth::Locked, l.check("9999"));  // the fifth failure locks
  TEST_ASSERT_TRUE(l.locked());
  TEST_ASSERT_EQUAL(Auth::Locked, l.check("1234"));  // even the right PIN
  TEST_ASSERT_EQUAL(Auth::Locked, l.check("1234"));
  l.begin(1234);  // a new session unlocks
  TEST_ASSERT_FALSE(l.locked());
  TEST_ASSERT_EQUAL(Auth::Ok, l.check("1234"));
}

// ---- uploads ----
void test_upload_streams_to_part_then_renames() {
  T::Logic l;
  l.begin(1);
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_begin("/books", "new.txt", 11));
  TEST_ASSERT_TRUE(l.upload_active());
  TEST_ASSERT_TRUE(l.upload_write("hello ", 6));
  TEST_ASSERT_TRUE(hal::fs::exists("/books/new.txt.part"));
  TEST_ASSERT_FALSE(hal::fs::exists("/books/new.txt"));
  TEST_ASSERT_TRUE(l.upload_write("world", 5));
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_end());
  TEST_ASSERT_FALSE(l.upload_active());
  TEST_ASSERT_FALSE(hal::fs::exists("/books/new.txt.part"));
  TEST_ASSERT_EQUAL_STRING("hello world", slurp("/books/new.txt").c_str());
  TEST_ASSERT_EQUAL_INT(1, l.files_sent());
}

void test_upload_replaces_existing_only_on_completion() {
  put("/books/a.txt", "old");
  T::Logic l;
  l.begin(1);
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_begin("/books", "a.txt", 0));
  l.upload_write("new!", 4);
  TEST_ASSERT_EQUAL_STRING("old", slurp("/books/a.txt").c_str());  // untouched until the end
  l.upload_abort();
  TEST_ASSERT_FALSE(hal::fs::exists("/books/a.txt.part"));
  TEST_ASSERT_EQUAL_STRING("old", slurp("/books/a.txt").c_str());
  TEST_ASSERT_EQUAL_INT(0, l.files_sent());
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_begin("/books", "a.txt", 0));
  l.upload_write("new!", 4);
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_end());
  TEST_ASSERT_EQUAL_STRING("new!", slurp("/books/a.txt").c_str());
}

void test_upload_rejects_bad_names_and_dirs() {
  T::Logic l;
  l.begin(1);
  TEST_ASSERT_EQUAL(Up::BadName, l.upload_begin("/books", "../evil", 0));
  TEST_ASSERT_EQUAL(Up::BadName, l.upload_begin("/books", "a/b.txt", 0));
  TEST_ASSERT_EQUAL(Up::BadName, l.upload_begin("/books", "..", 0));
  TEST_ASSERT_EQUAL(Up::BadName, l.upload_begin("/books", "x.part", 0));
  TEST_ASSERT_EQUAL(Up::BadDir, l.upload_begin("/data", "a.txt", 0));
  TEST_ASSERT_EQUAL(Up::BadDir, l.upload_begin("/update", "fw.bin", 0));
  TEST_ASSERT_EQUAL(Up::BadDir, l.upload_begin("/books/../data", "a.txt", 0));
  TEST_ASSERT_EQUAL(Up::BadDir, l.upload_begin("books", "a.txt", 0));
  TEST_ASSERT_FALSE(l.upload_active());
  TEST_ASSERT_FALSE(hal::fs::exists("/data"));
  TEST_ASSERT_FALSE(l.upload_write("x", 1));  // nothing open
}

void test_upload_creates_subdirectory_and_is_single() {
  T::Logic l;
  l.begin(1);
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_begin("/ships", "s.lua", 0));
  TEST_ASSERT_EQUAL(Up::Busy, l.upload_begin("/ships", "t.lua", 0));
  l.upload_write("x", 1);
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_end());
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_begin("/books/sci-fi", "b.txt", 0));
  l.upload_write("b", 1);
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_end());
  TEST_ASSERT_EQUAL_STRING("b", slurp("/books/sci-fi/b.txt").c_str());
  TEST_ASSERT_EQUAL(Up::IoError, l.upload_end());  // nothing open
}

void test_upload_needs_space() {
  T::Logic l;
  l.begin(1);
  const uint64_t free_b = hal::fs::free_bytes();
  TEST_ASSERT_EQUAL(Up::NoSpace, l.upload_begin("/books", "huge.bin", (size_t)(free_b + 1)));
  TEST_ASSERT_FALSE(l.upload_active());
  TEST_ASSERT_FALSE(hal::fs::exists("/books/huge.bin.part"));
}

void test_begin_aborts_half_upload() {
  T::Logic l;
  l.begin(1);
  TEST_ASSERT_EQUAL(Up::Ok, l.upload_begin("/books", "half.txt", 0));
  l.upload_write("zz", 2);
  l.begin(2);
  TEST_ASSERT_FALSE(l.upload_active());
  TEST_ASSERT_FALSE(hal::fs::exists("/books/half.txt.part"));
}

// ---- list, download, delete ----
void test_list_json() {
  put("/books/a.epub", "12345");
  put("/books/b b.txt", "xy");
  put("/books/skip.part", "p");
  hal::fs::mkdirs("/books/sci");
  T::Logic l;
  std::string j;
  TEST_ASSERT_TRUE(l.list_json("/books", j));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"dir\":\"/books\""));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "{\"n\":\"a.epub\",\"s\":5,\"d\":false}"));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "{\"n\":\"b b.txt\",\"s\":2,\"d\":false}"));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"n\":\"sci\""));
  TEST_ASSERT_NULL(strstr(j.c_str(), "skip.part"));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"more\":false"));
  TEST_ASSERT_FALSE(l.list_json("/data", j));
  TEST_ASSERT_FALSE(l.list_json("/books/../data", j));
}

void test_list_escapes_and_caps() {
  hal::fs::File* f = hal::fs::open("/books/we ird.txt", "w");
  hal::fs::close(f);
  for (int i = 0; i < T::LIST_MAX + 5; i++) {
    char p[64];
    snprintf(p, sizeof p, "/ships/s%04d.lua", i);
    hal::fs::mkdirs("/ships");
    f = hal::fs::open(p, "w");
    hal::fs::close(f);
  }
  T::Logic l;
  std::string j;
  TEST_ASSERT_TRUE(l.list_json("/books", j));
  TEST_ASSERT_TRUE(l.list_json("/ships", j));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"more\":true"));
  int n = 0;
  for (const char* p = j.c_str(); (p = strstr(p, "\"n\":")); p += 4) n++;
  TEST_ASSERT_EQUAL_INT(T::LIST_MAX, n);
}

void test_download() {
  put("/books/a.txt", "content");
  put("/log.txt", "log");
  T::Logic l;
  uint32_t sz = 0;
  hal::fs::File* f = l.download_open("/books/a.txt", &sz);
  TEST_ASSERT_NOT_NULL(f);
  TEST_ASSERT_EQUAL_UINT32(7, sz);
  hal::fs::close(f);
  f = l.download_open("/log.txt", &sz);
  TEST_ASSERT_NOT_NULL(f);
  hal::fs::close(f);
  TEST_ASSERT_NULL(l.download_open("/books/missing", &sz));
  TEST_ASSERT_NULL(l.download_open("/data/settings.json", &sz));
  TEST_ASSERT_NULL(l.download_open("/books/../data/x", &sz));
  TEST_ASSERT_NULL(l.download_open("books/a.txt", &sz));
}

void test_remove_file() {
  put("/books/a.txt", "x");
  hal::fs::mkdirs("/books/sub");
  put("/log.txt", "log");
  T::Logic l;
  TEST_ASSERT_FALSE(l.remove_file("/books/sub"));  // directories are refused
  TEST_ASSERT_TRUE(hal::fs::exists("/books/sub"));
  TEST_ASSERT_FALSE(l.remove_file("/log.txt"));    // readable, not writable
  TEST_ASSERT_TRUE(hal::fs::exists("/log.txt"));
  TEST_ASSERT_FALSE(l.remove_file("/books/../log.txt"));
  TEST_ASSERT_FALSE(l.remove_file("/books/nope"));
  TEST_ASSERT_TRUE(l.remove_file("/books/a.txt"));
  TEST_ASSERT_FALSE(hal::fs::exists("/books/a.txt"));
}

void test_page_is_self_contained() {
  const char* h = T::page_html();
  TEST_ASSERT_TRUE(strlen(h) == T::page_html_size());
  TEST_ASSERT_TRUE(T::page_html_size() < 12 * 1024);
  TEST_ASSERT_NOT_NULL(strstr(h, "<!doctype html>"));
  TEST_ASSERT_NOT_NULL(strstr(h, "/api/list"));
  TEST_ASSERT_NOT_NULL(strstr(h, "/api/get"));
  TEST_ASSERT_NOT_NULL(strstr(h, "/api/up"));
  TEST_ASSERT_NOT_NULL(strstr(h, "/api/del"));
  TEST_ASSERT_NULL(strstr(h, "http://"));
  TEST_ASSERT_NULL(strstr(h, "https://"));
  TEST_ASSERT_NULL(strstr(h, "src=\"/"));
}

// ---- the screen ----
using apps::WifiTransfer;
using input::Key;

static void join_wifi() {
  hal::net::wifi_on();
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
}

static hal::net::Ap home_ap() {
  hal::net::Ap a{};
  strncpy(a.ssid, "home", 32);
  a.rssi = -50;
  return a;
}

void test_screen_autojoins_remembered_network() {
  H::fs_set_root(kSd);
  hal::fs::mount();
  H::net_set_aps({home_ap()});
  TEST_ASSERT_EQUAL((int)sys::secrets::Result::Ok, (int)sys::secrets::wifi_save("home", "password123"));
  WifiTransfer w;
  w.enter();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Active, w.phase());
  TEST_ASSERT_TRUE(hal::net::joined());
  w.leave();
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
}

void test_screen_requires_card_and_wifi() {
  H::fs_set_root(nullptr);
  hal::fs::unmount();
  WifiTransfer w;
  w.enter();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::NoCard, w.phase());
  TEST_ASSERT_FALSE(sys::transfer_http::running());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
  H::fs_set_root(kSd);
  hal::fs::mount();
  w.enter();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::NoWifi, w.phase());
  TEST_ASSERT_FALSE(sys::transfer_http::running());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());  // released again
  TEST_ASSERT_EQUAL(WifiTransfer::Action::Close, w.key(Key::Back, false));
}

void test_screen_active_lifecycle() {
  join_wifi();
  sys::transfer_http::host_set_random(4271);
  WifiTransfer w;
  w.enter();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Active, w.phase());
  TEST_ASSERT_TRUE(sys::transfer_http::running());
  TEST_ASSERT_EQUAL_STRING("4271", w.pin());
  TEST_ASSERT_EQUAL_INT(1, sys::radio::wifi_refs());
  w.tick();
  w.tick();
  TEST_ASSERT_EQUAL_INT(2, sys::transfer_http::host_poll_count());
  TEST_ASSERT_EQUAL(WifiTransfer::Action::Stay, w.key(Key::Ok, false));
  TEST_ASSERT_EQUAL(WifiTransfer::Action::Close, w.key(Key::Back, false));
  w.leave();
  TEST_ASSERT_FALSE(sys::transfer_http::running());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
  w.leave();  // idempotent
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
}

void test_screen_new_pin_each_session_and_start_failure() {
  join_wifi();
  WifiTransfer w;
  sys::transfer_http::host_set_random(1111);
  w.enter();
  TEST_ASSERT_EQUAL_STRING("1111", w.pin());
  w.leave();
  sys::transfer_http::host_set_random(2222);
  w.enter();
  TEST_ASSERT_EQUAL_STRING("2222", w.pin());
  w.leave();
  sys::transfer_http::host_set_fail_start(true);
  w.enter();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Failed, w.phase());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
}

void test_screen_low_memory_refuses() {
  join_wifi();
  H::power_set_heap(10 * 1024, 8 * 1024);
  WifiTransfer w;
  w.enter();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Failed, w.phase());
  TEST_ASSERT_FALSE(sys::transfer_http::running());
}

// ---- goldens ----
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

void test_screen_idle_stops_after_ten_minutes() {
  join_wifi();
  WifiTransfer w;
  w.enter();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Active, w.phase());
  H::advance_ms(budget::TRANSFER_IDLE_STOP_MS - 1000);
  w.tick();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Active, w.phase());
  TEST_ASSERT_TRUE(sys::transfer_http::running());
  w.note_activity();  // a request arrives: the clock restarts
  H::advance_ms(budget::TRANSFER_IDLE_STOP_MS - 1000);
  w.tick();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Active, w.phase());
  H::advance_ms(1000);
  w.tick();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Idle, w.phase());
  TEST_ASSERT_FALSE(sys::transfer_http::running());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());  // radio released, the device may sleep
}

void test_screen_logic_activity_restarts_idle_clock() {
  join_wifi();
  WifiTransfer w;
  w.enter();
  H::advance_ms(budget::TRANSFER_IDLE_STOP_MS - 1000);
  w.logic().count_file();  // an upload finished
  w.tick();
  H::advance_ms(budget::TRANSFER_IDLE_STOP_MS - 1000);
  w.tick();
  TEST_ASSERT_EQUAL(WifiTransfer::Phase::Active, w.phase());
  w.leave();
}

void test_golden_menu() {
  apps::Transfer t;
  t.enter();
  apps::draw_transfer(t);
  check_golden("transfer_menu");
  t.key(Key::Next, false);
  apps::draw_transfer(t);
  check_golden("transfer_menu_wifi");
}

void test_golden_wifi_active() {
  join_wifi();
  sys::transfer_http::host_set_random(4271);
  WifiTransfer w;
  w.enter();
  apps::draw_wifitransfer(w);
  check_golden("transfer_wifi_waiting");
  // Two uploads and a download finished: the status line counts them.
  sys::transfer::Logic& l = w.logic();
  l.count_file();
  l.count_file();
  l.count_file();
  apps::draw_wifitransfer(w);
  check_golden("transfer_wifi_sent");
  for (int i = 0; i < 5; i++) l.check("0000");
  apps::draw_wifitransfer(w);
  check_golden("transfer_wifi_locked");
}

void test_golden_wifi_nowifi() {
  hal::net::wifi_on();
  WifiTransfer w;
  w.enter();
  apps::draw_wifitransfer(w);
  check_golden("transfer_wifi_nowifi");
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_name_ok);
  RUN_TEST(test_join_path_goes_through_path_ok);
  RUN_TEST(test_path_classes);
  RUN_TEST(test_format_pin);
  RUN_TEST(test_pin_required_on_every_request);
  RUN_TEST(test_lockout_after_five_failures);
  RUN_TEST(test_upload_streams_to_part_then_renames);
  RUN_TEST(test_upload_replaces_existing_only_on_completion);
  RUN_TEST(test_upload_rejects_bad_names_and_dirs);
  RUN_TEST(test_upload_creates_subdirectory_and_is_single);
  RUN_TEST(test_upload_needs_space);
  RUN_TEST(test_begin_aborts_half_upload);
  RUN_TEST(test_list_json);
  RUN_TEST(test_list_escapes_and_caps);
  RUN_TEST(test_download);
  RUN_TEST(test_remove_file);
  RUN_TEST(test_page_is_self_contained);
  RUN_TEST(test_screen_requires_card_and_wifi);
  RUN_TEST(test_screen_autojoins_remembered_network);
  RUN_TEST(test_screen_active_lifecycle);
  RUN_TEST(test_screen_new_pin_each_session_and_start_failure);
  RUN_TEST(test_screen_low_memory_refuses);
  RUN_TEST(test_screen_idle_stops_after_ten_minutes);
  RUN_TEST(test_screen_logic_activity_restarts_idle_clock);
  RUN_TEST(test_golden_menu);
  RUN_TEST(test_golden_wifi_active);
  RUN_TEST(test_golden_wifi_nowifi);
  return UNITY_END();
}
