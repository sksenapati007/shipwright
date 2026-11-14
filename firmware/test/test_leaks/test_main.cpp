// test_leaks (Phase 5.5b, task P4): enter and leave every system screen, the reader, the browser and a Lua ship 100 times
// in the host sim; after each loop two meters must be back at their starting level:
//   - PSRAM accounting (hal::power::psram_free(): every arena a screen takes through psram_alloc is returned), exactly;
//   - C++ heap: this binary replaces global operator new / delete with counting versions (exact live bytes and live
//     blocks), so every std::string / vector / new in the firmware code is accounted; within NEW_TOLERANCE bytes over the
//     whole loop (warm-up passes first, so one-time caches do not count);
//   - the C allocator's own statistics (malloc_zone_statistics on macOS, mallinfo2 on glibc) as a coarse backstop for C
//     malloc (Lua, stdio): HEAP_TOLERANCE over the loop. macOS reports in 16 KiB page steps, hence the width;
//   - open file descriptors (a leaked FILE shows up there).
// Every loop must also gain no live C++ block. A self-check proves the meters see small leaks: a 1-block, 16 B/pass
// operator-new leak must fail the C++ check, a 256 B/pass malloc leak the heap check, a 4 KiB/pass PSRAM leak the PSRAM one.
#include <stdio.h>
#include <fcntl.h>
#include <new>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#ifdef __APPLE__
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif

#include "apps/browser.h"
#include "apps/reader.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "apps/wifi.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/host/hooks.h"
#include "hal/net.h"
#include "hal/power.h"
#include "input/keys.h"
#include "lua/ship_screen.h"
#include "sys/otadata.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

namespace apps::shell {
extern const ui::Screen wifitransfer_screen;
extern const ui::Screen library_screen;
void library_reset();
void dock_reset();
}
namespace H = hal::host;
namespace sh = apps::shell;
namespace br = apps::book_reader;
namespace bw = apps::browser;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static int cycles() {  // LEAK_CYCLES=400 pio test ... to look at a trend
  const char* e = getenv("LEAK_CYCLES");
  return e && atoi(e) > 0 ? atoi(e) : 100;
}
#define CYCLES cycles()
static const int64_t NEW_TOLERANCE = 256;            // C++ heap, exact bytes over the loop (measured: 0, reader +96)
static const int64_t NEW_BLOCKS_TOLERANCE = 0;       // live C++ blocks: any per-pass block leak shows as +CYCLES
// System allocator, coarse (page-quantised on macOS: 16 KiB steps): one step plus a per-pass budget.
static const int64_t HEAP_STEP = 16 * 1024;
static const int64_t HEAP_PER_PASS = 64;
static int64_t heap_limit(int passes) { return HEAP_STEP + HEAP_PER_PASS * passes; }
// Fixed one-time growth that the warm-up does not settle: the two Lua ship loops measured about +16 KiB in total.

static std::string g_tmp;

static Bytes build_image(int markers) {  // same construction as test_shell / test_boot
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
static void put(const std::string& rel, const std::string& body) {
  std::string path = g_tmp + "/sd" + rel;
  for (size_t i = 1; i < path.size(); i++)
    if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(body.data(), 1, body.size(), f);
  fclose(f);
}
static void setup_banks() {
  write_file(g_tmp + "/app1.bin", build_image(1));
  write_file(g_tmp + "/app0.bin", build_image(0));
  Bytes od(0x2000, 0xFF);
  uint8_t e[32];
  sys::otadata::make_entry(6, sys::otadata::New, e);
  memcpy(od.data() + 0x1000, e, 32);
  write_file(g_tmp + "/otadata.bin", od);
  H::ota_set_running(1);
}
static void use_card(bool yes) {
  if (yes) {
    mkdir((g_tmp + "/sd").c_str(), 0755);
    H::fs_set_root((g_tmp + "/sd").c_str());
    hal::fs::mount();
  } else {
    H::fs_set_root(nullptr);
  }
}
static void copy_fixture(const char* from, const std::string& card_rel) {
  FILE* a = fopen(from, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(a, from);
  std::string body;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, a)) > 0) body.append(buf, n);
  fclose(a);
  put(card_rel, body);
}

static const ui::Screen kRoot = {nullptr, nullptr, nullptr, nullptr, nullptr};

