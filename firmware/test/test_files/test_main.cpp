// test_files (Phase 7.5 R6): the Files app on the host HAL, driven key by key. Listing and sort, navigation, free space,
// delete (confirm; folders recursive with a count; /data needs a second confirm; /data itself and the card root are
// never deletable), rename (keyboard), move (folder picker), new folder, Working frame and watchdog feeding.
// Goldens in test/golden/files_*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/files.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "sys/watchdog.h"

namespace H = hal::host;
namespace sh = apps::shell;
using input::Key;
using sh::FilesPhase;
typedef std::vector<uint8_t> Bytes;

constexpr int64_t T0 = 1794571200;
static const char* kSd = "/tmp/sw_test_files_sd";
static int g_feeds = 0;
static void count_feed() { g_feeds++; }

static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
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

static void put(const std::string& rel, size_t n = 1) {
  std::string full = std::string(kSd) + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  std::string data(n, 'x');
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static bool has(const char* p) { return hal::fs::exists(p); }

static const ui::Screen& top() { return *sh::stack().top(); }
static void k(Key key, bool held = false) { top().key(key, held); }
static void draw() { top().draw(); }
static int shows() {
  int n = 0;
  for (auto& c : H::display_calls()) n += c.kind == H::DisplayCall::Show || c.kind == H::DisplayCall::ShowWindow;
  return n;
}

// the standard card: books (3 files + a folder), ships, data (system), cache
static void fill_card() {
  put("/books/Zebra.epub", 3 * 1024 * 1024);
  put("/books/alpha.txt", 2048);
  put("/books/Notes.md", 10);
  put("/books/Novels/one.epub", 100);
  put("/books/Novels/two.epub", 100);
  put("/ships/hello.lua", 300);
  put("/data/settings.json", 50);
  put("/data/books/abc/state.json", 80);
  put("/cache/x.bin", 4);
}

void setUp() {
  H::reset_all();
  sys::watchdog::set_feed(count_feed);
  g_feeds = 0;
  sh::reset();
  sh::files_reset();
  sh::files_set_free_override(12ll * 1024 * 1024 * 1024 + 300ll * 1024 * 1024);  // the host disk's free space varies
  hal::clock::set(T0);
  H::power_set_battery({true, 87, 4012, false});
  (void)!system("rm -rf /tmp/sw_test_files_sd; mkdir -p /tmp/sw_test_files_sd");
  H::fs_set_root(kSd);
  hal::fs::mount();
  fill_card();
  sh::stack().push(&sh::home_screen);
  sh::stack().push(&sh::files_screen);
}
void tearDown() {
  sh::files_reset();
  sh::reset();
  sys::watchdog::set_feed(nullptr);
  H::fs_set_root(nullptr);
}

static int index_of(const char* name) {
  for (int i = 0; i < sh::files_count(); i++)
    if (!strcmp(sh::files_name(i), name)) return i;
  return -1;
}
static void select(const char* name) {
  const int want = index_of(name);
  TEST_ASSERT_TRUE_MESSAGE(want >= 0, name);
  for (int guard = 0; sh::files_selected() != want && guard < 64; guard++) k(Key::Next);
  TEST_ASSERT_EQUAL(want, sh::files_selected());
}
static void enter_dir(const char* name) {
  select(name);
  k(Key::Ok);
}

// Keyboard driving (as the Focus test): the key sequence that reaches a character on a fresh keyboard.
template <typename P>
static std::vector<Key> path_to(P pred) {
  ui::Keyboard probe;
  probe.open("x", "", 63, false);
  for (int row = 0; row < 8; row++) {
    ui::Keyboard r = probe;
    for (int col = 0; col < 16; col++) {
      if (pred(r)) {
        std::vector<Key> keys;
        for (int i = 0; i < row; i++) keys.push_back(Key::Next);
        for (int i = 0; i < col; i++) keys.push_back(Key::Right);
        return keys;
      }
      r.key(Key::Right);
    }
    probe.key(Key::Next);
  }
  TEST_FAIL_MESSAGE("key not found on the keyboard");
  return {};
}
static void type(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::vector<Key> keys = path_to([&](ui::Keyboard& kb) {
      ui::Keyboard t = kb;
      t.key(Key::Ok);
      return strlen(t.text()) == 1 && t.text()[0] == *c;
    });
    for (Key key : keys) k(key);
    k(Key::Ok);
    for (size_t i = 0; i < keys.size(); i++) k(keys[i] == Key::Next ? Key::Prev : Key::Left);
  }
}
static void submit() {
  const std::vector<Key> keys = path_to([](ui::Keyboard& kb) {
    ui::Keyboard t = kb;
    return t.key(Key::Ok) == ui::Keyboard::Result::Submit;
  });
  for (Key key : keys) k(key);
  k(Key::Ok);
}

