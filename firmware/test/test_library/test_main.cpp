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

#include "apps/nowreading.h"
#include "apps/shell.h"
#include "budget.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "sys/fsutil.h"
#include "reader/cover.h"
#include "sys/perf.h"
#include "sys/readstats.h"
#include "sys/watchdog.h"
#include "ui/widgets.h"

namespace apps::shell {
void library_set_open_handler(bool (*fn)(const char* path));
void library_reset();
int library_count();
const char* library_path(int i);
const char* library_title(int i);
int library_selected();
int library_visible_count();
const char* library_visible_path(int i);
const char* library_filter();
void library_open_search();
const char* library_message();
int library_rows_per_page();
void library_set_now_reading(bool on);
bool library_now_reading();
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
  sh::library_set_now_reading(false);  // the list tests start on the list; the Now Reading tests turn it on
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

// ---- search (Phase 7.5 R1): hold Ok opens the keyboard; the list filters by title or author ----
// A shadow keyboard fed the same presses knows where the focus is (see test_tz): each character is reached by the first
// (Next rows, Right columns) path that types it from there.
static ui::Keyboard g_shadow;
static void press_both(Key k) {
  press(k);
  g_shadow.key(k);
}
static void type_text(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::string want = std::string(g_shadow.text()) + *c;
    bool found = false;
    for (int dr = 0; dr < 8 && !found; dr++)
      for (int dc = 0; dc < 16 && !found; dc++) {
        ui::Keyboard t = g_shadow;
        for (int i = 0; i < dr; i++) t.key(Key::Next);
        for (int i = 0; i < dc; i++) t.key(Key::Right);
        t.key(Key::Ok);
        if (want != t.text()) continue;
        for (int i = 0; i < dr; i++) press_both(Key::Next);
        for (int i = 0; i < dc; i++) press_both(Key::Right);
        press_both(Key::Ok);
        found = true;
      }
    TEST_ASSERT_TRUE_MESSAGE(found, "key not found on the keyboard");
  }
}
static void submit() {
  for (int dr = 0; dr < 8; dr++)
    for (int dc = 0; dc < 16; dc++) {
      ui::Keyboard t = g_shadow;
      for (int i = 0; i < dr; i++) t.key(Key::Next);
      for (int i = 0; i < dc; i++) t.key(Key::Right);
      if (t.key(Key::Ok) != ui::Keyboard::Result::Submit) continue;
      for (int i = 0; i < dr; i++) press_both(Key::Next);
      for (int i = 0; i < dc; i++) press_both(Key::Right);
      press_both(Key::Ok);
      return;
    }
  TEST_FAIL_MESSAGE("no OK key on the keyboard");
}
// Opens the search by holding Ok, types `q` and submits.
static void search_for(const char* q, const char* initial = "") {
  sh::library_screen.key(Key::Ok, true);
  g_shadow.open("", initial, 95, false);
  type_text(q);
  submit();
}
static void put_book(const char* path, const char* title, const char* author, long updated) {
  put(path, "x");
  char id[9];
  sys::fsutil::id8(path, 1, id);
  char js[400];
  snprintf(js, sizeof js, "{\"v\":1,\"path\":\"%s\",\"title\":\"%s\",\"author\":\"%s\",\"pct\":10,\"updated\":%ld}", path, title,
           author, updated);
  put(std::string("/data/books/") + id + "/state.json", js);
}
static void search_card() {
  mount_card();
  put_book("/books/a.txt", "Caf\xC3\xA9 \xC3\x89toile", "Zo\xC3\xAB M\xC3\xBCller", 300);
  put_book("/books/b.txt", "The ODYSSEY", "Homer", 200);
  put_book("/books/c.txt", "\xC3\x85ngstr\xC3\xB6m Notes", "\xC3\x98rsted", 100);
}