void setUp() {
  H::reset_all();
  sys::settings::reset();
  sys::radio::reset();
  sh::reset();
  sh::dock_reset();
  sh::library_reset();
  apps::wifi::reset();
  br::reset();
  bw::reset();
  lua::ship_screen::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/leaks_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  H::ota_set_dir(g_tmp.c_str());
  hal::clock::set(1794571200);
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
  setup_banks();
  use_card(true);
  sh::stack().push(&kRoot);
}
void tearDown() {
  lua::ship_screen::reset();
  br::reset();
  bw::reset();
  sh::dock_reset();
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---------------------------------------------------------------------------------------------- the meters
// Counting global operator new / delete: a 16-byte header in front of each block holds its size.
static int64_t g_new_bytes = 0, g_new_blocks = 0;
static void* counted_alloc(size_t n) {
  unsigned char* raw = (unsigned char*)malloc(n + 16);
  if (!raw) return nullptr;
  memcpy(raw, &n, sizeof n);
  g_new_bytes += (int64_t)n;
  g_new_blocks++;
  return raw + 16;
}
static void counted_free(void* p) {
  if (!p) return;
  unsigned char* raw = (unsigned char*)p - 16;
  size_t n;
  memcpy(&n, raw, sizeof n);
  g_new_bytes -= (int64_t)n;
  g_new_blocks--;
  free(raw);
}
void* operator new(size_t n) {
  void* p = counted_alloc(n ? n : 1);
  if (!p) abort();
  return p;
}
void* operator new[](size_t n) { return operator new(n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { return counted_alloc(n ? n : 1); }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return counted_alloc(n ? n : 1); }
void operator delete(void* p) noexcept { counted_free(p); }
void operator delete[](void* p) noexcept { counted_free(p); }
void operator delete(void* p, size_t) noexcept { counted_free(p); }
void operator delete[](void* p, size_t) noexcept { counted_free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { counted_free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { counted_free(p); }

static int open_fds() {
  int n = 0;
  for (int fd = 0; fd < 256; fd++)
    if (fcntl(fd, F_GETFD) != -1) n++;
  return n;
}
static int64_t heap_in_use() {
#ifdef __APPLE__
  malloc_statistics_t st;
  malloc_zone_statistics(nullptr, &st);  // all zones
  return (int64_t)st.size_in_use;
#else
  return (int64_t)mallinfo2().uordblks + (int64_t)mallinfo2().hblkhd;
#endif
}

struct Leak {
  int64_t cxx;     // C++ heap growth over the measured passes (bytes, exact)
  int64_t blocks;  // C++ live blocks gained
  int64_t heap;    // system allocator growth (bytes, coarse)
  int64_t psram;   // PSRAM not returned (bytes)
  int fds;         // file descriptors gained
};

// Three warm-up passes (lazily created pools and malloc's own chunk growth settle), then `n` measured passes.
template <typename F>
static Leak measure(F body, int n = CYCLES) {
  for (int i = 0; i < 3; i++) body();
  const int64_t c0 = g_new_bytes, b0 = g_new_blocks, h0 = heap_in_use();
  const int64_t p0 = hal::power::psram_free();
  const int f0 = open_fds();
  for (int i = 0; i < n; i++) body();
  Leak l;
  l.cxx = g_new_bytes - c0;
  l.blocks = g_new_blocks - b0;
  l.heap = heap_in_use() - h0;
  l.psram = p0 - (int64_t)hal::power::psram_free();
  l.fds = open_fds() - f0;
  return l;
}

template <typename F>
static void expect_no_leak(const char* what, F body) {
  const int depth = sh::stack().depth();
  const Leak l = measure(body);
  fprintf(stderr, "[leaks] %-22s c++ %+lld B (%+lld blocks), heap %+lld B, psram %+lld B, fds %+d over %d passes\n", what,
          (long long)l.cxx, (long long)l.blocks, (long long)l.heap, (long long)l.psram, l.fds, CYCLES);
  char m[112];
  snprintf(m, sizeof m, "%s: PSRAM not returned (%lld B)", what, (long long)l.psram);
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)l.psram, m);
  snprintf(m, sizeof m, "%s: C++ heap grew by %lld B in %lld blocks", what, (long long)l.cxx, (long long)l.blocks);
  TEST_ASSERT_TRUE_MESSAGE(l.cxx <= NEW_TOLERANCE, m);
  snprintf(m, sizeof m, "%s: %lld live C++ block(s) gained", what, (long long)l.blocks);
  TEST_ASSERT_TRUE_MESSAGE(l.blocks <= NEW_BLOCKS_TOLERANCE, m);
  snprintf(m, sizeof m, "%s: host heap grew by %lld B", what, (long long)l.heap);
  TEST_ASSERT_TRUE_MESSAGE(l.heap <= heap_limit(CYCLES), m);
  snprintf(m, sizeof m, "%s: %d file descriptor(s) left open", what, l.fds);
  TEST_ASSERT_EQUAL_MESSAGE(0, l.fds, m);
  TEST_ASSERT_EQUAL_MESSAGE(depth, sh::stack().depth(), "the pass leaves the stack as it found it");
}

// ---------------------------------------------------------------------------------------------- tests
void test_meters_see_a_leak() {
  static std::vector<void*> keep;
  keep.reserve(4096);
  const Leak heap_leak = measure([] { void* p = malloc(256); memset(p, 1, 256); keep.push_back(p); });
  TEST_ASSERT_TRUE_MESSAGE(heap_leak.heap > heap_limit(CYCLES), "a 256 B/pass C leak must show in the system-allocator meter");
  static std::vector<std::string*> kept;
  kept.reserve(4096);
  const Leak new_leak = measure([] { kept.push_back(new std::string(40, 'x')); });
  TEST_ASSERT_TRUE_MESSAGE(new_leak.cxx > NEW_TOLERANCE && new_leak.blocks > NEW_BLOCKS_TOLERANCE, "a 40 B/pass operator-new leak must show");
  static std::vector<char*> tiny;
  tiny.reserve(4096);
  const Leak tiny_leak = measure([] { tiny.push_back(new char[16]); });
  TEST_ASSERT_TRUE_MESSAGE(tiny_leak.cxx > NEW_TOLERANCE || tiny_leak.blocks > NEW_BLOCKS_TOLERANCE,
                           "a 1-block 16 B/pass operator-new leak must fail the C++ check");
  for (char* p : tiny) delete[] p;
  tiny.clear();
  for (std::string* p : kept) delete p;
  kept.clear();
  static std::vector<FILE*> files;
  const Leak fd_leak = measure([] { files.push_back(fopen("platformio.ini", "r")); }, 20);
  TEST_ASSERT_EQUAL(20, fd_leak.fds);
  for (FILE* f : files) fclose(f);
  files.clear();
  const Leak ps_leak = measure([] { (void)hal::power::psram_alloc(4096); });
  TEST_ASSERT_EQUAL((int)(CYCLES * 4096), (int)ps_leak.psram);
  const Leak clean = measure([] {
    void* p = malloc(4096);
    void* q = hal::power::psram_alloc(4096);
    hal::power::psram_free_block(q);
    free(p);
    delete new std::string(40, 'y');
  });
  TEST_ASSERT_EQUAL(0, (int)clean.psram);
  TEST_ASSERT_EQUAL(0, (int)clean.cxx);
  TEST_ASSERT_EQUAL(0, (int)clean.fds);
  TEST_ASSERT_TRUE(clean.heap <= heap_limit(CYCLES));
  TEST_ASSERT_EQUAL(0, (int)clean.blocks);
  for (void* p : keep) free(p);
  keep.clear();
}

// push the screen, draw it, tick it, pop it.
static void visit(const ui::Screen* s, int ticks = 1) {
  sh::push(s);
  sh::stack().draw();
  for (int i = 0; i < ticks; i++) {
    sh::stack().tick();
    sh::stack().draw();
  }
  sh::pop();
}

void test_system_screens() {
  put("/books/a.epub", "aaa");
  put("/books/b.txt", "bbb");
  put("/ships/aaa.lua", "-- @ship Alpha\n-- @api 1\n-- @version 1.0\nship.render = function() end\n");
  const std::string good = std::string("\"size\":10,\"sha256\":\"") + std::string(64, 'a') + "\"";
  put("/cache/dock/catalog.json",
      "{\"dock\":1,\"base\":\"https://dock.test/dock/\",\"items\":["
      "{\"id\":\"snake\",\"kind\":\"ship\",\"title\":\"Snake\",\"version\":\"1.0.0\",\"path\":\"ships/snake.lua\",\"tags\":[\"game\"]," + good + "},"
      "{\"id\":\"clock\",\"kind\":\"ship\",\"title\":\"Pocket Clock\",\"version\":\"0.3.0\",\"path\":\"ships/clock.lua\",\"tags\":[\"tool\"]," + good + "}]}");
  H::net_set_aps({[] { hal::net::Ap a{}; strncpy(a.ssid, "HomeNet", 32); a.rssi = -45; return a; }()});
  sh::home_refresh();

  expect_no_leak("home", [] { visit(&sh::home_screen); });
  expect_no_leak("settings", [] { visit(&sh::settings_screen); });
  expect_no_leak("settings > time", [] {
    sh::push(&sh::settings_screen);
    sh::stack().key(Key::Ok, false);  // the Time page
    sh::stack().draw();
    sh::stack().pop_to_root();  // back to the root screen
    sh::mark_dirty();
  });
  expect_no_leak("diagnostics", [] { visit(&sh::diagnostics_screen); });
  expect_no_leak("calibration", [] { visit(&sh::calibration_screen); });
  expect_no_leak("library", [] { visit(&sh::library_screen); });
  expect_no_leak("dock", [] { visit(&sh::dock_screen, 3); });
  expect_no_leak("wifi", [] { visit(&sh::wifi_screen, 4); });
  expect_no_leak("transfer menu", [] { visit(&sh::transfer_screen); });
  expect_no_leak("usb drive (idle)", [] { visit(&sh::usbdrive_screen); });
  expect_no_leak("wifi transfer", [] { visit(&sh::wifitransfer_screen); });
}

void test_reader() {
  copy_fixture("test/fixtures/epub3_nav.epub", "/books/nav.epub");
  copy_fixture("test/fixtures/broken.epub", "/books/broken.epub");
  expect_no_leak("reader (open, menu)", [] {
    TEST_ASSERT_TRUE(br::open("/books/nav.epub"));
    sh::stack().draw();
    sh::stack().key(Key::Next, false);  // a page turn
    sh::stack().draw();
    sh::stack().key(Key::Ok, false);    // the menu
    sh::stack().draw();
    sh::stack().key(Key::Back, false);  // menu -> page
    sh::stack().key(Key::Back, false);  // page -> out
  });
  expect_no_leak("reader (unreadable)", [] {
    br::open("/books/broken.epub");
    sh::stack().draw();
    sh::stack().key(Key::Back, false);
  });
}

void test_browser() {
  TEST_ASSERT_TRUE(H::net_load_fixtures("test/fixtures/web/fixtures.json"));
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "secret", 1000));
  expect_no_leak("browser (home)", [] {
    TEST_ASSERT_TRUE(bw::open());
    sh::stack().draw();
    sh::stack().key(Key::Back, false);
  });
  // The page is fetched once (online), then every pass reopens it from the cache with the radio off: the host net HAL
  // records every request in a vector (a test recorder that only grows), which would read as a leak of ours.
  TEST_ASSERT_TRUE(bw::open_url("https://example.com/news/"));
  for (int i = 0; i < 3; i++) sh::stack().tick();
  sh::stack().key(Key::Back, false);
  sh::stack().key(Key::Back, false);
  bw::reset();
  hal::net::wifi_off();
  const size_t calls = H::net_calls().size();
  expect_no_leak("browser (page, links)", [] {
    TEST_ASSERT_TRUE(bw::open_url("https://example.com/news/"));
    for (int i = 0; i < 3; i++) {
      sh::stack().draw();
      sh::stack().tick();
    }
    TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
    sh::stack().key(Key::Ok, false);  // the links list
    sh::stack().draw();
    sh::stack().key(Key::Back, false);
    sh::stack().key(Key::Back, false);  // history empty: Home
    sh::stack().key(Key::Back, false);  // out of the browser
    bw::reset();
  });
  TEST_ASSERT_EQUAL_MESSAGE((int)calls, (int)H::net_calls().size(), "the passes made no requests");
}

