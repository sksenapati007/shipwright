// test_smoke (Phase 0, task 0.3): budget.h constants, board.h pin table, host kv / fs / ota round-trips.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>

#include "board.h"
#include "budget.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/input.h"
#include "hal/kv.h"
#include "hal/ota.h"
#include "hal/power.h"
#include "version.h"

static std::string g_tmp;

static std::string make_tmp_dir() {
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/smoke_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  return std::string(d);
}

void setUp() {
  hal::host::reset_all();
  g_tmp = make_tmp_dir();
}
void tearDown() {
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---- budget.h ----
void test_budget_constants() {
  TEST_ASSERT_EQUAL_UINT32(1048576, budget::LUA_HEAP);
  TEST_ASSERT_EQUAL_UINT32(2000000, budget::LUA_INSTRUCTIONS_PER_CALLBACK);
  TEST_ASSERT_EQUAL_UINT32(131072, budget::LUA_SOURCE_MAX);
  TEST_ASSERT_EQUAL_UINT32(256, budget::DL_MAX_ENTRIES);
  TEST_ASSERT_EQUAL_UINT32(32 * 1024, budget::DL_MAX_STRING_BYTES);
  TEST_ASSERT_EQUAL_UINT32(16384, budget::SAVE_MAX);
  TEST_ASSERT_EQUAL_UINT32(16, budget::STASH_MAX_KEYS);
  TEST_ASSERT_EQUAL_UINT32(262144, budget::STASH_VALUE_MAX);
  TEST_ASSERT_EQUAL_UINT32(2 * 1024 * 1024, budget::STASH_TOTAL_MAX);
  TEST_ASSERT_EQUAL_UINT32(2 * 1024 * 1024, budget::FETCH_RESPONSE_MAX);
  TEST_ASSERT_EQUAL_UINT32(65536, budget::FETCH_REQUEST_BODY_MAX);
  TEST_ASSERT_EQUAL_UINT32(64, budget::LAUNCHER_MAX_SHIPS);
  TEST_ASSERT_EQUAL_UINT32(60 * 1024, budget::INTERNAL_FREE_FLOOR);
  TEST_ASSERT_EQUAL_UINT32(1024 * 1024, budget::PSRAM_FREE_FLOOR);
  TEST_ASSERT_EQUAL_UINT32(32 * 1024, budget::APP_TASK_STACK);
  TEST_ASSERT_EQUAL_UINT32(48000, budget::FB_BYTES);
  TEST_ASSERT_EQUAL_UINT32(6553600, budget::APP_BANK_BYTES);
  TEST_ASSERT_EQUAL_UINT32(5767168, budget::IMAGE_SIZE_GATE);
  TEST_ASSERT_EQUAL_UINT32(512 * 1024, budget::READER_BOOK_ARENA);
  TEST_ASSERT_EQUAL_UINT32(64 * 1024, budget::READER_PAGE_INDEX_ARENA);
}

// ---- board.h ----
void test_board_pins() {
  TEST_ASSERT_EQUAL_INT(18, board::EPD_BUSY);
  for (int i = 0; i < board::kPinCount; i++) {
    TEST_ASSERT_NOT_EQUAL(19, board::kPins[i]);
    TEST_ASSERT_NOT_EQUAL(20, board::kPins[i]);
  }
  TEST_ASSERT_EQUAL_INT(0, board::KEY_PREV);
  TEST_ASSERT_EQUAL_INT(3, board::KEY_POWER);
  TEST_ASSERT_EQUAL_INT(6, board::SD_PWR_EN);
  TEST_ASSERT_EQUAL_UINT32(15000, board::DISPLAY_DEADLINE_DEEP_MS);
  TEST_ASSERT_EQUAL_UINT32(8000, board::DISPLAY_DEADLINE_MS);
  TEST_ASSERT_EQUAL_UINT32(10000, board::PANEL_IDLE_SLEEP_MS);
}

void test_version_marker() {
  TEST_ASSERT_EQUAL_STRING("SHIPWRIGHT-BOARD-V1:x4c;", version::BOARD_TAG);
}

// ---- host kv ----
void test_kv_roundtrip() {
  std::string file = g_tmp + "/kv.json";
  hal::host::kv_set_file(file.c_str());
  char buf[64];
  TEST_ASSERT_FALSE(hal::kv::get("sw", "boots", buf, sizeof buf));
  TEST_ASSERT_TRUE(hal::kv::set("sw", "boots", "3"));
  TEST_ASSERT_TRUE(hal::kv::set("sw", "name", "quote\" back\\slash\nnl"));
  TEST_ASSERT_TRUE(hal::kv::get("sw", "boots", buf, sizeof buf));
  TEST_ASSERT_EQUAL_STRING("3", buf);
  TEST_ASSERT_TRUE(hal::kv::get("sw", "name", buf, sizeof buf));
  TEST_ASSERT_EQUAL_STRING("quote\" back\\slash\nnl", buf);
  TEST_ASSERT_FALSE(hal::kv::get("sw", "name", buf, 4));  // too small

  char ks[8][16];
  TEST_ASSERT_EQUAL_INT(2, hal::kv::keys("sw", ks, 8));

  hal::host::kv_reload();  // persisted to the JSON file
  TEST_ASSERT_TRUE(hal::kv::get("sw", "boots", buf, sizeof buf));
  TEST_ASSERT_EQUAL_STRING("3", buf);

  TEST_ASSERT_TRUE(hal::kv::del("sw", "boots"));
  TEST_ASSERT_FALSE(hal::kv::get("sw", "boots", buf, sizeof buf));
  TEST_ASSERT_FALSE(hal::kv::del("sw", "boots"));
}

void test_kv_entry_limit() {
  hal::host::kv_set_limit(3);
  TEST_ASSERT_EQUAL_INT(3, hal::kv::free_entries());
  TEST_ASSERT_TRUE(hal::kv::set("a", "k1", "1"));
  TEST_ASSERT_TRUE(hal::kv::set("a", "k2", "2"));
  TEST_ASSERT_TRUE(hal::kv::set("b", "k1", "3"));
  TEST_ASSERT_EQUAL_INT(0, hal::kv::free_entries());
  TEST_ASSERT_FALSE(hal::kv::set("b", "k2", "4"));  // full
  TEST_ASSERT_TRUE(hal::kv::set("a", "k1", "9"));   // replacing is allowed
  TEST_ASSERT_FALSE(hal::kv::set("a", "key_much_too_long_for_nvs", "x"));
}

// ---- host fs ----
struct ListCtx {
  int n = 0;
  bool saw_dir = false, saw_file = false;
};
static bool list_cb(void* ctx, const hal::fs::Ent& e) {
  auto* c = static_cast<ListCtx*>(ctx);
  c->n++;
  if (e.dir && strcmp(e.name, "sub") == 0) c->saw_dir = true;
  if (!e.dir && strcmp(e.name, "a.txt") == 0 && e.size == 5) c->saw_file = true;
  return true;
}

void test_fs_roundtrip() {
  TEST_ASSERT_FALSE(hal::fs::mounted());
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  TEST_ASSERT_TRUE(hal::fs::mounted());

  TEST_ASSERT_TRUE(hal::fs::mkdirs("/books/sub/deeper"));
  TEST_ASSERT_TRUE(hal::fs::exists("/books/sub/deeper"));

  hal::fs::File* f = hal::fs::open("/books/a.txt", "w");
  TEST_ASSERT_NOT_NULL(f);
  TEST_ASSERT_EQUAL_UINT32(5, (uint32_t)hal::fs::write(f, "hello", 5));
  hal::fs::close(f);

  f = hal::fs::open("/books/a.txt", "r");
  TEST_ASSERT_NOT_NULL(f);
  TEST_ASSERT_EQUAL_UINT32(5, hal::fs::size(f));
  char buf[8] = {0};
  TEST_ASSERT_EQUAL_UINT32(5, (uint32_t)hal::fs::read(f, buf, sizeof buf));
  TEST_ASSERT_EQUAL_STRING("hello", buf);
  TEST_ASSERT_TRUE(hal::fs::seek(f, 1));
  TEST_ASSERT_EQUAL_UINT32(1, hal::fs::tell(f));
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)hal::fs::read(f, buf, 2));
  TEST_ASSERT_EQUAL_UINT8('e', buf[0]);
  hal::fs::close(f);

  f = hal::fs::open("/books/a.txt", "a");
  hal::fs::write(f, "!", 1);
  hal::fs::close(f);
  f = hal::fs::open("/books/a.txt", "r+");
  TEST_ASSERT_EQUAL_UINT32(6, hal::fs::size(f));
  hal::fs::close(f);

  TEST_ASSERT_NULL(hal::fs::open("/books/missing.txt", "r"));
  TEST_ASSERT_NULL(hal::fs::open("/books/a.txt", "x"));

  TEST_ASSERT_TRUE(hal::fs::rename("/books/a.txt", "/books/b.txt"));
  TEST_ASSERT_FALSE(hal::fs::exists("/books/a.txt"));
  TEST_ASSERT_TRUE(hal::fs::exists("/books/b.txt"));
  TEST_ASSERT_TRUE(hal::fs::rename("/books/b.txt", "/books/a.txt"));
  // file is 6 bytes ("hello!"), directory listing sees "a.txt" and "sub"
  ListCtx lc;
  int n = hal::fs::list("/books", list_cb, &lc);
  TEST_ASSERT_EQUAL_INT(2, n);
  TEST_ASSERT_TRUE(lc.saw_dir);
  TEST_ASSERT_FALSE(lc.saw_file);  // size is 6 now, not 5

  TEST_ASSERT_TRUE(hal::fs::remove("/books/a.txt"));
  TEST_ASSERT_FALSE(hal::fs::exists("/books/a.txt"));
  TEST_ASSERT_TRUE(hal::fs::free_bytes() > 0);

  // sandbox: the host never leaves the root
  TEST_ASSERT_NULL(hal::fs::open("/../escape.txt", "w"));
  TEST_ASSERT_FALSE(hal::fs::mkdirs("/a/../../x"));
  TEST_ASSERT_NULL(hal::fs::open("relative.txt", "w"));

  hal::fs::unmount();
  TEST_ASSERT_FALSE(hal::fs::mounted());
  TEST_ASSERT_NULL(hal::fs::open("/books/a.txt", "r"));
}

