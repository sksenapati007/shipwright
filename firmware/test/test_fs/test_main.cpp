// test_fs (Phase 2, task 2C): fsutil (path_ok, write_atomic, tmp fallback, jsonl, id8), settings, log.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>

#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "sys/fsutil.h"
#include "sys/log.h"
#include "sys/settings.h"

using namespace sys;

static std::string g_tmp;

static void mount_card() {
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}

void setUp() {
  hal::host::reset_all();
  settings::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/fs_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
}
void tearDown() {
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

static std::string slurp(const char* path) {
  std::string o;
  TEST_ASSERT_TRUE(fsutil::read_file(path, o));
  return o;
}

void test_path_ok_accepts() {
  TEST_ASSERT_TRUE(fsutil::path_ok("/books/a.epub"));
  TEST_ASSERT_TRUE(fsutil::path_ok("/books/sub dir/a b.epub"));
  TEST_ASSERT_TRUE(fsutil::path_ok("/ships/art/x.sbm"));
  TEST_ASSERT_TRUE(fsutil::path_ok("/data/settings.json"));
  TEST_ASSERT_TRUE(fsutil::path_ok("/cache/web/ab.txt"));
  TEST_ASSERT_TRUE(fsutil::path_ok("/update/shipwright.bin"));
  TEST_ASSERT_TRUE(fsutil::path_ok("/log.txt"));
  TEST_ASSERT_TRUE(fsutil::path_ok("/books"));
}

void test_path_ok_rejects() {
  TEST_ASSERT_FALSE(fsutil::path_ok(nullptr));
  TEST_ASSERT_FALSE(fsutil::path_ok(""));
  TEST_ASSERT_FALSE(fsutil::path_ok("/"));
  TEST_ASSERT_FALSE(fsutil::path_ok("books/a.epub"));       // relative
  TEST_ASSERT_FALSE(fsutil::path_ok("/books/../data/x"));   // ..
  TEST_ASSERT_FALSE(fsutil::path_ok("/books/.."));
  TEST_ASSERT_FALSE(fsutil::path_ok("/books/./a"));
  TEST_ASSERT_FALSE(fsutil::path_ok("/books//a"));
  TEST_ASSERT_FALSE(fsutil::path_ok("/books/a/"));
  TEST_ASSERT_FALSE(fsutil::path_ok("/books\\a.epub"));     // backslash
  TEST_ASSERT_FALSE(fsutil::path_ok("/books/a\nb"));        // control chars
  TEST_ASSERT_FALSE(fsutil::path_ok("/books/a\tb"));
  TEST_ASSERT_FALSE(fsutil::path_ok("/books/a\x7f"));
  TEST_ASSERT_FALSE(fsutil::path_ok("/etc/passwd"));        // root outside the set
  TEST_ASSERT_FALSE(fsutil::path_ok("/booksx/a"));
  TEST_ASSERT_FALSE(fsutil::path_ok("/log.txt/x"));
  TEST_ASSERT_FALSE(fsutil::path_ok("/log.txt2"));
  TEST_ASSERT_FALSE(fsutil::path_ok("/Books/a"));
}

void test_path_ok_length() {
  std::string p = "/books/";
  p.append(120 - p.size(), 'a');
  TEST_ASSERT_EQUAL(120, (int)p.size());
  TEST_ASSERT_TRUE(fsutil::path_ok(p.c_str()));
  p += "a";
  TEST_ASSERT_FALSE(fsutil::path_ok(p.c_str()));
}

void test_write_atomic_no_tmp() {
  mount_card();
  TEST_ASSERT_TRUE(fsutil::write_atomic("/data/a/b.txt", "one", 3));
  TEST_ASSERT_EQUAL_STRING("one", slurp("/data/a/b.txt").c_str());
  TEST_ASSERT_FALSE(hal::fs::exists("/data/a/b.txt.tmp"));
  TEST_ASSERT_TRUE(fsutil::write_atomic("/data/a/b.txt", "twotwo", 6));
  TEST_ASSERT_EQUAL_STRING("twotwo", slurp("/data/a/b.txt").c_str());
  TEST_ASSERT_FALSE(hal::fs::exists("/data/a/b.txt.tmp"));
  TEST_ASSERT_TRUE(fsutil::write_atomic("/data/empty", "", 0));
  TEST_ASSERT_EQUAL(0, (int)slurp("/data/empty").size());
}

void test_write_atomic_no_card() {
  TEST_ASSERT_FALSE(fsutil::write_atomic("/data/x", "a", 1));
  std::string o;
  TEST_ASSERT_FALSE(fsutil::read_file("/data/x", o));
}

void test_loader_falls_back_to_tmp() {
  mount_card();
  TEST_ASSERT_TRUE(hal::fs::mkdirs("/data"));
  // Simulated power loss between "remove old" and "rename": only the .tmp exists.
  hal::fs::File* f = hal::fs::open("/data/s.json.tmp", "w");
  hal::fs::write(f, "{\"a\":1}", 7);
  hal::fs::close(f);
  TEST_ASSERT_EQUAL_STRING("{\"a\":1}", slurp("/data/s.json").c_str());
  // The real file wins when both exist.
  TEST_ASSERT_TRUE(fsutil::write_atomic("/data/s.json", "{\"a\":2}", 7));
  f = hal::fs::open("/data/s.json.tmp", "w");
  hal::fs::write(f, "stale", 5);
  hal::fs::close(f);
  TEST_ASSERT_EQUAL_STRING("{\"a\":2}", slurp("/data/s.json").c_str());
}

void test_read_file_cap() {
  mount_card();
  std::string big(2000, 'x');
  TEST_ASSERT_TRUE(fsutil::write_atomic("/data/big", big.data(), big.size()));
  std::string o;
  TEST_ASSERT_FALSE(fsutil::read_file("/data/big", o, 1000));
  TEST_ASSERT_TRUE(fsutil::read_file("/data/big", o, 2000));
}

void test_jsonl_append_and_trim() {
  mount_card();
  for (int i = 1; i <= 5; i++) {
    char l[32];
    snprintf(l, sizeof l, "{\"n\":%d}", i);
    TEST_ASSERT_TRUE(fsutil::jsonl_append("/data/pages/inbox.jsonl", l));
  }
  TEST_ASSERT_TRUE(fsutil::jsonl_append("/data/pages/inbox.jsonl", "{\"n\":6}\n"));
  TEST_ASSERT_EQUAL_STRING("{\"n\":1}\n{\"n\":2}\n{\"n\":3}\n{\"n\":4}\n{\"n\":5}\n{\"n\":6}\n",
                           slurp("/data/pages/inbox.jsonl").c_str());
  TEST_ASSERT_TRUE(fsutil::jsonl_trim("/data/pages/inbox.jsonl", 3));
  TEST_ASSERT_EQUAL_STRING("{\"n\":4}\n{\"n\":5}\n{\"n\":6}\n", slurp("/data/pages/inbox.jsonl").c_str());
  TEST_ASSERT_FALSE(hal::fs::exists("/data/pages/inbox.jsonl.tmp"));
  TEST_ASSERT_TRUE(fsutil::jsonl_trim("/data/pages/inbox.jsonl", 10));  // fewer than N: unchanged
  TEST_ASSERT_EQUAL_STRING("{\"n\":4}\n{\"n\":5}\n{\"n\":6}\n", slurp("/data/pages/inbox.jsonl").c_str());
  TEST_ASSERT_TRUE(fsutil::jsonl_trim("/data/pages/inbox.jsonl", 0));
  TEST_ASSERT_EQUAL(0, (int)slurp("/data/pages/inbox.jsonl").size());
  TEST_ASSERT_FALSE(fsutil::jsonl_trim("/data/missing.jsonl", 3));
}

void test_id8() {
  char a[9], b[9], c[9];
  fsutil::id8("a.epub", 1234, a);
  fsutil::id8("a.epub", 1234, b);
  fsutil::id8("a.epub", 1235, c);
  TEST_ASSERT_EQUAL_STRING(a, b);
  TEST_ASSERT_TRUE(strcmp(a, c) != 0);
  TEST_ASSERT_EQUAL(8, (int)strlen(a));
  // crc32("123456789") is the standard check value.
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, fsutil::crc32("123456789", 9));
  // Pinned vector: crc32("a.epub|1234"), computed independently with zlib.
  fsutil::id8("a.epub", 1234, a);
  TEST_ASSERT_EQUAL_STRING("6c04fda0", a);
}