// Dialog: option i of the open dialog (selection starts at option 0 unless noted)
static void choose(int i) {
  for (int n = 0; n < i; n++) k(Key::Next);
  k(Key::Ok);
}

// ---------------------------------------------------------------- tests

static void test_root_listing_and_goldens() {
  TEST_ASSERT_EQUAL_STRING("/", sh::files_dir());
  TEST_ASSERT_EQUAL(4, sh::files_count());  // books cache data ships, A-Z
  TEST_ASSERT_EQUAL_STRING("books", sh::files_name(0));
  TEST_ASSERT_EQUAL_STRING("cache", sh::files_name(1));
  TEST_ASSERT_EQUAL_STRING("data", sh::files_name(2));
  TEST_ASSERT_EQUAL_STRING("ships", sh::files_name(3));
  draw();
  check_golden("files_root");
}

static void test_folder_listing_sort_and_free_space() {
  enter_dir("books");
  TEST_ASSERT_EQUAL_STRING("/books", sh::files_dir());
  // folders first, then files A-Z ignoring case
  TEST_ASSERT_EQUAL_STRING("Novels", sh::files_name(0));
  TEST_ASSERT_TRUE(sh::files_is_dir(0));
  TEST_ASSERT_EQUAL_STRING("alpha.txt", sh::files_name(1));
  TEST_ASSERT_EQUAL_STRING("Notes.md", sh::files_name(2));
  TEST_ASSERT_EQUAL_STRING("Zebra.epub", sh::files_name(3));
  draw();
  check_golden("files_books");
  // sort by size: biggest file first, folders stay on top
  k(Key::Ok, true);  // menu (on the folder)
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Menu);
  // Menu on a folder: Delete, Rename, Move, More...
  choose(3);
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::More);
  choose(1);  // New folder, Sort
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(sh::files_sort() == sh::FilesSort::Size);
  TEST_ASSERT_EQUAL_STRING("Novels", sh::files_name(0));
  TEST_ASSERT_EQUAL_STRING("Zebra.epub", sh::files_name(1));
  TEST_ASSERT_EQUAL_STRING("alpha.txt", sh::files_name(2));
  TEST_ASSERT_EQUAL_STRING("Notes.md", sh::files_name(3));
  // by type: .epub, .md, .txt
  k(Key::Ok, true);
  choose(3);
  choose(1);
  TEST_ASSERT_TRUE(sh::files_sort() == sh::FilesSort::Type);
  TEST_ASSERT_EQUAL_STRING("Zebra.epub", sh::files_name(1));
  TEST_ASSERT_EQUAL_STRING("Notes.md", sh::files_name(2));
  TEST_ASSERT_EQUAL_STRING("alpha.txt", sh::files_name(3));
  draw();
  check_golden("files_books_by_type");
}

