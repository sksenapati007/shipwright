// test_fileops (Phase 7.5 R6): recursive delete with progress and counts, protection of the card root and /data,
// move / rename / new folder rules, path_ok on every entry point, watchdog feeding.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>

#include "hal/host/hooks.h"
#include "sys/fileops.h"
#include "sys/watchdog.h"

using namespace sys::fileops;
static std::string g_tmp;
static int g_feeds = 0;
static void count_feed() { g_feeds++; }

static void put(const std::string& rel, const std::string& data = "x") {
  std::string full = g_tmp + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static bool has(const char* p) { return hal::fs::exists(p); }

void setUp() {
  hal::host::reset_all();
  g_feeds = 0;
  sys::watchdog::set_feed(count_feed);
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/fops_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}
void tearDown() {
  sys::watchdog::set_feed(nullptr);
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
}

static void test_names() {
  TEST_ASSERT_TRUE(name_ok("a.epub"));
  TEST_ASSERT_TRUE(name_ok("My Book (2).txt"));
  TEST_ASSERT_FALSE(name_ok(""));
  TEST_ASSERT_FALSE(name_ok("."));
  TEST_ASSERT_FALSE(name_ok(".."));
  TEST_ASSERT_FALSE(name_ok("a/b"));
  TEST_ASSERT_FALSE(name_ok("a:b"));
  TEST_ASSERT_FALSE(name_ok("a\\b"));
  TEST_ASSERT_FALSE(name_ok("a\nb"));
  TEST_ASSERT_FALSE(name_ok(" lead"));
  TEST_ASSERT_FALSE(name_ok("trail "));
  TEST_ASSERT_FALSE(name_ok("dot."));
  TEST_ASSERT_FALSE(name_ok(std::string(256, 'a').c_str()));
  TEST_ASSERT_TRUE(name_ok(std::string(255, 'a').c_str()));
  char out[16];
  TEST_ASSERT_TRUE(join("/", "books", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("/books", out);
  TEST_ASSERT_TRUE(join("/books", "a.txt", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("/books/a.txt", out);
  TEST_ASSERT_FALSE(join("/books", "a-very-long-name.txt", out, sizeof out));
  TEST_ASSERT_FALSE(join("/books", "a/b", out, sizeof out));
}

static void test_system() {
  TEST_ASSERT_TRUE(is_system("/data"));
  TEST_ASSERT_TRUE(is_system("/data/books/x/state.json"));
  TEST_ASSERT_FALSE(is_system("/database"));
  TEST_ASSERT_FALSE(is_system("/books/data"));
}

static void test_remove_file_and_tree() {
  put("/books/a.txt", "hello");
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)remove_path("/books/a.txt"));
  TEST_ASSERT_FALSE(has("/books/a.txt"));
  TEST_ASSERT_EQUAL((int)Err::NotFound, (int)remove_path("/books/a.txt"));

  put("/books/pack/one.txt", "12345");
  put("/books/pack/sub/two.txt", "1234567890");
  put("/books/pack/sub/deep/three.txt", "1");
  put("/books/pack/empty/.keep", "");  // hidden file is removed too
  Tally t;
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)tally("/books/pack", t));
  TEST_ASSERT_EQUAL_UINT32(4, t.files);
  TEST_ASSERT_EQUAL_UINT32(3, t.dirs);
  TEST_ASSERT_EQUAL_UINT64(16, t.bytes);
  g_feeds = 0;
  struct P {
    uint32_t last = 0;
    int calls = 0;
  } p;
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)remove_path("/books/pack", [](void* c, uint32_t n) {
                       P* q = (P*)c;
                       q->last = n;
                       q->calls++;
                     }, &p));
  TEST_ASSERT_FALSE(has("/books/pack"));
  TEST_ASSERT_TRUE(has("/books"));
  TEST_ASSERT_EQUAL_UINT32(8, p.last);  // 4 files + 3 subfolders + the folder itself
  TEST_ASSERT_EQUAL(8, p.calls);
  TEST_ASSERT_TRUE(g_feeds >= 8);
}

static void test_remove_protected() {
  put("/data/settings.json", "{}");
  TEST_ASSERT_EQUAL((int)Err::Protected, (int)remove_path("/"));
  TEST_ASSERT_EQUAL((int)Err::Protected, (int)remove_path(""));
  TEST_ASSERT_EQUAL((int)Err::Protected, (int)remove_path("/data"));
  TEST_ASSERT_TRUE(has("/data/settings.json"));
  // below /data is allowed (the app asks twice), and bad paths are refused outright
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)remove_path("/data/settings.json"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)remove_path("/System Volume Information"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)remove_path("/books/../data"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)remove_path("/books/"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)remove_path("books/a"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)remove_path(nullptr));
}