void test_settings_defaults_no_card() {
  TEST_ASSERT_FALSE(settings::load());
  TEST_ASSERT_EQUAL(0, settings::get_int("disp.fast"));
  TEST_ASSERT_EQUAL(16, settings::get_int("disp.clean_every"));
  TEST_ASSERT_EQUAL(7, settings::get_int("no.such", 7));
  char b[64] = "junk";
  TEST_ASSERT_FALSE(settings::get_str("dock_url", b, sizeof b));
  TEST_ASSERT_EQUAL_STRING("", b);
  settings::set_int("disp.fast", 1);  // memory only works without a card
  TEST_ASSERT_EQUAL(1, settings::get_int("disp.fast"));
  TEST_ASSERT_FALSE(settings::save());
}

void test_settings_persistence() {
  mount_card();
  TEST_ASSERT_FALSE(settings::load());  // no file yet
  settings::set_int("disp.fast", 1);
  settings::set_bool("text.justify", false);
  settings::set_str("dock_url", "https://x.example/a\"b\\c");
  TEST_ASSERT_TRUE(settings::save());
  TEST_ASSERT_FALSE(hal::fs::exists("/data/settings.json.tmp"));
  settings::reset();
  TEST_ASSERT_EQUAL(0, settings::get_int("disp.fast"));
  TEST_ASSERT_TRUE(settings::load());
  TEST_ASSERT_EQUAL(1, settings::get_int("disp.fast"));
  TEST_ASSERT_FALSE(settings::get_bool("text.justify"));
  char b[64];
  TEST_ASSERT_TRUE(settings::get_str("dock_url", b, sizeof b));
  TEST_ASSERT_EQUAL_STRING("https://x.example/a\"b\\c", b);
}