void test_search_by_title_and_author_ignores_case_and_accents() {
  search_card();
  sh::library_screen.enter();
  TEST_ASSERT_EQUAL(3, sh::library_visible_count());
  sh::library_screen.key(Key::Ok, true);
  g_shadow.open("", "", 95, false);
  sh::library_screen.draw();
  check_golden("library_search_keyboard");
  type_text("etoile");
  submit();
  TEST_ASSERT_EQUAL_STRING("etoile", sh::library_filter());
  TEST_ASSERT_EQUAL(1, sh::library_visible_count());
  TEST_ASSERT_EQUAL_STRING("/books/a.txt", sh::library_visible_path(0));
  sh::library_screen.draw();
  check_golden("library_search_results");
  press(Key::Back);  // first Back drops the filter, the library stays
  TEST_ASSERT_EQUAL(3, sh::library_visible_count());
  TEST_ASSERT_EQUAL_STRING("", sh::library_filter());

  search_for("muller");  // author, ASCII for u-umlaut
  TEST_ASSERT_EQUAL(1, sh::library_visible_count());
  TEST_ASSERT_EQUAL_STRING("/books/a.txt", sh::library_visible_path(0));
  press(Key::Back);
  search_for("odyssey");  // the title is upper case
  TEST_ASSERT_EQUAL_STRING("/books/b.txt", sh::library_visible_path(0));
  press(Key::Back);
  search_for("angstrom");  // A-ring, o-umlaut
  TEST_ASSERT_EQUAL_STRING("/books/c.txt", sh::library_visible_path(0));
  press(Key::Back);
  search_for("orsted");  // O-slash in the author
  TEST_ASSERT_EQUAL_STRING("/books/c.txt", sh::library_visible_path(0));
  press(Key::Back);
  search_for("zoe etoile");  // every word must match, across title and author
  TEST_ASSERT_EQUAL(1, sh::library_visible_count());
  press(Key::Back);
  search_for("homer etoile");
  TEST_ASSERT_EQUAL(0, sh::library_visible_count());
  sh::library_screen.draw();
  check_golden("library_search_none");
  sh::library_screen.leave();
}

