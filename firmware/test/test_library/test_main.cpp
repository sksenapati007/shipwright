// test_library (Phase 3, task 3C): recursive /books scan (EPUB, TXT), sort (recent first from state.json, then A-Z),
// 500-book lists that never open a book, windowed display-list rendering, keys. Goldens: library.png, library_long.png.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/shell.h"
#include "budget.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "sys/fsutil.h"
#include "sys/watchdog.h"

namespace apps::shell {
void library_set_open_handler(bool (*fn)(const char* path));
void library_reset();
int library_count();
const char* library_path(int i);
const char* library_title(int i);
int library_selected();
const char* library_message();
int library_rows_per_page();
extern const ui::Screen library_screen;
}  // namespace apps::shell

namespace sh = apps::shell;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;

static void mount_card() {
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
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
// state.json for a book at card path `path` whose file has `size` bytes
static void put_state(const std::string& path, uint32_t size, const char* title, long updated, int pct) {
  char id[9];
  sys::fsutil::id8(path.c_str(), size, id);
  char js[512];
  snprintf(js, sizeof js,
           "{\"v\":1,\"path\":\"%s\",\"title\":\"%s\",\"spine\":1,\"char\":5,\"pct\":%d,\"updated\":%ld,"
           "\"marks\":[{\"spine\":2,\"char\":1,\"pct\":99,\"label\":\"x\",\"at\":1}]}",
           path.c_str(), title, pct, updated);
  put(std::string("/data/books/") + id + "/state.json", js);
}

static std::string g_opened;
static bool on_open(const char* p) {
  g_opened = p;
  return true;
}
static int g_feeds = 0;
static void count_feed() { g_feeds++; }
static int shows() {
  int n = 0;
  for (auto& c : hal::host::display_calls()) n += c.kind == hal::host::DisplayCall::Show || c.kind == hal::host::DisplayCall::ShowWindow;
  return n;
}

void setUp() {
  hal::host::reset_all();
  sys::watchdog::set_feed(nullptr);
  g_feeds = 0;
  sh::library_reset();
  sh::library_set_open_handler(nullptr);
  sh::reset();
  g_opened.clear();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/lib_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
}
void tearDown() {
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

static void small_card() {
  put("/books/alpha.epub", "aaaa");
  put("/books/Zebra Tales.TXT", "zzzzzz");
  put("/books/fiction/deep/mist.epub", "mmm");
  put("/books/fiction/Beta Quest.epub", "bbbbb");
  put("/books/notes.pdf", "no");
  put("/books/.hidden.epub", "no");
  put("/books/readme", "no");
  put("/books/tiny/gamma.txt", "g");
  put_state("/books/Zebra Tales.TXT", 6, "Zebra Tales", 200, 41);
  put_state("/books/fiction/deep/mist.epub", 3, "Mist of Avalon", 100, 7);
  mount_card();
}

static void press(Key k) { sh::library_screen.key(k, false); }

void test_scan_recursive_sorted_recent_first() {
  small_card();
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(5, sh::library_count());
  TEST_ASSERT_EQUAL_STRING("/books/Zebra Tales.TXT", sh::library_path(0));  // updated 200
  TEST_ASSERT_EQUAL_STRING("/books/fiction/deep/mist.epub", sh::library_path(1));  // updated 100
  TEST_ASSERT_EQUAL_STRING("Mist of Avalon", sh::library_title(1));        // title from state.json
  TEST_ASSERT_EQUAL_STRING("/books/alpha.epub", sh::library_path(2));      // then A-Z by name
  TEST_ASSERT_EQUAL_STRING("/books/fiction/Beta Quest.epub", sh::library_path(3));
  TEST_ASSERT_EQUAL_STRING("/books/tiny/gamma.txt", sh::library_path(4));
  TEST_ASSERT_EQUAL_STRING("Beta Quest", sh::library_title(3));            // file stem without extension
  sh::library_screen.leave();
}

void test_marks_pct_not_taken_from_bookmarks() {
  small_card();
  sh::library_screen.enter();
  sh::library_screen.draw();  // pct 41 for Zebra (the bookmark's 99 must not win); checked via golden
  check_golden("library");
  sh::library_screen.leave();
}

// A state.json "author" shows on the second line (long ones are cut); a very long title is cut too.
void test_author_and_long_title_rows() {
  mount_card();
  put("/books/a.epub", "x");
  put("/books/b.epub", "xx");
  char id[9];
  sys::fsutil::id8("/books/a.epub", 1, id);
  put(std::string("/data/books/") + id + "/state.json",
      "{\"v\":1,\"path\":\"/books/a.epub\",\"title\":\"The Voyage of the Very Patient Surveyor Across The Whole Wide Sea\","
      "\"author\":\"Ursula Marigold Featherstonehaugh-Cholmondeley the Third\",\"spine\":0,\"char\":0,\"pct\":58,\"updated\":1790000000}");
  sys::fsutil::id8("/books/b.epub", 2, id);
  put(std::string("/data/books/") + id + "/state.json",
      "{\"v\":1,\"path\":\"/books/b.epub\",\"title\":\"Short\",\"author\":\"A. Writer\",\"pct\":3,\"updated\":1780000000}");
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(2, sh::library_count());
  sh::library_screen.draw();
  check_golden("library_authors");
  sh::library_screen.leave();
}

void test_keys_open_back_wrap() {
  small_card();
  sh::library_set_open_handler(on_open);
  sh::push(&sh::home_screen);
  sh::push(&sh::library_screen);
  TEST_ASSERT_EQUAL(2, sh::stack().depth());
  press(Key::Prev);  // wraps to the last
  TEST_ASSERT_EQUAL(sh::library_count() - 1, sh::library_selected());
  press(Key::Next);
  TEST_ASSERT_EQUAL(0, sh::library_selected());
  press(Key::Right);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("/books/fiction/deep/mist.epub", g_opened.c_str());
  press(Key::Back);
  TEST_ASSERT_EQUAL(1, sh::stack().depth());
}

void test_empty_and_no_card() {
  mount_card();
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(0, sh::library_count());
  press(Key::Next);
  press(Key::Ok);  // nothing to open, nothing to crash
  sh::library_screen.draw();
  check_golden("library_empty");
  sh::library_screen.leave();
  hal::host::fs_set_root(nullptr);
  hal::fs::unmount();
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(0, sh::library_count());
  sh::library_screen.draw();
  sh::library_screen.leave();
}

void test_500_books_never_opened() {
  for (int i = 0; i < 500; i++) {
    char rel[96];
    snprintf(rel, sizeof rel, "/books/shelf%02d/book%03d.epub", i % 25, i);
    put(rel, "x");
    chmod((g_tmp + rel).c_str(), 0);  // unreadable: a scan that opened a book would fail or skip it
  }
  for (int i = 0; i < 60; i++) {  // 60 recents; book i has updated = 1000 + i
    char rel[96];
    snprintf(rel, sizeof rel, "/books/shelf%02d/book%03d.epub", i % 25, i);
    char t[32];
    snprintf(t, sizeof t, "Recent %02d", i);
    put_state(rel, 1, t, 1000 + i, i % 100);
  }
  mount_card();
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(500, sh::library_count());
  TEST_ASSERT_EQUAL_STRING("Recent 59", sh::library_title(0));
  TEST_ASSERT_EQUAL_STRING("Recent 00", sh::library_title(59));
  TEST_ASSERT_EQUAL_STRING("book060", sh::library_title(60));  // the rest A-Z
  TEST_ASSERT_EQUAL_STRING("book499", sh::library_title(499));
  for (int i = 0; i < 20; i++) press(Key::Next);
  sh::library_screen.draw();
  check_golden("library_long");
  // the window is bounded by the display list (256 entries) however long the list is
  for (int i = 0; i < 480; i++) press(Key::Next);
  sh::library_screen.draw();
  TEST_ASSERT_EQUAL(0, sh::library_selected());  // 500 steps wrapped all the way round
  sh::library_screen.leave();
}

void test_scan_storage_is_psram() {
  small_card();
  const uint32_t before = hal::power::psram_free();
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(5, sh::library_count());
  TEST_ASSERT_TRUE(hal::power::psram_free() + budget::LIBRARY_ARENA <= before);  // the arena came from PSRAM
  sh::library_screen.leave();
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());  // and went back on leave
}

void test_selection_stays_in_window() {
  for (int i = 0; i < 40; i++) {
    char rel[64];
    snprintf(rel, sizeof rel, "/books/b%02d.txt", i);
    put(rel, "x");
  }
  mount_card();
  sh::library_screen.enter();
  TEST_ASSERT_TRUE(sh::library_rows_per_page() >= 8);
  for (int i = 0; i < 39; i++) {
    press(Key::Next);
    sh::library_screen.draw();
  }
  TEST_ASSERT_EQUAL(39, sh::library_selected());
  sh::library_screen.leave();
}

void test_overlong_path_says_so_instead_of_ignoring_ok() {
  std::string deep = "/books";
  for (int i = 0; i < 3; i++) deep += "/" + std::string(36, 'a' + i);
  put(deep + "/long.epub", "x");
  put("/books/short.epub", "x");
  mount_card();
  sh::library_set_open_handler(on_open);
  sh::push(&sh::home_screen);
  sh::push(&sh::library_screen);
  TEST_ASSERT_EQUAL(2, sh::library_count());
  TEST_ASSERT_TRUE(strlen(sh::library_path(0)) > sys::fsutil::PATH_MAX_LEN);  // sorts first: "long" < "short"
  press(Key::Ok);
  TEST_ASSERT_TRUE(g_opened.empty());
  TEST_ASSERT_EQUAL_STRING("Path too long", sh::library_message());
  sh::library_screen.draw();  // the notice replaces the footer text
  press(Key::Next);           // any key clears it
  TEST_ASSERT_EQUAL_STRING("", sh::library_message());
  press(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("/books/short.epub", g_opened.c_str());
  // a handler that refuses gives a message too
  sh::library_set_open_handler([](const char*) { return false; });
  press(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("Cannot open this book", sh::library_message());
}

void test_large_scan_shows_working_and_feeds_the_watchdog() {
  sys::watchdog::set_feed(count_feed);
  for (int i = 0; i < 250; i++) {
    char rel[64];
    snprintf(rel, sizeof rel, "/books/s%02d/b%03d.txt", i % 10, i);
    put(rel, "x");
  }
  mount_card();
  hal::host::display_clear_calls();
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(250, sh::library_count());
  TEST_ASSERT_EQUAL_MESSAGE(1, shows(), "one Working frame during the scan");
  TEST_ASSERT_TRUE_MESSAGE(g_feeds >= 10, "the task watchdog is fed along the scan");
  sh::library_screen.leave();
}

void test_small_scan_shows_no_working_frame() {
  small_card();
  hal::host::display_clear_calls();
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(0, shows());
  sh::library_screen.leave();
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_scan_recursive_sorted_recent_first);
  RUN_TEST(test_marks_pct_not_taken_from_bookmarks);
  RUN_TEST(test_author_and_long_title_rows);
  RUN_TEST(test_keys_open_back_wrap);
  RUN_TEST(test_empty_and_no_card);
  RUN_TEST(test_500_books_never_opened);
  RUN_TEST(test_scan_storage_is_psram);
  RUN_TEST(test_selection_stays_in_window);
  RUN_TEST(test_overlong_path_says_so_instead_of_ignoring_ok);
  RUN_TEST(test_large_scan_shows_working_and_feeds_the_watchdog);
  RUN_TEST(test_small_scan_shows_no_working_frame);
  return UNITY_END();
}