static void test_too_deep() {
  std::string p = "/books";
  for (int i = 0; i < MAX_DEPTH + 3; i++) p += "/d";
  put(p + "/f.txt");
  // a tree deeper than the walk accepts is refused whole: nothing is deleted
  TEST_ASSERT_EQUAL((int)Err::TooDeep, (int)remove_path("/books/d"));
  TEST_ASSERT_TRUE(has((p + "/f.txt").c_str()));
}

static void test_move() {
  put("/books/a.txt", "aa");
  put("/books/dir/x.txt", "x");
  put("/ships/keep.txt");
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)move_path("/books/a.txt", "/ships/a.txt"));
  TEST_ASSERT_FALSE(has("/books/a.txt"));
  TEST_ASSERT_TRUE(has("/ships/a.txt"));
  TEST_ASSERT_EQUAL((int)Err::Exists, (int)move_path("/ships/a.txt", "/ships/keep.txt"));
  TEST_ASSERT_EQUAL((int)Err::NotFound, (int)move_path("/books/none", "/ships/none"));
  TEST_ASSERT_EQUAL((int)Err::NotFound, (int)move_path("/ships/a.txt", "/ships/nodir/a.txt"));
  // folder into its own subtree or onto itself
  put("/books/dir/sub/y.txt");
  TEST_ASSERT_EQUAL((int)Err::Inside, (int)move_path("/books/dir", "/books/dir/sub/dir"));
  TEST_ASSERT_EQUAL((int)Err::Inside, (int)move_path("/books/dir", "/books/dir"));
  TEST_ASSERT_TRUE(has("/books/dir/sub/y.txt"));
  // a sibling with the same prefix is not "inside"
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)move_path("/books/dir", "/books/dir2"));
  TEST_ASSERT_TRUE(has("/books/dir2/sub/y.txt"));
  // protected and bad paths
  TEST_ASSERT_EQUAL((int)Err::Protected, (int)move_path("/books", "/cache/books"));
  TEST_ASSERT_EQUAL((int)Err::Protected, (int)move_path("/", "/cache/x"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)move_path("/ships/a.txt", "/elsewhere/a.txt"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)move_path("/ships/a.txt", "/ships/../x"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)move_path("/ships/a.txt", "/ships"));  // to a top-level name: not path_ok'd as new
  TEST_ASSERT_TRUE(has("/ships/a.txt"));
}

static void test_rename() {
  put("/books/a.txt");
  put("/books/b.txt");
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)rename_path("/books/a.txt", "c.txt"));
  TEST_ASSERT_TRUE(has("/books/c.txt"));
  TEST_ASSERT_EQUAL((int)Err::Exists, (int)rename_path("/books/c.txt", "b.txt"));
  TEST_ASSERT_EQUAL((int)Err::BadName, (int)rename_path("/books/c.txt", "x/y"));
  TEST_ASSERT_EQUAL((int)Err::BadName, (int)rename_path("/books/c.txt", ""));
  TEST_ASSERT_EQUAL((int)Err::BadName, (int)rename_path("/books/c.txt", ".."));
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)rename_path("/books/c.txt", "c.txt"));  // same name: no-op
  TEST_ASSERT_EQUAL((int)Err::Protected, (int)rename_path("/books", "novels"));
  TEST_ASSERT_EQUAL((int)Err::Protected, (int)rename_path("/data", "x"));
  TEST_ASSERT_EQUAL((int)Err::NotFound, (int)rename_path("/books/zzz", "q"));
  // a name that would push the path past 120 bytes is refused by path_ok
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)rename_path("/books/c.txt", std::string(120, 'n').c_str()));
  TEST_ASSERT_TRUE(has("/books/c.txt"));
}

static void test_make_dir() {
  put("/books/a.txt");
  TEST_ASSERT_EQUAL((int)Err::Ok, (int)make_dir("/books", "Novels"));
  TEST_ASSERT_TRUE(has("/books/Novels"));
  TEST_ASSERT_EQUAL((int)Err::Exists, (int)make_dir("/books", "Novels"));
  TEST_ASSERT_EQUAL((int)Err::Exists, (int)make_dir("/books", "a.txt"));
  TEST_ASSERT_EQUAL((int)Err::BadName, (int)make_dir("/books", "a/b"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)make_dir("/", "Stuff"));
  TEST_ASSERT_EQUAL((int)Err::BadPath, (int)make_dir("/other", "x"));
  TEST_ASSERT_EQUAL((int)Err::NotFound, (int)make_dir("/books/none", "x"));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_names);
  RUN_TEST(test_system);
  RUN_TEST(test_remove_file_and_tree);
  RUN_TEST(test_remove_protected);
  RUN_TEST(test_too_deep);
  RUN_TEST(test_move);
  RUN_TEST(test_rename);
  RUN_TEST(test_make_dir);
  return UNITY_END();
}