void test_settings_unknown_keys_preserved() {
  mount_card();
  const char* orig =
      "{\"future.key\": \"hello\", \"tz\": {\"offset_min\": -300, \"note\": \"a}b[\"}, \"disp.fast\": 1,"
      " \"list\": [1,2,{\"x\":\"]\"}], \"flag\": true}";
  TEST_ASSERT_TRUE(fsutil::write_atomic("/data/settings.json", orig, strlen(orig)));
  TEST_ASSERT_TRUE(settings::load());
  TEST_ASSERT_EQUAL(1, settings::get_int("disp.fast"));
  settings::set_int("disp.clean_every", 12);
  TEST_ASSERT_TRUE(settings::save());
  settings::reset();
  TEST_ASSERT_TRUE(settings::load());
  char b[32];
  TEST_ASSERT_TRUE(settings::get_str("future.key", b, sizeof b));
  TEST_ASSERT_EQUAL_STRING("hello", b);
  std::string raw;
  TEST_ASSERT_TRUE(settings::get_raw("tz", raw));
  TEST_ASSERT_EQUAL_STRING("{\"offset_min\": -300, \"note\": \"a}b[\"}", raw.c_str());
  TEST_ASSERT_TRUE(settings::get_raw("list", raw));
  TEST_ASSERT_EQUAL_STRING("[1,2,{\"x\":\"]\"}]", raw.c_str());
  TEST_ASSERT_TRUE(settings::get_bool("flag"));
  TEST_ASSERT_EQUAL(12, settings::get_int("disp.clean_every"));
  TEST_ASSERT_EQUAL(1, settings::get_int("disp.fast"));
}

void test_settings_set_raw_and_corrupt() {
  mount_card();
  TEST_ASSERT_TRUE(settings::set_raw("tz", "{\"offset_min\":60,\"next_change_unix\":0,\"next_offset_min\":120}"));
  TEST_ASSERT_FALSE(settings::set_raw("bad", "{\"unterminated\":"));
  TEST_ASSERT_FALSE(settings::set_raw("bad2", "1 2"));
  TEST_ASSERT_TRUE(settings::save());
  settings::reset();
  TEST_ASSERT_TRUE(settings::load());
  std::string raw;
  TEST_ASSERT_TRUE(settings::get_raw("tz", raw));
  // Corrupt file: defaults, no crash.
  TEST_ASSERT_TRUE(fsutil::write_atomic("/data/settings.json", "{\"a\": ", 6));
  settings::reset();
  TEST_ASSERT_FALSE(settings::load());
  TEST_ASSERT_EQUAL(16, settings::get_int("disp.clean_every"));
}

void test_settings_falls_back_to_tmp() {
  mount_card();
  hal::fs::mkdirs("/data");
  hal::fs::File* f = hal::fs::open("/data/settings.json.tmp", "w");
  hal::fs::write(f, "{\"disp.clean_every\": 3}", 23);
  hal::fs::close(f);
  TEST_ASSERT_TRUE(settings::load());
  TEST_ASSERT_EQUAL(3, settings::get_int("disp.clean_every"));
}

void test_log_rolls() {
  mount_card();
  sys::log_line("hello %d", 1);
  TEST_ASSERT_TRUE(slurp("/log.txt").find("hello 1") != std::string::npos);
  for (int i = 0; i < 4000; i++) sys::log_line("line %d padding padding padding padding padding padding padding padding padding padding padding", i);
  std::string o = slurp("/log.txt");
  TEST_ASSERT_TRUE(o.size() <= sys::LOG_MAX_BYTES + 512);
  TEST_ASSERT_TRUE(o.find("line 3999 ") != std::string::npos);
  TEST_ASSERT_TRUE(o.find("hello 1") == std::string::npos);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_path_ok_accepts);
  RUN_TEST(test_path_ok_rejects);
  RUN_TEST(test_path_ok_length);
  RUN_TEST(test_write_atomic_no_tmp);
  RUN_TEST(test_write_atomic_no_card);
  RUN_TEST(test_loader_falls_back_to_tmp);
  RUN_TEST(test_read_file_cap);
  RUN_TEST(test_jsonl_append_and_trim);
  RUN_TEST(test_id8);
  RUN_TEST(test_settings_defaults_no_card);
  RUN_TEST(test_settings_persistence);
  RUN_TEST(test_settings_unknown_keys_preserved);
  RUN_TEST(test_settings_set_raw_and_corrupt);
  RUN_TEST(test_settings_falls_back_to_tmp);
  RUN_TEST(test_log_rolls);
  return UNITY_END();
}