// ---- host ota ----
void test_ota_otadata_roundtrip() {
  hal::host::ota_set_dir(g_tmp.c_str());
  uint8_t sec[2][32];
  TEST_ASSERT_TRUE(hal::ota::otadata_read(sec));
  for (int s = 0; s < 2; s++)
    for (int i = 0; i < 32; i++) TEST_ASSERT_EQUAL_UINT8(0xFF, sec[s][i]);  // erased

  uint8_t entry[32];
  for (int i = 0; i < 32; i++) entry[i] = (uint8_t)(i + 1);
  TEST_ASSERT_TRUE(hal::ota::otadata_write(1, entry));
  TEST_ASSERT_TRUE(hal::ota::otadata_read(sec));
  TEST_ASSERT_EQUAL_MEMORY(entry, sec[1], 32);
  for (int i = 0; i < 32; i++) TEST_ASSERT_EQUAL_UINT8(0xFF, sec[0][i]);  // other sector intact

  TEST_ASSERT_FALSE(hal::ota::otadata_write(2, entry));  // bad sector

  // readback mismatch is reported, previous sector 0 stays intact
  TEST_ASSERT_TRUE(hal::ota::otadata_write(0, entry));
  uint8_t entry2[32];
  memset(entry2, 0x5A, sizeof entry2);
  hal::host::ota_fail_next_otadata_readback(true);
  TEST_ASSERT_FALSE(hal::ota::otadata_write(1, entry2));
  TEST_ASSERT_TRUE(hal::ota::otadata_read(sec));
  TEST_ASSERT_EQUAL_MEMORY(entry, sec[0], 32);
}