static void test_navigation() {
  enter_dir("books");
  enter_dir("Novels");
  TEST_ASSERT_EQUAL_STRING("/books/Novels", sh::files_dir());
  TEST_ASSERT_EQUAL(2, sh::files_count());
  k(Key::Back);
  TEST_ASSERT_EQUAL_STRING("/books", sh::files_dir());
  TEST_ASSERT_EQUAL_STRING("Novels", sh::files_name(sh::files_selected()));  // came from there
  k(Key::Back);
  TEST_ASSERT_EQUAL_STRING("/", sh::files_dir());
  TEST_ASSERT_EQUAL_STRING("books", sh::files_name(sh::files_selected()));
  k(Key::Back);  // at the card root: leave to Home
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

static void test_delete_file_confirms_and_cancel_is_default() {
  enter_dir("books");
  select("Notes.md");
  k(Key::Ok);  // a file: menu
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Menu);
  choose(0);  // Delete
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Confirm);
  draw();
  check_golden("files_confirm_file");
  k(Key::Ok);  // default option = Cancel
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(has("/books/Notes.md"));
  k(Key::Ok);
  choose(0);
  choose(1);  // Delete
  TEST_ASSERT_FALSE(has("/books/Notes.md"));
  TEST_ASSERT_TRUE(index_of("Notes.md") < 0);
  TEST_ASSERT_EQUAL_STRING("Deleted file", sh::files_message());
  // Back out of the dialog also cancels
  select("alpha.txt");
  k(Key::Ok);
  choose(0);
  k(Key::Back);
  TEST_ASSERT_TRUE(has("/books/alpha.txt"));
}

static void test_delete_folder_recursive_with_count_and_working() {
  put("/books/Novels/deep/three.epub", 10);
  enter_dir("books");
  select("Novels");
  k(Key::Ok, true);
  choose(0);  // Delete
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Confirm);
  draw();  // "3 files and 1 folder"
  check_golden("files_confirm_folder");
  H::display_clear_calls();
  g_feeds = 0;
  k(Key::Next);
  k(Key::Ok);  // Delete
  TEST_ASSERT_FALSE(has("/books/Novels"));
  TEST_ASSERT_TRUE(has("/books/Zebra.epub"));
  TEST_ASSERT_TRUE(g_feeds >= 5);
  TEST_ASSERT_TRUE(shows() >= 1);  // the Working frame
  TEST_ASSERT_EQUAL_STRING("Deleted folder", sh::files_message());
}

static void test_system_files_locked_and_double_confirm() {
  enter_dir("data");
  TEST_ASSERT_EQUAL_STRING("/data", sh::files_dir());
  draw();
  check_golden("files_data_locked");
  select("settings.json");
  k(Key::Ok);
  choose(0);  // Delete
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::ConfirmSystem);
  draw();
  check_golden("files_confirm_system");
  k(Key::Ok);  // Cancel
  TEST_ASSERT_TRUE(has("/data/settings.json"));
  k(Key::Ok);
  choose(0);
  choose(1);  // Continue: the second confirm
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Confirm);
  TEST_ASSERT_TRUE(has("/data/settings.json"));
  choose(1);  // Delete
  TEST_ASSERT_FALSE(has("/data/settings.json"));
}

static void test_main_folder_delete_asks_twice() {
  select("cache");
  k(Key::Ok, true);
  choose(0);  // Delete
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::ConfirmSystem);
  draw();
  check_golden("files_confirm_main_folder");
  k(Key::Ok);  // Cancel
  TEST_ASSERT_TRUE(has("/cache/x.bin"));
  select("cache");
  k(Key::Ok, true);
  choose(0);
  choose(1);  // Continue: the normal confirm with the counts
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Confirm);
  TEST_ASSERT_TRUE(has("/cache/x.bin"));
  choose(1);  // Delete
  TEST_ASSERT_FALSE(has("/cache/x.bin"));
}