void test_search_opens_the_filtered_book_and_back_leaves_after_clearing() {
  search_card();
  sh::library_set_open_handler(on_open);
  sh::push(&sh::home_screen);
  sh::push(&sh::library_screen);
  search_for("homer");
  press(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("/books/b.txt", g_opened.c_str());
  press(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::library_screen);  // that Back cleared the filter
  press(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_search_cancel_keeps_the_list_and_empty_submit_clears() {
  search_card();
  sh::library_screen.enter();
  search_for("homer");
  TEST_ASSERT_EQUAL(1, sh::library_visible_count());
  sh::library_screen.key(Key::Ok, true);  // reopen with "homer" typed in
  press(Key::Back);                      // Cancel
  TEST_ASSERT_EQUAL_STRING("homer", sh::library_filter());
  TEST_ASSERT_EQUAL(1, sh::library_visible_count());
  sh::library_screen.key(Key::Ok, true);
  g_shadow.open("", "homer", 95, false);
  for (int i = 0; i < 5; i++) {  // delete the five letters, then submit empty
    bool done = false;
    for (int dr = 0; dr < 8 && !done; dr++)
      for (int dc = 0; dc < 16 && !done; dc++) {
        ui::Keyboard t = g_shadow;
        for (int k = 0; k < dr; k++) t.key(Key::Next);
        for (int k = 0; k < dc; k++) t.key(Key::Right);
        const size_t before = strlen(g_shadow.text());
        t.key(Key::Ok);
        if (strlen(t.text()) + 1 != before) continue;
        for (int k = 0; k < dr; k++) press_both(Key::Next);
        for (int k = 0; k < dc; k++) press_both(Key::Right);
        press_both(Key::Ok);
        done = true;
      }
    TEST_ASSERT_TRUE_MESSAGE(done, "no delete key");
  }
  submit();
  TEST_ASSERT_EQUAL_STRING("", sh::library_filter());
  TEST_ASSERT_EQUAL(3, sh::library_visible_count());
  sh::library_screen.leave();
}

void test_search_filter_of_500_books_feeds_the_watchdog_and_boosts() {
  sys::watchdog::set_feed(count_feed);
  for (int i = 0; i < 500; i++) {
    char rel[64];
    snprintf(rel, sizeof rel, "/books/tome%c%c.txt", (char)('a' + i / 26), (char)('a' + i % 26));
    put(rel, "x");
  }
  mount_card();
  sh::library_screen.enter();
  g_feeds = 0;
  const uint32_t boosts = sys::perf::boosts_started();
  search_for("tomeb");
  TEST_ASSERT_EQUAL(26, sh::library_visible_count());  // tomeba..tomebz
  TEST_ASSERT_TRUE(g_feeds >= 7);
  TEST_ASSERT_TRUE(sys::perf::boosts_started() > boosts);
  sh::library_screen.leave();
}

// ================================================================ Now Reading (Phase 8.5 N1)
namespace R = sys::readstats;
namespace nr = apps::nowreading;
constexpr int64_t T0 = 1794571200;  // 2026-11-13 12:00:00 UTC, a Friday

static std::string put_cover_book(int pct, int spine = 1) {
  Bytes b;
  TEST_ASSERT_TRUE(read_file("test/test_reader/cover_book.epub", b));
  put("/books/cover_book.epub", std::string(b.begin(), b.end()));
  char id[9];
  sys::fsutil::id8("/books/cover_book.epub", (uint32_t)b.size(), id);
  char js[400];
  snprintf(js, sizeof js,
           "{\"v\":1,\"path\":\"/books/cover_book.epub\",\"title\":\"The Long Voyage of the Slow Ship\",\"author\":\"A. Mariner\","
           "\"spine\":%d,\"char\":10,\"pct\":%d,\"updated\":%lld,\"marks\":[]}",
           spine, pct, (long long)(T0 - 600));
  put(std::string("/data/books/") + id + "/state.json", js);
  return id;
}
// A reading history for book `id`: `days` days back, each a session of `min` minutes (a page a minute).
static void read_days(const char* id, int days, int min) {
  for (int d = days; d >= 0; d--) {
    const int64_t start = T0 - (int64_t)d * 86400 - 7200;  // 10:00
    for (int i = 0; i < min; i++) R::on_page_turn(id, start + 60 * i);
    R::on_leave(start + 60 * (min - 1) + 30);
  }
}
static void nr_on() {
  hal::clock::set(T0);
  hal::host::power_set_battery({true, 87, 4012, false});
  sh::library_set_now_reading(true);
}

void test_nowreading_opens_first_with_cover_chapter_and_estimates() {
  mount_card();
  const std::string id = put_cover_book(40);
  read_days(id.c_str(), 3, 20);  // 4 days of about 19.5 min
  nr_on();
  sh::library_screen.enter();
  TEST_ASSERT_TRUE(sh::library_now_reading());
  TEST_ASSERT_EQUAL(0, sh::library_count());  // the list was not scanned
  TEST_ASSERT_TRUE(reader::cover::prepared(id.c_str()));  // the cover and the TOC were cached once
  char cp[64];
  reader::cover::cover_path(id.c_str(), cp, sizeof cp);
  TEST_ASSERT_TRUE(hal::fs::exists(cp));
  char ch[96];
  TEST_ASSERT_TRUE(reader::cover::chapter_title(id.c_str(), 1, ch, sizeof ch));
  TEST_ASSERT_EQUAL_STRING("Second Leg", ch);
  TEST_ASSERT_TRUE(reader::cover::chapter_title(id.c_str(), 0, ch, sizeof ch));
  TEST_ASSERT_EQUAL_STRING("First Leg", ch);
  sh::library_screen.draw();
  check_golden("nowreading");
  // a second visit uses the cache: the book may be gone from the cache dir's perspective, the figures do not change
  sh::library_screen.leave();
  sh::library_screen.enter();
  sh::library_screen.draw();
  check_golden("nowreading");
  sh::library_screen.leave();
}

void test_nowreading_figures() {
  mount_card();
  const std::string id = put_cover_book(40);
  read_days(id.c_str(), 3, 20);
  hal::clock::set(T0);
  nr::Book b;
  TEST_ASSERT_TRUE(nr::latest(&b));
  TEST_ASSERT_EQUAL_STRING(id.c_str(), b.id);
  TEST_ASSERT_EQUAL(40, b.pct);
  TEST_ASSERT_EQUAL(1, b.spine);
  nr::prepare(b, false);  // the cover and chapter cache
  nr::Data d;
  nr::fill(&d, b, T0);
  // 4 sessions of 19 min 30 s = 4680 s over 4 days
  TEST_ASSERT_EQUAL_STRING("1h 18m", d.fig[0].value);
  TEST_ASSERT_EQUAL_STRING("Reading Time", d.fig[0].label);
  TEST_ASSERT_EQUAL_STRING("1h 57m", d.fig[1].value);  // 4680 * 60 / 40 = 7020 s
  TEST_ASSERT_EQUAL_STRING("Time Left", d.fig[1].label);
  TEST_ASSERT_EQUAL_STRING("40%", d.fig[2].value);
  TEST_ASSERT_EQUAL_STRING("20m", d.fig[3].value);  // 1170 s a day
  TEST_ASSERT_EQUAL_STRING("1.0", d.fig[4].value);  // 80 pages in 78 min
  TEST_ASSERT_EQUAL_STRING("4 days", d.fig[5].value);
  TEST_ASSERT_EQUAL_STRING("Started Nov 10", d.fig[5].label);
  TEST_ASSERT_EQUAL_STRING("Nov 19", d.fig[6].value);  // 7020 / 1170 = 6 more days from Nov 13
  TEST_ASSERT_EQUAL_STRING("Est. Finish Date", d.fig[6].label);
  TEST_ASSERT_EQUAL(4, d.streak);
  TEST_ASSERT_EQUAL(R::kMorning, d.tod);  // 10:00 UTC
  TEST_ASSERT_EQUAL_STRING("Second Leg", d.chapter);
}

void test_nowreading_without_data_shows_dashes_and_placeholder() {
  mount_card();
  put("/books/Plain Story.txt", "a plain text file");
  put_state("/books/Plain Story.txt", 17, "Plain Story With A Rather Long Title That Wraps", (long)(T0 - 100), 0);
  nr_on();
  sh::library_screen.enter();
  TEST_ASSERT_TRUE(sh::library_now_reading());
  sh::library_screen.draw();
  check_golden("nowreading_nodata");
  sh::library_screen.leave();
}

void test_nowreading_finished_book() {
  mount_card();
  const std::string id = put_cover_book(100, 1);
  read_days(id.c_str(), 5, 30);
  hal::clock::set(T0);
  nr::Book b;
  TEST_ASSERT_TRUE(nr::latest(&b));
  nr::Data d;
  nr::fill(&d, b, T0);
  TEST_ASSERT_EQUAL_STRING("Finished Date", d.fig[6].label);
  TEST_ASSERT_EQUAL_STRING("Nov 13", d.fig[6].value);
  TEST_ASSERT_EQUAL_STRING("0m", d.fig[1].value);
  TEST_ASSERT_EQUAL_STRING("100%", d.fig[2].value);
  nr_on();
  sh::library_screen.enter();
  sh::library_screen.draw();
  check_golden("nowreading_finished");
  sh::library_screen.leave();
}

void test_nowreading_reader_buckets() {
  TEST_ASSERT_EQUAL_STRING("Morning", nr::tod_name(R::kMorning));
  TEST_ASSERT_EQUAL_STRING("Afternoon", nr::tod_name(R::kAfternoon));
  TEST_ASSERT_EQUAL_STRING("Evening", nr::tod_name(R::kEvening));
  TEST_ASSERT_EQUAL_STRING("Night", nr::tod_name(R::kNight));
  char s[16];
  nr::format_duration(45 * 60, s, sizeof s);
  TEST_ASSERT_EQUAL_STRING("45m", s);
  nr::format_duration(3600 + 5 * 60, s, sizeof s);
  TEST_ASSERT_EQUAL_STRING("1h 05m", s);
}

void test_nowreading_night_reader_golden() {
  mount_card();
  const std::string id = put_cover_book(55, 0);
  for (int d = 6; d >= 0; d--) {  // nightly reading at 22:00
    const int64_t start = T0 - (int64_t)d * 86400 + 10 * 3600;
    for (int i = 0; i < 25; i++) R::on_page_turn(id.c_str(), start + 60 * i);
    R::on_leave(start + 60 * 24 + 30);
  }
  nr_on();
  sh::library_screen.enter();
  sh::library_screen.draw();
  check_golden("nowreading_night");
  sh::library_screen.leave();
}

void test_nowreading_not_used_without_a_book_or_when_the_file_is_gone() {
  mount_card();
  nr_on();
  sh::library_screen.enter();  // no state files at all
  TEST_ASSERT_FALSE(sh::library_now_reading());
  sh::library_screen.leave();
  put_state("/books/ghost.epub", 5, "Ghost", (long)(T0 - 10), 30);  // state, but no book file
  sh::library_screen.enter();
  TEST_ASSERT_FALSE(sh::library_now_reading());
  sh::library_screen.leave();
}

void test_nowreading_keys() {
  mount_card();
  put_cover_book(40);
  nr_on();
  sh::library_set_open_handler(on_open);
  sh::push(&sh::home_screen);
  sh::push(&sh::library_screen);
  TEST_ASSERT_TRUE(sh::library_now_reading());
  // Read (Right): resumes the book
  press(Key::Right);
  TEST_ASSERT_EQUAL_STRING("/books/cover_book.epub", g_opened.c_str());
  g_opened.clear();
  // Menu (hold Back): opens the book too (the reader then opens its menu)
  sh::library_screen.key(Key::Back, true);
  TEST_ASSERT_EQUAL_STRING("/books/cover_book.epub", g_opened.c_str());
  TEST_ASSERT_TRUE(sh::library_now_reading());
  // Browse (Ok): the full list, Back returns to Now Reading, holding Back leaves
  press(Key::Ok);
  TEST_ASSERT_FALSE(sh::library_now_reading());
  TEST_ASSERT_EQUAL(1, sh::library_count());
  press(Key::Back);
  TEST_ASSERT_TRUE(sh::library_now_reading());
  TEST_ASSERT_EQUAL(2, sh::stack().depth());
  // Settings (Left)
  press(Key::Left);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::settings_screen);
  sh::stack().pop();  // back to the library: enter() shows Now Reading again
  TEST_ASSERT_TRUE(sh::library_now_reading());
  press(Key::Back);  // Back: Home (session 1: Back used to open the menu, with no way out)
  TEST_ASSERT_EQUAL(1, sh::stack().depth());
}

void test_nowreading_hint_bar_says_back_browse_settings_read() {
  mount_card();
  put_cover_book(40);
  nr_on();
  sh::library_screen.enter();
  ui::chrome::rec::set_hook([](const ui::chrome::rec::Event& e) {
    static const char* const want[4] = {"back", "browse", "settings", "read"};
    if (e.kind == ui::chrome::rec::Kind::Hint) TEST_ASSERT_EQUAL_STRING(want[e.anchor], e.text);
  });
  sh::library_screen.draw();
  ui::chrome::rec::set_hook(nullptr);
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
  RUN_TEST(test_search_by_title_and_author_ignores_case_and_accents);
  RUN_TEST(test_search_opens_the_filtered_book_and_back_leaves_after_clearing);
  RUN_TEST(test_search_cancel_keeps_the_list_and_empty_submit_clears);
  RUN_TEST(test_search_filter_of_500_books_feeds_the_watchdog_and_boosts);
  RUN_TEST(test_nowreading_opens_first_with_cover_chapter_and_estimates);
  RUN_TEST(test_nowreading_figures);
  RUN_TEST(test_nowreading_without_data_shows_dashes_and_placeholder);
  RUN_TEST(test_nowreading_finished_book);
  RUN_TEST(test_nowreading_reader_buckets);
  RUN_TEST(test_nowreading_night_reader_golden);
  RUN_TEST(test_nowreading_not_used_without_a_book_or_when_the_file_is_gone);
  RUN_TEST(test_nowreading_keys);
  RUN_TEST(test_nowreading_hint_bar_says_back_browse_settings_read);
  return UNITY_END();
}