void test_ota_banks() {
  hal::host::ota_set_dir(g_tmp.c_str());
  hal::ota::Bank b[2];
  TEST_ASSERT_EQUAL_INT(2, hal::ota::banks(b));
  TEST_ASSERT_EQUAL_STRING("app0", b[0].label);
  TEST_ASSERT_EQUAL_STRING("app1", b[1].label);
  TEST_ASSERT_EQUAL_HEX32(0x10000, b[0].offset);
  TEST_ASSERT_EQUAL_HEX32(0x650000, b[1].offset);
  TEST_ASSERT_EQUAL_HEX32(0x640000, b[0].size);
  TEST_ASSERT_TRUE(b[0].running);
  TEST_ASSERT_FALSE(b[1].running);

  uint8_t img[300];
  for (size_t i = 0; i < sizeof img; i++) img[i] = (uint8_t)(i * 7);
  TEST_ASSERT_TRUE(hal::ota::begin(b[1]));
  TEST_ASSERT_TRUE(hal::ota::write(img, 100));
  TEST_ASSERT_TRUE(hal::ota::write(img + 100, 200));
  TEST_ASSERT_TRUE(hal::ota::end());
  uint8_t back[300];
  TEST_ASSERT_TRUE(hal::ota::read(b[1], 0, back, sizeof back));
  TEST_ASSERT_EQUAL_MEMORY(img, back, sizeof img);
  TEST_ASSERT_TRUE(hal::ota::mark_valid());
  TEST_ASSERT_FALSE(hal::ota::read(b[1], b[1].size, back, 1));  // out of range
}