// Moves /data/settings.json into /ships through the picker.
static void move_settings_to_ships() {
  enter_dir("data");
  select("settings.json");
  k(Key::Ok);
  choose(2);  // Move
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Picker);
  k(Key::Back);  // card root
  k(Key::Next);  // the selection stays on "data" after going up: /ships is next
  k(Key::Ok);  // into /ships
  TEST_ASSERT_EQUAL_STRING("/ships", sh::files_picker_dir());
  k(Key::Ok);  // Move here
}
static void test_moving_out_of_data_asks_again_cancel() {
  move_settings_to_ships();
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::ConfirmSystem);
  TEST_ASSERT_TRUE(has("/data/settings.json"));
  draw();
  check_golden("files_confirm_move_out");
  k(Key::Ok);  // Cancel
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(has("/data/settings.json"));
  TEST_ASSERT_FALSE(has("/ships/settings.json"));
}
static void test_moving_out_of_data_asks_again_continue() {
  move_settings_to_ships();
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::ConfirmSystem);
  choose(1);  // Continue
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_FALSE(has("/data/settings.json"));
  TEST_ASSERT_TRUE(has("/ships/settings.json"));
}
static void test_moving_inside_data_does_not_ask() {
  enter_dir("data");
  select("settings.json");
  k(Key::Ok);
  choose(2);  // Move, picker starts in /data
  k(Key::Next);  // /data/books
  k(Key::Ok);    // descend
  TEST_ASSERT_EQUAL_STRING("/data/books", sh::files_picker_dir());
  k(Key::Ok);  // Move here: still under /data, no extra question
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(has("/data/books/settings.json"));
}

static void test_data_dir_and_root_cannot_be_deleted() {
  select("data");
  k(Key::Ok, true);
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Menu);
  // no Delete, no Rename, no Move: the only option is More...
  choose(0);
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::More);
  k(Key::Back);
  TEST_ASSERT_TRUE(has("/data/settings.json"));
  TEST_ASSERT_TRUE(has("/data"));
  // the fixed folders cannot be renamed or moved either: books offers Delete and More only
  select("books");
  k(Key::Ok, true);
  choose(1);  // More..., not Rename
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::More);
}

static void test_unmanaged_entries_have_no_actions() {
  put("/System Volume Information/x", 1);
  put("/stray.txt", 1);
  k(Key::Back);  // leave and re-enter to rescan
  sh::stack().push(&sh::files_screen);
  select("stray.txt");
  k(Key::Ok);  // menu with More only
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Menu);
  choose(0);
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::More);
  k(Key::Back);
  TEST_ASSERT_TRUE(has("/stray.txt"));
}

static void test_rename() {
  put("/books/old", 5);
  enter_dir("books");
  select("old");
  k(Key::Ok);
  choose(1);  // Rename
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Rename);
  draw();
  check_golden("files_rename");
  type("x");
  submit();
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(has("/books/oldx"));
  TEST_ASSERT_FALSE(has("/books/old"));
  TEST_ASSERT_EQUAL_STRING("oldx", sh::files_name(sh::files_selected()));
  TEST_ASSERT_EQUAL_STRING("Renamed", sh::files_message());
  // a clash keeps the keyboard open with a message
  select("oldx");
  k(Key::Ok);
  choose(1);
  type("y");
  put("/books/oldxy", 1);
  submit();
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Rename);
  TEST_ASSERT_EQUAL_STRING("Already exists", sh::files_message());
  TEST_ASSERT_TRUE(has("/books/oldx"));
  k(Key::Back);  // cancel
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
}

static void test_new_folder() {
  enter_dir("books");
  k(Key::Ok, true);  // menu on the first item (a folder)
  choose(3);         // More...
  choose(0);         // New folder
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::NewFolder);
  type("z");
  submit();
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(has("/books/z"));
  TEST_ASSERT_EQUAL_STRING("z", sh::files_name(sh::files_selected()));
  // not at the card root: More offers only Sort there
  k(Key::Back);
  TEST_ASSERT_EQUAL_STRING("/", sh::files_dir());
  k(Key::Ok, true);  // "books": Delete, More...
  choose(1);
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::More);
  choose(0);
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(sh::files_sort() == sh::FilesSort::Size);
}