void test_lua_ship() {
  put("/ships/t.lua",
      "local sel = 1\n"
      "function ship.render(ui)\n"
      "  ui.heading('Leak check')\n"
      "  for i = 1, 20 do ui.item('Row number ' .. i, {selected = (i == sel)}) end\n"
      "  ui.hints({'back', 'ok', 'left', 'right'})\n"
      "end\n"
      "function ship.press(k) if k == 'down' then sel = sel + 1 end end\n");
  expect_no_leak("lua ship", [] {
    lua::ship_screen::set_ship("/ships/t.lua");
    sh::push(&lua::ship_screen::screen);
    sh::stack().draw();
    sh::stack().key(Key::Next, false);
    sh::stack().draw();
    sh::stack().tick();
    sh::stack().key(Key::Back, false);  // docks, closes the VM, pops
  });
  expect_no_leak("lua ship (error)", [] {
    put("/ships/e.lua", "function ship.render(ui) error('boom') end\n");
    lua::ship_screen::set_ship("/ships/e.lua");
    sh::push(&lua::ship_screen::screen);
    sh::stack().draw();
    sh::stack().key(Key::Back, false);
  });
}

int main(int, char**) {
  UNITY_BEGIN();
  const char* only = getenv("LEAK_ONLY");  // e.g. LEAK_ONLY=lua_ship to look at one group
  if (!only || strstr("meters_see_a_leak", only)) RUN_TEST(test_meters_see_a_leak);
  if (!only || strstr("system_screens", only)) RUN_TEST(test_system_screens);
  if (!only || strstr("reader", only)) RUN_TEST(test_reader);
  if (!only || strstr("browser", only)) RUN_TEST(test_browser);
  if (!only || strstr("lua_ship", only)) RUN_TEST(test_lua_ship);
  return UNITY_END();
}