// ---- other host HALs: scripted behaviour ----
void test_host_display_records() {
  TEST_ASSERT_TRUE(hal::display::begin(false));
  uint8_t* fb = hal::display::fb();
  TEST_ASSERT_EQUAL_UINT8(0xFF, fb[0]);  // 1 = white
  TEST_ASSERT_EQUAL_UINT8(0xFF, hal::display::prev()[0]);
  fb[0] = 0x00;
  uint32_t busy = 0;
  TEST_ASSERT_TRUE(hal::display::show(hal::display::Mode::FastSafe, &busy));
  TEST_ASSERT_EQUAL_UINT8(0x00, hal::display::prev()[0]);
  TEST_ASSERT_TRUE(hal::display::show_window(0, 0, 16, 4, &busy));
  TEST_ASSERT_FALSE(hal::display::show_window(3, 0, 16, 4, &busy));  // x not byte-aligned
  TEST_ASSERT_FALSE(hal::display::show_window(792, 0, 16, 4, &busy));  // out of panel
  TEST_ASSERT_TRUE(hal::host::display_calls().size() >= 3);
  hal::host::display_script_busy(8000, false);
  TEST_ASSERT_FALSE(hal::display::show(hal::display::Mode::Deep, &busy));
}

void test_host_input_clock_power() {
  hal::host::input_push(hal::input::Ok | hal::input::Back, 2);
  TEST_ASSERT_EQUAL_UINT8(3, hal::input::raw());
  TEST_ASSERT_EQUAL_UINT8(3, hal::input::raw());
  TEST_ASSERT_EQUAL_UINT8(0, hal::input::raw());

  TEST_ASSERT_TRUE(hal::clock::set(1800000000));
  TEST_ASSERT_EQUAL_INT64(1800000000, hal::clock::now());
  uint32_t m0 = hal::clock::millis();
  hal::power::idle(2500);
  TEST_ASSERT_EQUAL_UINT32(m0 + 2500, hal::clock::millis());
  TEST_ASSERT_EQUAL_INT64(1800000002, hal::clock::now());

  void* p = hal::power::psram_alloc(1024);
  TEST_ASSERT_NOT_NULL(p);
  uint32_t before = hal::power::psram_free();
  hal::power::psram_free_block(p);
  TEST_ASSERT_EQUAL_UINT32(before + 1024, hal::power::psram_free());
}

void test_net_live_rejects_unsafe_urls() {
  hal::host::reset_all();
  hal::host::net_set_live(true);
  hal::net::Req r{};
  const char* bad[] = {"-ofoo", "--config x", "file:///etc/passwd", "ftp://x/y", "http://a/b'c", "http://a/ b"};
  for (const char* u : bad) {
    r.url = u;
    TEST_ASSERT_EQUAL_INT(-1, hal::net::http(r, nullptr, nullptr, 1024));
  }
  TEST_ASSERT_EQUAL_INT(0, hal::host::net_popen_count());
  hal::host::net_set_live(false);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_budget_constants);
  RUN_TEST(test_board_pins);
  RUN_TEST(test_version_marker);
  RUN_TEST(test_kv_roundtrip);
  RUN_TEST(test_kv_entry_limit);
  RUN_TEST(test_fs_roundtrip);
  RUN_TEST(test_ota_otadata_roundtrip);
  RUN_TEST(test_ota_banks);
  RUN_TEST(test_host_display_records);
  RUN_TEST(test_host_input_clock_power);
  RUN_TEST(test_net_live_rejects_unsafe_urls);
  return UNITY_END();
}