static void test_move_with_picker() {
  enter_dir("books");
  select("Zebra.epub");
  k(Key::Ok);
  choose(2);  // Move
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Picker);
  TEST_ASSERT_EQUAL_STRING("/books", sh::files_picker_dir());
  TEST_ASSERT_EQUAL(1, sh::files_picker_count());  // Novels
  draw();
  check_golden("files_picker");
  k(Key::Ok);  // "Move here" in the same folder
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Picker);
  TEST_ASSERT_EQUAL_STRING("Already in this folder", sh::files_message());
  k(Key::Back);  // up: card root
  TEST_ASSERT_EQUAL_STRING("/", sh::files_picker_dir());
  k(Key::Prev);  // selection was on "books": back to "Move here"
  k(Key::Ok);    // Move here at the root: refused, stays
  TEST_ASSERT_EQUAL_STRING("Not allowed here", sh::files_message());
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Picker);
  TEST_ASSERT_TRUE(has("/books/Zebra.epub"));
  for (int i = 0; i < 4; i++) k(Key::Next);  // from Move here: books, cache, data, ships
  k(Key::Ok);                                // descend into /ships
  TEST_ASSERT_EQUAL_STRING("/ships", sh::files_picker_dir());
  k(Key::Ok);  // Move here
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(has("/ships/Zebra.epub"));
  TEST_ASSERT_FALSE(has("/books/Zebra.epub"));
  TEST_ASSERT_TRUE(index_of("Zebra.epub") < 0);
  TEST_ASSERT_EQUAL_STRING("Moved to /ships", sh::files_message());
}

static void test_move_refuses_a_clash_and_stays_in_the_picker() {
  put("/ships/alpha.txt", 1);
  enter_dir("books");
  select("alpha.txt");
  k(Key::Ok);
  choose(2);
  k(Key::Back);
  for (int i = 0; i < 3; i++) k(Key::Next);
  k(Key::Ok);
  k(Key::Ok);  // Move here: /ships/alpha.txt exists
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Picker);
  TEST_ASSERT_EQUAL_STRING("Already exists", sh::files_message());
  TEST_ASSERT_TRUE(has("/books/alpha.txt"));
  k(Key::Back);  // up to the root, Back again: cancel the picker
  k(Key::Back);
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
}

static void test_move_folder() {
  enter_dir("books");
  select("Novels");
  k(Key::Ok, true);
  choose(2);
  k(Key::Back);
  for (int i = 0; i < 3; i++) k(Key::Next);
  k(Key::Ok);
  k(Key::Ok);
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::List);
  TEST_ASSERT_TRUE(has("/ships/Novels/one.epub"));
  TEST_ASSERT_FALSE(has("/books/Novels"));
}

static void test_move_into_itself_is_hidden_and_refused() {
  enter_dir("books");
  select("Novels");
  k(Key::Ok, true);
  choose(2);  // Move
  TEST_ASSERT_TRUE(sh::files_phase() == FilesPhase::Picker);
  TEST_ASSERT_EQUAL(0, sh::files_picker_count());  // Novels itself is not offered
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_root_listing_and_goldens);
  RUN_TEST(test_folder_listing_sort_and_free_space);
  RUN_TEST(test_navigation);
  RUN_TEST(test_delete_file_confirms_and_cancel_is_default);
  RUN_TEST(test_delete_folder_recursive_with_count_and_working);
  RUN_TEST(test_system_files_locked_and_double_confirm);
  RUN_TEST(test_main_folder_delete_asks_twice);
  RUN_TEST(test_moving_out_of_data_asks_again_cancel);
  RUN_TEST(test_moving_out_of_data_asks_again_continue);
  RUN_TEST(test_moving_inside_data_does_not_ask);
  RUN_TEST(test_data_dir_and_root_cannot_be_deleted);
  RUN_TEST(test_unmanaged_entries_have_no_actions);
  RUN_TEST(test_rename);
  RUN_TEST(test_new_folder);
  RUN_TEST(test_move_with_picker);
  RUN_TEST(test_move_refuses_a_clash_and_stays_in_the_picker);
  RUN_TEST(test_move_folder);
  RUN_TEST(test_move_into_itself_is_hidden_and_refused);
  return UNITY_END();
}
