// test_leaks (Phase 5.5b, task P4): enter and leave every system screen, the reader, the browser and a Lua ship 100 times
// in the host sim; after each loop two meters must be back at their starting level:
//   - PSRAM accounting (hal::power::psram_free(): every arena a screen takes through psram_alloc is returned), exactly;
//   - C++ heap: this binary replaces global operator new / delete with counting versions (exact live bytes and live
//     blocks), so every std::string / vector / new in the firmware code is accounted; within NEW_TOLERANCE bytes over the
//     whole loop (warm-up passes first, so one-time caches do not count);
//   - the C allocator's own statistics (malloc_zone_statistics on macOS, mallinfo2 on glibc) as a coarse backstop for C
//     malloc (Lua, stdio): HEAP_TOLERANCE over the loop. macOS size_in_use is exact here: a 1 KiB step
//     plus 64 B per pass (the two Lua groups add a documented one-time allowance);
//   - open file descriptors (a leaked FILE shows up there).
// Every loop must also gain no live C++ block. A self-check proves the meters see small leaks: a 1-block, 16 B/pass
// operator-new leak must fail the C++ check, a 256 B/pass malloc leak the heap check, a 4 KiB/pass PSRAM leak the PSRAM one.
#include <stdio.h>
#include <execinfo.h>
#include <fcntl.h>
#include <setjmp.h>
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
#include "apps/calendar.h"
#include "apps/clock.h"
#include "apps/companion.h"
#include "apps/connections.h"
#include "apps/dictionary.h"
#include "apps/drive.h"
#include "apps/files.h"
#include "apps/focus.h"
#include "apps/gmail.h"
#include "apps/harbor.h"
#include "apps/lockscreen.h"
#include "apps/messages.h"
#include "apps/news.h"
#include "apps/notes.h"
#include "apps/nowreading.h"
#include "apps/pages.h"
#include "apps/reminders.h"
#include "apps/stats.h"
#include "apps/timer.h"
#include "apps/update.h"
#include "apps/reader.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "apps/wifi.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/host/hooks.h"
#include "hal/kv.h"
#include "hal/net.h"
#include "net/feeds.h"
#include "net/ntfy.h"
#include "net/openmeteo.h"
#include "reader/notes.h"
#include "sys/focuslog.h"
#include "sys/quietwake.h"
#include "sys/readstats.h"
#include "sys/reminders.h"
#include "sys/usage.h"
#include "sys/tilt.h"
#include "sys/fsutil.h"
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
namespace dic = apps::dictionary;
namespace an = apps::notes;
namespace rn = reader::notes;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static int cycles() {  // LEAK_CYCLES=400 pio test ... to look at a trend
  const char* e = getenv("LEAK_CYCLES");
  return e && atoi(e) > 0 ? atoi(e) : 100;
}
#define CYCLES cycles()
static const int64_t NEW_TOLERANCE = 256;            // C++ heap, exact bytes over the loop (measured: 0, reader +96)
static const int64_t NEW_BLOCKS_TOLERANCE = 0;       // live C++ blocks: any per-pass block leak shows as +CYCLES
// System allocator (macOS size_in_use: exact, and 0 B in every group but the two Lua ones): a small step for the allocator's own
// bookkeeping plus a per-pass budget, tight enough that a 256 B/pass malloc leak fails at 6 passes (1536 B against 1408 B),
// at 12 passes and at 100 (test_meters_see_a_leak proves it at each count).
static const int64_t HEAP_STEP = 1024;
static const int64_t HEAP_PER_PASS = 64;
static int64_t heap_limit(int passes) { return HEAP_STEP + HEAP_PER_PASS * passes; }
// Fixed one-time growth of the Lua VM that the warm-up does not settle: the two Lua ship loops measure about +16 KiB each.
// 15 KiB + HEAP_STEP keeps the Lua limit exactly at the pre-Phase-11 value (16 KiB + 64 B/pass): no group got looser.
static const int64_t LUA_HEAP_ALLOWANCE = 15 * 1024;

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
  net::ntfy::reset();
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
  net::ntfy::reset();  // frees the inbox block before the next setUp forgets the PSRAM accounting
  sys::reminders::reset();
  sys::focuslog::todo_reset();
  sys::readstats::reset();
  apps::focus::reset();
  lua::ship_screen::reset();
  br::reset();
  bw::reset();
  dic::reset();
  an::reset();
  rn::close();
  sh::dock_reset();
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---------------------------------------------------------------------------------------------- the meters
// Counting global operator new / delete: a 16-byte header in front of each block holds its size.
static int64_t g_new_bytes = 0, g_new_blocks = 0;
// LEAK_TRACE=1: remember every live block (open addressing on the pointer) so that a failing group can list the sizes
// that are live at its end and were not live at its start (see dump_new_blocks()).
static const size_t kTraceSlots = 1 << 18;
static bool g_trace = false, g_measuring = false;
static struct TraceSlot {
  void* p;
  size_t n;
  uint32_t gen;
} g_slots[kTraceSlots];
static uint32_t g_gen = 1;
static void trace_add(void* p, size_t n) {
  size_t i = ((size_t)p >> 4) & (kTraceSlots - 1);
  for (size_t k = 0; k < kTraceSlots; k++, i = (i + 1) & (kTraceSlots - 1))
    if (!g_slots[i].p || g_slots[i].p == (void*)1) {
      g_slots[i] = {p, n, g_gen};
      return;
    }
}
static void trace_del(void* p) {
  size_t i = ((size_t)p >> 4) & (kTraceSlots - 1);
  for (size_t k = 0; k < kTraceSlots && g_slots[i].p; k++, i = (i + 1) & (kTraceSlots - 1))
    if (g_slots[i].p == p) {
      g_slots[i].p = (void*)1;  // tombstone
      return;
    }
}
static const int kHist = 4096;  // exact sizes below this
static void live_hist(int* h) {
  for (size_t i = 0; i < kTraceSlots; i++)
    if (g_slots[i].p > (void*)1 && g_slots[i].n < (size_t)kHist) h[g_slots[i].n]++;
}
static void* counted_alloc(size_t n) {
  unsigned char* raw = (unsigned char*)malloc(n + 16);
  if (!raw) return nullptr;
  memcpy(raw, &n, sizeof n);
  g_new_bytes += (int64_t)n;
  g_new_blocks++;
  if (g_trace) {
    trace_add(raw + 16, n);
    static const char* want = getenv("LEAK_TRACE_SIZE");  // LEAK_TRACE_SIZE=512: print where blocks of that size come from
    if (want && g_measuring && (size_t)atoi(want) == n) {
      void* bt[12];
      const int k = backtrace(bt, 12);
      fprintf(stderr, "[leaks] alloc %zu B at:\n", n);
      backtrace_symbols_fd(bt, k, 2);
    }
  }
  return raw + 16;
}
static void counted_free(void* p) {
  if (!p) return;
  unsigned char* raw = (unsigned char*)p - 16;
  size_t n;
  memcpy(&n, raw, sizeof n);
  g_new_bytes -= (int64_t)n;
  g_new_blocks--;
  if (g_trace) trace_del(p);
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
static Leak measure(F body, int n) {
  for (int i = 0; i < 3; i++) body();
  int start_h[kHist] = {0};
  if (g_trace) live_hist(start_h);
  const int64_t c0 = g_new_bytes, b0 = g_new_blocks, h0 = heap_in_use();
  const int64_t p0 = hal::power::psram_free();
  const int f0 = open_fds();
  g_measuring = true;
  for (int i = 0; i < n; i++) body();
  g_measuring = false;
  Leak l;
  l.cxx = g_new_bytes - c0;
  l.blocks = g_new_blocks - b0;
  l.heap = heap_in_use() - h0;
  l.psram = p0 - (int64_t)hal::power::psram_free();
  l.fds = open_fds() - f0;
  if (g_trace && (l.cxx > NEW_TOLERANCE || l.blocks > NEW_BLOCKS_TOLERANCE)) {
    int now_h[kHist] = {0};
    live_hist(now_h);
    fprintf(stderr, "[leaks] live C++ block sizes that changed in count over the measured passes (size: before -> after):\n");
    for (int i = 0; i < kHist; i++)
      if (now_h[i] != start_h[i]) fprintf(stderr, "[leaks]   %d B: %d -> %d\n", i, start_h[i], now_h[i]);
  }
  return l;
}
template <typename F>
static Leak measure(F body) {
  return measure(body, CYCLES);
}

// Passes for the screens added in Phase 11: they draw with real data and the host draws pixel by pixel, so a pass costs
// 10-50 ms. 12 passes still show any leak of a block per pass (12 live blocks against a tolerance of 0), a growing string
// or vector of 22 B per pass (264 B against 256 B), and any PSRAM block (exact). LEAK_CYCLES=n runs them with n passes.
static int quick_cycles() { return getenv("LEAK_CYCLES") ? CYCLES : (CYCLES < 12 ? CYCLES : 12); }

template <typename F>
static void expect_no_leak(const char* what, F body, int passes = 0, int64_t heap_allow = 0) {
  if (passes <= 0) passes = CYCLES;
  const int depth = sh::stack().depth();
  const Leak l = measure(body, passes);
  fprintf(stderr, "[leaks] %-22s c++ %+lld B (%+lld blocks), heap %+lld B, psram %+lld B, fds %+d over %d passes\n", what,
          (long long)l.cxx, (long long)l.blocks, (long long)l.heap, (long long)l.psram, l.fds, passes);
  char m[112];
  snprintf(m, sizeof m, "%s: PSRAM not returned (%lld B)", what, (long long)l.psram);
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)l.psram, m);
  snprintf(m, sizeof m, "%s: C++ heap grew by %lld B in %lld blocks", what, (long long)l.cxx, (long long)l.blocks);
  TEST_ASSERT_TRUE_MESSAGE(l.cxx <= NEW_TOLERANCE, m);
  snprintf(m, sizeof m, "%s: %lld live C++ block(s) gained", what, (long long)l.blocks);
  TEST_ASSERT_TRUE_MESSAGE(l.blocks <= NEW_BLOCKS_TOLERANCE, m);
  snprintf(m, sizeof m, "%s: host heap grew by %lld B", what, (long long)l.heap);
  TEST_ASSERT_TRUE_MESSAGE(l.heap <= heap_limit(passes) + heap_allow, m);
  snprintf(m, sizeof m, "%s: %d file descriptor(s) left open", what, l.fds);
  TEST_ASSERT_EQUAL_MESSAGE(0, l.fds, m);
  TEST_ASSERT_EQUAL_MESSAGE(depth, sh::stack().depth(), "the pass leaves the stack as it found it");
}

// ---------------------------------------------------------------------------------------------- tests
// The self-check runs at every pass count that a group uses (CYCLES, quick_cycles(), and the 6 of the sleep sequence), so the
// claim "a leak of this size fails" is proved for the groups that run that few passes, not only for the long ones.
static void meters_see_a_leak_at(int passes) {
  char m[96];
  static std::vector<void*> keep;
  keep.reserve(4096);
  const Leak heap_leak = measure([] { void* p = malloc(256); memset(p, 1, 256); keep.push_back(p); }, passes);
  snprintf(m, sizeof m, "a 256 B/pass C leak must show in the system-allocator meter at %d passes", passes);
  TEST_ASSERT_TRUE_MESSAGE(heap_leak.heap > heap_limit(passes), m);
  static std::vector<std::string*> kept;
  kept.reserve(4096);
  const Leak new_leak = measure([] { kept.push_back(new std::string(40, 'x')); }, passes);
  snprintf(m, sizeof m, "a 40 B/pass operator-new leak must show at %d passes", passes);
  TEST_ASSERT_TRUE_MESSAGE(new_leak.cxx > NEW_TOLERANCE && new_leak.blocks > NEW_BLOCKS_TOLERANCE, m);
  static std::vector<char*> tiny;
  tiny.reserve(4096);
  const Leak tiny_leak = measure([] { tiny.push_back(new char[16]); }, passes);
  snprintf(m, sizeof m, "a 1-block 16 B/pass operator-new leak must fail the C++ check at %d passes", passes);
  TEST_ASSERT_TRUE_MESSAGE(tiny_leak.cxx > NEW_TOLERANCE || tiny_leak.blocks > NEW_BLOCKS_TOLERANCE, m);
  for (char* p : tiny) delete[] p;
  tiny.clear();
  for (std::string* p : kept) delete p;
  kept.clear();
  const Leak ps_leak = measure([] { (void)hal::power::psram_alloc(4096); }, passes);
  TEST_ASSERT_EQUAL(passes * 4096, (int)ps_leak.psram);
  const Leak clean = measure([] {
    void* p = malloc(4096);
    void* q = hal::power::psram_alloc(4096);
    hal::power::psram_free_block(q);
    free(p);
    delete new std::string(40, 'y');
  }, passes);
  TEST_ASSERT_EQUAL(0, (int)clean.psram);
  TEST_ASSERT_EQUAL(0, (int)clean.cxx);
  TEST_ASSERT_EQUAL(0, (int)clean.fds);
  TEST_ASSERT_TRUE(clean.heap <= heap_limit(passes));
  TEST_ASSERT_EQUAL(0, (int)clean.blocks);
  for (void* p : keep) free(p);
  keep.clear();
}

void test_meters_see_a_leak() {
  meters_see_a_leak_at(CYCLES);
  meters_see_a_leak_at(quick_cycles());
  meters_see_a_leak_at(6);
  static std::vector<FILE*> files;
  const Leak fd_leak = measure([] { files.push_back(fopen("platformio.ini", "r")); }, 20);
  TEST_ASSERT_EQUAL(20, fd_leak.fds);
  for (FILE* f : files) fclose(f);
  files.clear();
}

// Typing on the shared on-screen keyboard through the screen's key path (the Keyboard is copied to find the keys to press).
template <typename P>
static std::vector<Key> kbd_path_to(P pred) {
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
  TEST_FAIL_MESSAGE("keyboard key not found");
  return {};
}
static void press(Key k, bool held = false) {
  sh::stack().key(k, held);
  sh::stack().draw();
}
static void kbd_type(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::vector<Key> keys = kbd_path_to([&](ui::Keyboard& kb) {
      ui::Keyboard t = kb;
      t.key(Key::Ok);
      return strlen(t.text()) == 1 && t.text()[0] == *c;
    });
    for (Key k : keys) press(k);
    press(Key::Ok);
    for (size_t i = 0; i < keys.size(); i++) press(keys[i] == Key::Next ? Key::Prev : Key::Left);
  }
}
static void kbd_submit() {
  const std::vector<Key> keys = kbd_path_to([](ui::Keyboard& kb) {
    ui::Keyboard t = kb;
    return t.key(Key::Ok) == ui::Keyboard::Result::Submit;
  });
  for (Key k : keys) press(k);
  press(Key::Ok);
}
static void pop_to(int depth) {
  while (sh::stack().depth() > depth) sh::pop();
  H::display_clear_calls();
}
// Bytes of the frame buffer that are not white: a page that drew something has many, a blank one none.
static int fb_ink() {
  const uint8_t* f = hal::display::fb();
  int n = 0;
  for (int i = 0; i < 48000; i++) n += f[i] != 0xFF;
  return n;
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
  // Settings > Time > Time zone: the picker holds a PSRAM block while it is open. Every pass starts with no city stored, so the
  // picker opens on the Search row; it types a search, submits it and picks the first match (which stores a city).
  expect_no_leak("settings > time zone",
                 [] {
                   sys::settings::set_raw("tz", "{\"offset_min\":0}");
                   const int base = sh::stack().depth();
                   sh::push(&sh::settings_screen);
                   sh::stack().draw();
                   press(Key::Ok);  // the Time page
                   press(Key::Ok);  // Time zone
                   TEST_ASSERT_EQUAL_MESSAGE(base + 3, sh::stack().depth(), "the time zone picker must be open");
                   press(Key::Ok);  // Search city: the keyboard
                   kbd_type("lis");
                   kbd_submit();
                   press(Key::Ok);  // the first match: stored, the picker closes
                   TEST_ASSERT_EQUAL_MESSAGE(base + 2, sh::stack().depth(), "picking a city closes the picker");
                   std::string raw;
                   TEST_ASSERT_TRUE(sys::settings::get_raw("tz", raw));
                   TEST_ASSERT_TRUE_MESSAGE(raw.find("\"city\"") != std::string::npos, "a city was stored");
                   pop_to(base);
                 },
                 quick_cycles());
  expect_no_leak("settings > time zone (cancel)",
                 [] {
                   sys::settings::set_raw("tz", "{\"offset_min\":0}");
                   const int base = sh::stack().depth();
                   sh::push(&sh::settings_screen);
                   sh::stack().draw();
                   press(Key::Ok);
                   press(Key::Ok);
                   press(Key::Ok);  // the keyboard
                   press(Key::Back);  // cancel it
                   press(Key::Next);
                   press(Key::Prev);
                   press(Key::Back);  // leave the picker
                   TEST_ASSERT_EQUAL(base + 2, sh::stack().depth());
                   pop_to(base);
                 },
                 quick_cycles());
  // Settings sub-screens reached through their Settings rows (the Settings list keeps its selection, so every group walks Next to
  // the row and walks Prev back). Row numbers: the apps/settings.cpp Row enum (kCard 11, kCrash 12, kReset 14, kBackup 16, kLock 19).
  // Nothing here confirms a destructive dialog: Reset and Restore are opened and cancelled (their Confirm restarts the device, which
  // cannot run on the host).
  struct SettingsRow {
    static void open(int row, int expect_depth) {
      sh::push(&sh::settings_screen);
      sh::stack().draw();
      for (int i = 0; i < row; i++) press(Key::Next);
      press(Key::Ok);
      TEST_ASSERT_EQUAL_MESSAGE(expect_depth, sh::stack().depth(), "the Settings sub-screen must be open");
    }
    static void close(int row, int base) {
      while (sh::stack().depth() > base + 1) press(Key::Back);  // back to the Settings root
      for (int i = 0; i < row; i++) press(Key::Prev);
      pop_to(base);
    }
  };
  expect_no_leak("settings > check card",
                 [] {
                   const int base = sh::stack().depth();
                   SettingsRow::open(11, base + 2);
                   press(Key::Ok);  // test again
                   SettingsRow::close(11, base);
                 },
                 quick_cycles());
  put("/data/crash/20261113-110000.txt", "Shipwright crash report\nreset: panic\npc: 0x42001234\nstack: a b c\n");
  put("/data/crash/20261112-090000.txt", "Shipwright crash report\nreset: watchdog\n");
  expect_no_leak("settings > crash reports",
                 [] {
                   const int base = sh::stack().depth();
                   SettingsRow::open(12, base + 2);
                   press(Key::Next);
                   press(Key::Prev);
                   press(Key::Ok);    // one report in full
                   press(Key::Back);  // back to the list
                   press(Key::Next);
                   press(Key::Ok);
                   SettingsRow::close(12, base);
                 },
                 quick_cycles());
  expect_no_leak("settings > backup and restore",
                 [] {
                   const int base = sh::stack().depth();
                   SettingsRow::open(16, base + 2);
                   press(Key::Ok);    // Save a backup (writes /data/backup/settings-*.json)
                   press(Key::Next);  // Restore from a backup
                   press(Key::Ok);
                   TEST_ASSERT_EQUAL_MESSAGE(base + 3, sh::stack().depth(), "the backup list must be open");
                   press(Key::Ok);  // the Confirm dialog: its default is Cancel, so nothing is restored
                   press(Key::Ok);
                   TEST_ASSERT_EQUAL(base + 3, sh::stack().depth());
                   SettingsRow::close(16, base);
                 },
                 quick_cycles());
  expect_no_leak("settings > reset (cancel)",
                 [] {
                   const int base = sh::stack().depth();
                   SettingsRow::open(14, base + 2);
                   press(Key::Ok);  // Reset settings: the Confirm dialog (default Cancel)
                   press(Key::Ok);  // cancel
                   press(Key::Next);
                   press(Key::Ok);  // Erase everything: the Confirm dialog
                   press(Key::Ok);  // cancel
                   TEST_ASSERT_EQUAL(base + 2, sh::stack().depth());
                   SettingsRow::close(14, base);
                 },
                 quick_cycles());
  expect_no_leak("settings > lock screen > quiet hours",
                 [] {
                   const int base = sh::stack().depth();
                   SettingsRow::open(19, base + 2);
                   press(Key::Next);
                   press(Key::Next);
                   press(Key::Ok);  // Quiet hours
                   TEST_ASSERT_EQUAL_MESSAGE(base + 3, sh::stack().depth(), "the quiet hours page must be open");
                   press(Key::Ok);  // on
                   press(Key::Ok);  // off again
                   press(Key::Next);
                   press(Key::Ok);  // the time picker
                   press(Key::Right);
                   press(Key::Ok);  // set
                   press(Key::Ok);  // the picker again
                   press(Key::Prev);
                   press(Key::Back);  // cancel it
                   press(Key::Prev);  // each list goes back to its first row for the next pass
                   press(Key::Back);  // leave Quiet hours
                   press(Key::Prev);
                   press(Key::Prev);
                   SettingsRow::close(19, base);
                 },
                 quick_cycles());
  // Home > Connect: the connected apps list (home.cpp, not exported: reached through the Home row, no Frequent section).
  sys::settings::set_int("home.frequent", 0);
  expect_no_leak("home > connect",
                 [] {
                   const int base = sh::stack().depth();
                   sh::home_reset();
                   sh::push(&sh::home_screen);
                   sh::stack().draw();
                   for (int i = 0; i < 12; i++) press(Key::Next);  // Now Reading ... Stats, then Connect
                   press(Key::Ok);
                   TEST_ASSERT_EQUAL_MESSAGE(base + 2, sh::stack().depth(), "the Connect list must be open");
                   press(Key::Next);
                   press(Key::Next);
                   press(Key::Prev);
                   press(Key::Back);
                   pop_to(base);
                 },
                 quick_cycles());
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
  }, 0, LUA_HEAP_ALLOWANCE);
  expect_no_leak("lua ship (error)", [] {
    put("/ships/e.lua", "function ship.render(ui) error('boom') end\n");
    lua::ship_screen::set_ship("/ships/e.lua");
    sh::push(&lua::ship_screen::screen);
    sh::stack().draw();
    sh::stack().key(Key::Back, false);
  }, 0, LUA_HEAP_ALLOWANCE);
}

// ---------------------------------------------------------------------------------------------- Phase 11: real data
namespace hal::host {
void net_reset();  // clears the request recorder, the fixtures and the link state (defined in net_host.cpp)
}

static const int64_t NOW = 1794571200;  // setUp's clock: 2026-11-13 12:00 UTC

static std::string jesc(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (c == '\n') o += "\\n";
    else o += c;
  }
  return o + "\"";
}
static std::string cal_event(int64_t s, int64_t e, bool all, const char* t, const char* loc, const char* d) {
  char b[1400];
  snprintf(b, sizeof b, "{\"s\":%lld,\"e\":%lld,\"all\":%s,\"t\":\"%s\",\"loc\":\"%s\",\"d\":\"%s\"}\n", (long long)s, (long long)e,
           all ? "true" : "false", t, loc, d);
  return b;
}
static const char* kForecast =
    "{\"latitude\":38.72,\"longitude\":-9.14,\"timezone\":\"Europe/Lisbon\","
    "\"current\":{\"time\":\"2026-11-13T12:00\",\"interval\":900,\"temperature_2m\":18.2,\"weather_code\":61},"
    "\"daily\":{\"time\":[\"2026-11-13\",\"2026-11-14\",\"2026-11-15\",\"2026-11-16\",\"2026-11-17\",\"2026-11-18\"],"
    "\"weather_code\":[61,63,0,2,71,95],\"temperature_2m_max\":[18.6,17.2,20.4,19.5,2.9,15.1],"
    "\"temperature_2m_min\":[12.2,11.8,10.6,9.9,-3.4,8.5],\"precipitation_probability_max\":[70,90,0,10,null,60],"
    "\"wind_speed_10m_max\":[22.4,31.0,12.7,9.2,18.8,40.1]}}";
static const char* kRssDoc =
    "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>Harbor Times</title>"
    "<item><title>Ferry timetable changes from Monday</title><link>https://news.example/a</link><pubDate>Fri, 13 Nov 2026 10:30:00 GMT</pubDate></item>"
    "<item><title>Lighthouse reopens after repairs</title><link>https://news.example/b</link><pubDate>Fri, 13 Nov 2026 08:00:00 GMT</pubDate></item>"
    "<item><title>Cafe &amp; bakery wins a prize for its sourdough</title><link>https://news.example/c</link><pubDate>Thu, 12 Nov 2026 18:00:00 GMT</pubDate></item>"
    "</channel></rss>";

static std::string g_fx_json;  // net fixtures for the online passes
static void write_fixtures() {
  put("/fx/forecast.json", kForecast);
  put("/fx/rss.xml", kRssDoc);
  net::openmeteo::Place pl;
  snprintf(pl.name, sizeof pl.name, "Lisbon");
  pl.lat = 38.7167;
  pl.lon = -9.1333;
  snprintf(pl.q, sizeof pl.q, "Lisbon");
  std::string js = "{\"" + net::openmeteo::forecast_url(pl, false) + "\":{\"status\":200,\"file\":\"forecast.json\"},"
                   "\"https://news.example/feed.xml\":{\"status\":200,\"file\":\"rss.xml\"}}";
  put("/fx/fixtures.json", js);
  g_fx_json = g_tmp + "/sd/fx/fixtures.json";
}
// Every pass of an online test starts and ends with the link in the same state, and drops the request recorder (a test
// vector that only grows) together with the fixtures; they are loaded again at the start of the next pass.
static void net_pass_begin() {
  TEST_ASSERT_TRUE(H::net_load_fixtures(g_fx_json.c_str()));
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "secret", 1000));
}
static void net_pass_end() {
  hal::net::wifi_off();
  H::net_reset();
}

// A card that has something on every screen: calendar, reminders, tasks and focus log, reading stats, weather (with an air
// quality reading), news, two feeds, mail, drive, pages and messages, an account, a book that is being read.
static void seed_card() {
  std::string cal = "{\"v\":1,\"synced\":1794560000,\"source\":\"ics\"}\n";
  cal += cal_event(NOW + 3600, NOW + 7200, false, "Dentist", "Rua Augusta 12", "Bring the card.");
  cal += cal_event(NOW - 86400, NOW + 86400, true, "Ship builders conference", "Porto", "");
  cal += cal_event(NOW + 90000, NOW + 93600, false, "Lunch with Ana", "Caf\\u00e9 Central, Lisbon", "Bring the draft of the harbour map.\\nAna is vegetarian.");
  cal += cal_event(NOW + 5 * 86400, NOW + 5 * 86400 + 1800, false, "Standup", "", "");
  put("/data/calendar.jsonl", cal);

  sys::reminders::reset();
  sys::reminders::add("Pay the rent", NOW + 600, sys::reminders::Repeat::None);
  sys::reminders::add("Water the plants", NOW - 3600, sys::reminders::Repeat::Daily);
  sys::reminders::add("Call the bank", NOW + 86400, sys::reminders::Repeat::Weekly);
  sys::focuslog::todo_reset();
  sys::focuslog::todo_add("Write the report");
  sys::focuslog::todo_add("Reply to Sam");
  sys::focuslog::todo_add("Book the ferry");
  sys::focuslog::append("Write the report", NOW - 7200, 25);
  sys::focuslog::append("Reply to Sam", NOW - 3600, 25);
  sys::focuslog::append("Write the report", NOW - 86400, 50);

  // a book that is being read, with a state file, and a few reading sessions
  const std::string bpath = "/books/nav.epub";
  copy_fixture("test/fixtures/epub3_nav.epub", bpath);
  struct stat st;
  stat((g_tmp + "/sd" + bpath).c_str(), &st);
  char id[9];
  sys::fsutil::id8(bpath.c_str(), (uint32_t)st.st_size, id);
  char js[400];
  snprintf(js, sizeof js, "{\"v\":1,\"path\":\"%s\",\"title\":\"A Leak Check Story\",\"spine\":1,\"char\":5,\"pct\":42,\"updated\":%lld}",
           bpath.c_str(), (long long)(NOW - 600));
  put(std::string("/data/books/") + id + "/state.json", js);
  sys::readstats::reset();
  sys::readstats::set_title(id, "A Leak Check Story");
  for (int d = 0; d < 3; d++) {
    for (int i = 0; i < 6; i++) sys::readstats::on_page_turn(id, NOW - d * 86400 - 3600 + i * 60);
    sys::readstats::on_leave(NOW - d * 86400 - 3600 + 400);
  }

  net::openmeteo::Weather w;
  net::openmeteo::Place pl;
  snprintf(pl.name, sizeof pl.name, "Lisbon");
  pl.lat = 38.7167;
  pl.lon = -9.1333;
  snprintf(pl.q, sizeof pl.q, "Lisbon");
  TEST_ASSERT_TRUE(net::openmeteo::parse_forecast(kForecast, strlen(kForecast), pl, false, NOW - 600, w));
  w.aq.have = true;
  w.aq.at = NOW - 600;
  w.aq.us = 87;
  w.aq.eu = 41;
  w.aq.pm25 = 21.5f;
  w.aq.pm10 = 34.f;
  TEST_ASSERT_TRUE(net::openmeteo::save_weather(w));
  TEST_ASSERT_TRUE(net::openmeteo::save_place(pl));

  net::feeds::Headline h[3];
  snprintf(h[0].title, sizeof h[0].title, "Ferry timetable changes from Monday");
  snprintf(h[0].source, sizeof h[0].source, "Harbor Times");
  snprintf(h[0].link, sizeof h[0].link, "https://news.example/a");
  h[0].time = NOW - 3600;
  snprintf(h[1].title, sizeof h[1].title, "Lighthouse reopens after repairs, with a long headline that needs two lines of text on the page");
  snprintf(h[1].source, sizeof h[1].source, "Harbor Times");
  snprintf(h[1].link, sizeof h[1].link, "https://news.example/b");
  h[1].time = NOW - 7200;
  snprintf(h[2].title, sizeof h[2].title, "Cafe wins a prize");
  snprintf(h[2].source, sizeof h[2].source, "Harbor Times");
  h[2].time = NOW - 86400;
  TEST_ASSERT_TRUE(net::feeds::save_news(h, 3, NOW - 7200));
  put("/data/feeds.json", "{\"v\":1,\"feeds\":[{\"name\":\"Harbor Times\",\"url\":\"https://news.example/feed.xml\"},{\"name\":\"Second\",\"url\":\"https://second.example/rss\"}]}");

  std::string mail = "{\"v\":1,\"fetched\":" + std::to_string((long long)(NOW - 420)) + ",\"items\":[";
  std::string drv = "{\"v\":1,\"fetched\":" + std::to_string((long long)(NOW - 90)) + ",\"items\":[";
  for (int i = 0; i < 5; i++) {
    char b[600];
    snprintf(b, sizeof b, "%s{\"from\":\"Sam Rivera %d\",\"subject\":\"Lunch on Friday? number %d\",\"snippet\":\"Hi there, this is the first part of the message so you can decide.\",\"date\":%lld}",
             i ? "," : "", i, i, (long long)(NOW - 600 - i * 7000));
    mail += b;
    snprintf(b, sizeof b, "%s{\"name\":\"Budget %d.pdf\",\"type\":\"PDF\",\"modified\":%lld,\"size\":%d}", i ? "," : "", 2027 + i,
             (long long)(NOW - 3000 - i * 40000), 482113 + i);
    drv += b;
  }
  put("/data/gmail.json", mail + "]}");
  put("/data/drive.json", drv + "]}");

  // pages and messages: the ntfy topic and a few messages in the inbox
  TEST_ASSERT_TRUE(hal::kv::set(net::ntfy::kSecretNs, net::ntfy::kSecretKey, "{\"base\":\"https://ntfy.sh\",\"topic\":\"abcDEF123xyz\"}"));
  net::ntfy::reset();
  for (int i = 0; i < 4; i++) {
    std::string line = "{\"id\":\"m" + std::to_string(i) + "\",\"time\":" + std::to_string((long long)(NOW - 3600 + i * 60)) +
                       ",\"event\":\"message\",\"topic\":\"abcDEF123xyz\",\"title\":" + jesc(i % 2 ? "Backup bot" : "Refactor agent") +
                       ",\"message\":" + jesc("Update number " + std::to_string(i) + ": the job finished, a rather long line that wraps over a few lines on the little screen.") + "}\n";
    net::ntfy::ingest(line.data(), line.size());
  }
  TEST_ASSERT_EQUAL(sys::secrets::Result::Ok, sys::secrets::acct_put_bearer("acct.github", "GitHub", "api.github.com", "ghp_token", NOW - 86400));
  write_fixtures();
}

// push the screen, run `keys` (a draw after each), come back to the depth we started at
static void drive_screen(const ui::Screen* s, std::initializer_list<Key> keys, int ticks = 1) {
  const int base = sh::stack().depth();
  sh::push(s);
  sh::stack().draw();
  for (int i = 0; i < ticks; i++) {
    sh::stack().tick();
    sh::stack().draw();
  }
  for (Key k : keys) {
    sh::stack().key(k, false);
    sh::stack().draw();  // a busy frame must be drawn before the screen's tick starts its job
    sh::stack().tick();
    sh::stack().draw();
  }
  for (int guard = 0; sh::stack().depth() > base && guard < 8; guard++) sh::stack().key(Key::Back, false);
  while (sh::stack().depth() > base) sh::pop();
  H::display_clear_calls();  // the host display HAL records every show() in a vector that only grows: a test recorder, not ours
}

// The screen must have real data to work on (not an empty state): `data` reads it while the screen is open.
static void expect_data(const char* what, const ui::Screen* s, int (*data)(), int at_least) {
  sh::push(s);
  sh::stack().draw();
  sh::stack().tick();
  sh::stack().draw();
  char m[96];
  snprintf(m, sizeof m, "%s: the fixtures must give it something to show", what);
  TEST_ASSERT_TRUE_MESSAGE(data() >= at_least, m);
  sh::pop();
}

static void expect_screen(const char* what, const ui::Screen* s, std::initializer_list<Key> keys, bool online = false) {
  expect_no_leak(what,
                 [&] {
                   if (online) net_pass_begin();
                   drive_screen(s, keys);
                   if (online) {
                     TEST_ASSERT_FALSE_MESSAGE(H::net_calls().empty(), "an online pass must make a request");
                     net_pass_end();
                   }
                 },
                 quick_cycles());
}

void test_apps_with_data() {
  seed_card();
  sh::home_refresh();
  expect_data("calendar", &apps::calendar::calendar_screen, [] { return apps::calendar::day_event_count(); }, 1);
  expect_data("clock", &apps::clock::shell_screens::clock_screen, [] { return fb_ink(); }, 500);
  expect_data("timer", &sh::timer_screen, [] { return fb_ink(); }, 500);
  expect_data("reminders", &sh::reminders_screen, [] { return sys::reminders::count(); }, 3);
  expect_data("focus", &sh::focus_screen, [] { return sys::focuslog::todo_count(); }, 3);
  expect_data("stats", &sh::stats_screen,
              [] {
                sys::readstats::Stats st;
                return sys::readstats::compute(NOW, timeutil::Tz(), &st) ? st.sessions : 0;
              },
              3);
  expect_data("weather", &sh::weather_screen,
              [] {
                static net::openmeteo::Weather w;
                return net::openmeteo::load_weather_file(net::openmeteo::kWeatherPath, w) ? 1 : 0;
              },
              1);
  expect_data("now reading", &sh::now_reading_screen,
              [] {
                apps::nowreading::Book b;
                return apps::nowreading::latest(&b) && !strcmp(b.title, "A Leak Check Story") ? 1 : 0;
              },
              1);
  expect_data("harbor", &sh::harbor_screen, [] { return sh::harbor().phase() == apps::Harbor::Phase::Waiting ? 1 : 0; }, 1);
  expect_screen("calendar", &apps::calendar::calendar_screen, {Key::Next, Key::Right, Key::Ok, Key::Next, Key::Back});
  expect_screen("clock", &apps::clock::shell_screens::clock_screen, {Key::Ok, Key::Back});
  expect_screen("timer", &sh::timer_screen, {Key::Ok, Key::Right, Key::Right, Key::Ok, Key::Back});
  expect_screen("reminders", &sh::reminders_screen, {Key::Next, Key::Ok, Key::Back, Key::Next, Key::Ok});
  expect_screen("focus", &sh::focus_screen, {Key::Next, Key::Next, Key::Ok, Key::Back, Key::Prev, Key::Ok});
  expect_screen("stats", &sh::stats_screen, {Key::Right, Key::Left});
  expect_screen("weather", &sh::weather_screen, {Key::Next, Key::Next, Key::Prev});
  expect_screen("files", &sh::files_screen, {Key::Next, Key::Ok, Key::Back});
  expect_screen("now reading", &sh::now_reading_screen, {Key::Ok, Key::Back});
  expect_data("connections", &sh::connections_screen, [] { return apps::connections::count(); }, 1);
  expect_data("files", &sh::files_screen, [] { return sh::files_count(); }, 1);
  expect_screen("connections", &sh::connections_screen, {Key::Next, Key::Ok, Key::Back});
  expect_screen("harbor", &sh::harbor_screen, {Key::Ok}, false);
}

// Settings > System > Update with a valid image and its checksum on the card: Ok on the card row reaches Confirm (version read,
// bank checked), a long Ok starts the work, the hash and the precheck run on the host ota HAL, and Back cancels before the first
// bank write (no write, no switch). The PSRAM chunk buffer is taken at Working and must come back.
void test_update() {
  seed_card();
  const Bytes img = build_image(1);
  put("/update/shipwright.bin", std::string(img.begin(), img.end()));
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, img.data(), img.size());
  uint8_t h[32];
  sha256_final(&c, h);
  char hex[65];
  for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
  put("/update/shipwright.bin.sha256", std::string(hex) + "  shipwright.bin\n");
  expect_no_leak("update (confirm, hash, precheck)",
                 [] {
                   const int base = sh::stack().depth();
                   sh::push(&sh::update_screen);
                   sh::stack().draw();
                   sh::stack().tick();
                   sh::stack().draw();
                   TEST_ASSERT_EQUAL(0, sh::update_state().selected());
                   press(Key::Ok);  // the card row
                   TEST_ASSERT_EQUAL_MESSAGE((int)apps::Update::Phase::Confirm, (int)sh::update_state().phase(), "the card image reaches Confirm");
                   press(Key::Ok, true);  // long press: the other bank is the fallback
                   TEST_ASSERT_EQUAL((int)apps::Update::Phase::Working, (int)sh::update_state().phase());
                   for (int i = 0; i < 6 && sh::update_state().stage() != apps::Update::Stage::Write; i++) {
                     sh::stack().tick();
                     sh::stack().draw();
                   }
                   TEST_ASSERT_EQUAL_MESSAGE((int)apps::Update::Stage::Write, (int)sh::update_state().stage(), "hash and precheck passed");
                   TEST_ASSERT_FALSE_MESSAGE(sh::update_state().past_point_of_no_return(), "no bank write yet");
                   press(Key::Back);  // cancel: back to the menu
                   TEST_ASSERT_EQUAL((int)apps::Update::Phase::Menu, (int)sh::update_state().phase());
                   press(Key::Back);  // the menu: leave
                   pop_to(base);
                 },
                 quick_cycles());
  // the other end of the same menu: no card file at all shows the error row text
  TEST_ASSERT_EQUAL(0, remove((g_tmp + "/sd/update/shipwright.bin.sha256").c_str()));
  expect_screen("update (no checksum)", &sh::update_screen, {Key::Ok, Key::Back});
}

void test_apps_with_net_data() {
  seed_card();
  sh::home_refresh();
  expect_data("news", &apps::news::news_screen, [] { return apps::news::count(); }, 3);
  expect_data("feeds", &apps::news::feeds_screen, [] { return apps::news::feed_count(); }, 2);
  expect_data("gmail", &apps::gmail::gmail_screen, [] { return apps::gmail::count(); }, 5);
  expect_data("drive", &apps::drive::drive_screen, [] { return apps::drive::count(); }, 5);
  expect_data("messages", &sh::messages_screen, [] { return apps::messages::thread_count(); }, 1);
  expect_data("pages", &sh::pages_screen, [] { return net::ntfy::count(); }, 4);
  expect_data("companion", &sh::companion_screen, [] { return apps::companion::count(); }, 2);
  expect_screen("news", &apps::news::news_screen, {Key::Next, Key::Next, Key::Prev});
  expect_screen("news (open)", &apps::news::news_screen, {Key::Next, Key::Ok, Key::Back, Key::Back});
  expect_screen("news (refresh)", &apps::news::news_screen, {Key::Prev, Key::Ok}, true);
  expect_screen("feeds", &apps::news::feeds_screen, {Key::Next, Key::Ok, Key::Back, Key::Back});
  expect_screen("gmail", &apps::gmail::gmail_screen, {Key::Next, Key::Ok, Key::Back, Key::Next});
  expect_screen("drive", &apps::drive::drive_screen, {Key::Next, Key::Ok, Key::Back});
  expect_screen("messages", &sh::messages_screen, {Key::Next, Key::Ok, Key::Next, Key::Back});
  expect_screen("pages", &sh::pages_screen, {Key::Next, Key::Next, Key::Ok, Key::Back});
  expect_screen("companion", &sh::companion_screen, {Key::Next, Key::Next, Key::Prev});
  expect_screen("weather (refresh)", &sh::weather_screen, {Key::Ok}, true);
}

// The Dictionary screen with two StarDict dictionaries under /dict: a lookup that is found (paged, Ok cycles to the next
// dictionary), an inflection, a word that is not there. The lookup runs in enter(), the buffers go in leave().
void test_dictionary() {
  copy_fixture("test/fixtures/dict/shipdict/shipdict.ifo", "/dict/shipdict/shipdict.ifo");
  copy_fixture("test/fixtures/dict/shipdict/shipdict.idx", "/dict/shipdict/shipdict.idx");
  copy_fixture("test/fixtures/dict/shipdict/shipdict.dict", "/dict/shipdict/shipdict.dict");
  copy_fixture("test/fixtures/dict/markup/markup.ifo", "/dict/markup/markup.ifo");
  copy_fixture("test/fixtures/dict/markup/markup.idx", "/dict/markup/markup.idx");
  copy_fixture("test/fixtures/dict/markup/markup.dict", "/dict/markup/markup.dict");
  TEST_ASSERT_TRUE(dic::lookup("ship"));
  sh::stack().draw();
  TEST_ASSERT_EQUAL_MESSAGE((int)dic::State::Found, (int)dic::state(), "the fixture dictionary must hold 'ship'");
  TEST_ASSERT_EQUAL(2, dic::dict_count());
  TEST_ASSERT_TRUE(strlen(dic::text()) > 0 && dic::pages() >= 1);
  pop_to(1);
  expect_no_leak("dictionary",
                 [] {
                   const int base = sh::stack().depth();
                   TEST_ASSERT_TRUE(dic::lookup("ship"));
                   sh::stack().draw();
                   press(Key::Next);
                   press(Key::Next);
                   press(Key::Prev);
                   press(Key::Ok);  // the next dictionary
                   press(Key::Ok);  // and back to the first (the choice is stored, so a pass ends where it began)
                   press(Key::Back);
                   TEST_ASSERT_EQUAL(base, sh::stack().depth());
                   TEST_ASSERT_TRUE(dic::lookup("Harbours,"));  // trimmed and de-inflected
                   sh::stack().draw();
                   pop_to(base);
                   TEST_ASSERT_TRUE(dic::lookup("zebra"));  // not found
                   sh::stack().draw();
                   pop_to(base);
                 },
                 quick_cycles());
}

// The highlights and notes screen and the chooser of the reader (the reader opens the book's store, then calls these).
void test_notes_screens() {
  const char* id = "0a1b2c3d";
  auto range = [](uint32_t a, uint32_t b, const char* t) {
    reader::select::Range r;
    r.valid = true;
    r.spine = 1;
    r.char_start = a;
    r.char_end = b;
    snprintf(r.text, sizeof r.text, "%s", t);
    return r;
  };
  TEST_ASSERT_TRUE(rn::open(id, "A Leak Check Story"));
  rn::add(range(100, 140, "The ship rode low in the water"), "", NOW);
  rn::add(range(300, 330, "Nobody aboard had expected"), "Why so empty?", NOW);
  rn::add(range(500, 540, "She had been built to carry timber"), "", NOW);
  TEST_ASSERT_EQUAL(3, rn::count());
  rn::close();
  expect_no_leak("notes (list, menu, export)",
                 [id] {
                   const int base = sh::stack().depth();
                   TEST_ASSERT_TRUE(rn::open(id, "A Leak Check Story"));
                   TEST_ASSERT_TRUE_MESSAGE(rn::count() >= 3, "the seeded highlights must load");
                   TEST_ASSERT_TRUE(an::show_list());
                   sh::stack().draw();
                   press(Key::Next);
                   press(Key::Ok);  // the menu on the second entry
                   TEST_ASSERT_EQUAL((int)an::Phase::Menu, (int)an::phase());
                   press(Key::Next);
                   press(Key::Next);
                   press(Key::Next);  // Export
                   press(Key::Ok);
                   TEST_ASSERT_EQUAL_STRING("Saved notes.md on the card", an::message());
                   press(Key::Back);
                   pop_to(base);
                   rn::close();
                 },
                 quick_cycles());
  expect_no_leak("notes (choose)",
                 [id, range] {
                   const int base = sh::stack().depth();
                   TEST_ASSERT_TRUE(rn::open(id, "A Leak Check Story"));
                   TEST_ASSERT_TRUE(an::choose(range(100, 140, "The ship rode low in the water")));
                   sh::stack().draw();
                   press(Key::Ok);  // Highlight (the same range: updated, not added)
                   TEST_ASSERT_EQUAL(base, sh::stack().depth());
                   TEST_ASSERT_TRUE(an::choose(range(700, 720, "A fresh passage")));
                   press(Key::Next);
                   press(Key::Ok);  // Add note: the keyboard
                   TEST_ASSERT_EQUAL((int)an::Phase::Edit, (int)an::phase());
                   press(Key::Back);  // back to the chooser
                   press(Key::Back);  // and out
                   pop_to(base);
                   TEST_ASSERT_EQUAL(3, rn::count());
                   rn::close();
                 },
                 quick_cycles());
}

// Every lock screen kind, drawn through lockscreen::draw (what sleep_now and a quiet wake call), with the caches filled.
static void lock_pass(sys::quietwake::Mode m) {
  namespace Q = sys::quietwake;
  Q::set_mode(m);
  apps::lockscreen::prepare_for_sleep();
  apps::lockscreen::draw({false}, NOW);
  apps::lockscreen::draw({true}, NOW + 60);  // the offline footer, one minute later (the Clock page's frame changes)
  if (Q::is_clock_like(m)) {
    apps::lockscreen::save_baseline();
    apps::lockscreen::render_baseline();
    apps::lockscreen::redraw_if_paused(NOW + 120);
    apps::lockscreen::clear_baseline();
  }
  H::display_clear_calls();
}

void test_lock_screens() {
  namespace Q = sys::quietwake;
  seed_card();
  hal::power::psram_free();
  for (int m = 0; m < Q::kModes; m++) {
    const Q::Mode mode = (Q::Mode)m;
    expect_no_leak(Q::mode_label(mode), [mode] { lock_pass(mode); }, quick_cycles());
    {
      char m[64];
      snprintf(m, sizeof m, "%s: the lock page drew nothing", Q::mode_label(mode));
      TEST_ASSERT_TRUE_MESSAGE(fb_ink() >= 500, m);
    }
    // the page must have done its real work: the Shloka page shapes Devanagari through HarfBuzz in PSRAM arenas
    if (mode == Q::Mode::Shloka) {
      const apps::lockscreen::ShlokaStats st = apps::lockscreen::shloka_stats();
      TEST_ASSERT_TRUE_MESSAGE(st.shapes > 0 && st.psram_peak > 0 && st.lines > 0, "the Shloka page shaped no text");
    }
  }
  Q::set_mode(Q::Mode::Ship);
}

// The real sleep sequence: boot, a Power press, sleep_now() draws the lock screen and ends in hal::power::deep_sleep(), whose host
// hook jumps back here. A pass is one whole boot-to-sleep. ponytail: the longjmp skips the destructors of sleep_now's own frames;
// they hold no owning objects, and the meters would show it if that changed.
static jmp_buf g_sleep_jmp;
static bool g_slept;
static void on_deep_sleep() {
  g_slept = true;
  longjmp(g_sleep_jmp, 1);
}
static void forget_shell() {
  sh::stack().push(&kRoot);  // Home frees its ship table when another screen covers it; sh::reset() only drops the pointer
  sh::reset();
}
static void boot_and_sleep() {
  forget_shell();
  H::input_clear();
  g_slept = false;
  H::power_set_deep_sleep_hook(on_deep_sleep);
  if (setjmp(g_sleep_jmp) == 0) {
    sh::boot();
    H::input_push(hal::input::Power, 8);
    H::input_push(0, 5);
    for (int i = 0; i < 900; i++) {
      sh::loop_once();
      hal::power::idle(10);
    }
  }
  H::power_set_deep_sleep_hook(nullptr);
  TEST_ASSERT_TRUE_MESSAGE(g_slept, "Power never slept");
  H::display_clear_calls();
}

// A pass is a whole boot-to-sleep (the device boots once per power-up; here the shell is forgotten between passes), so this
// covers the sleep screen of each mode through the code that really draws it, including Ship art, which has no public entry.
void test_sleep_sequence() {
  namespace Q = sys::quietwake;
  seed_card();
  const Q::Mode modes[] = {Q::Mode::Ship, Q::Mode::Clock, Q::Mode::Smart, Q::Mode::TimeWeather, Q::Mode::Thought, Q::Mode::Shloka};
  for (Q::Mode m : modes) {
    Q::set_mode(m);
    sys::settings::save();
    expect_no_leak(Q::mode_label(m), [] { boot_and_sleep(); }, 6);
  }
  Q::set_mode(Q::Mode::Ship);
}

// Quiet wake: the refresh of the live pages through the host net HAL (weather and news fixtures), then the frame.
void test_lock_refresh() {
  namespace Q = sys::quietwake;
  seed_card();
  TEST_ASSERT_EQUAL((int)sys::secrets::Result::Ok, (int)sys::secrets::wifi_save("HomeNet", "password1"));
  hal::net::Ap ap{};
  snprintf(ap.ssid, sizeof ap.ssid, "HomeNet");
  ap.rssi = -50;
  Q::set_quiet_hours(false);  // passes run at every hour of the day; the quiet window would skip the fetch
  const Q::Mode live[] = {Q::Mode::Weather, Q::Mode::News, Q::Mode::Smart, Q::Mode::TimeWeather};
  for (Q::Mode m : live) {
    expect_no_leak(Q::mode_label(m),
                   [&] {
                     static int k = 0;
                     const int64_t t = NOW + 7200LL * ++k;  // every pass is two hours later: the caches are due again
                     hal::clock::set(t);
                     H::net_set_aps({ap});
                     net_pass_begin();  // fixtures, Wi-Fi up and joined
                     Q::set_mode(m);
                     const Q::Result r = Q::refresh(m, t);
                     Q::record_wake(m, r, t);
                     apps::lockscreen::draw({r.live && r.offline}, t);
                     TEST_ASSERT_FALSE_MESSAGE(H::net_calls().empty(), "the quiet wake must have made a request");
                     sys::radio::force_all_off();
                     H::net_reset();
                     H::display_clear_calls();
                   },
                   quick_cycles());
  }
  Q::set_mode(Q::Mode::Ship);
}

// Diagnostics > Tilt test: the IMU is held while the page shows and sampled by the loop.
void test_tilt_page() {
  H::imu_set_present(true);
  H::imu_set_accel(0.1f, 0.0f, 0.99f);
  expect_no_leak("diagnostics > tilt",
                 [] {
                   const int base = sh::stack().depth();
                   sh::push(&sh::diagnostics_screen);
                   sh::stack().draw();
                   sh::stack().key(Key::Right, true);  // held: the next page
                   sh::stack().key(Key::Right, true);  // the Tilt test
                   for (int i = 0; i < 4; i++) {
                     hal::power::idle(40);
                     sys::tilt::service::tick();
                     sh::stack().tick();
                     sh::stack().draw();
                   }
                   sh::stack().key(Key::Left, true);
                   sh::stack().key(Key::Left, true);
                   sh::stack().key(Key::Back, false);
                   while (sh::stack().depth() > base) sh::pop();
                   H::display_clear_calls();
                 },
                 quick_cycles());
  TEST_ASSERT_FALSE_MESSAGE(sys::tilt::service::active(), "the IMU is released when the page is left");
  sys::tilt::service::reset_for_test();
}

// Home with the Frequent section: sys::usage records a launch (one card write), Home loads the table and ranks it.
void test_home_frequent() {
  put("/ships/aaa.lua", "-- @ship Alpha\n-- @api 1\n-- @version 1.0\nship.render = function() end\n");
  sh::home_refresh();
  for (int i = 0; i < 3; i++) {
    sys::usage::record_launch("Library");
    sys::usage::record_launch("Settings");
  }
  expect_no_leak("home (frequent)",
                 [] {
                   sys::usage::record_launch("Library");
                   sys::usage::Table t;
                   TEST_ASSERT_TRUE(sys::usage::load(t));
                   sys::usage::Ranked r[sys::usage::kMaxEntries];
                   TEST_ASSERT_TRUE(sys::usage::rank(t, sys::usage::today(), r, sys::usage::kMaxEntries) >= 2);
                   sh::home_refresh();
                   const int base = sh::stack().depth();
                   sh::push(&sh::home_screen);
                   sh::stack().draw();
                   sh::stack().key(Key::Next, false);
                   sh::stack().draw();
                   sh::pop();
                   TEST_ASSERT_EQUAL(base, sh::stack().depth());
                   H::display_clear_calls();
                 },
                 quick_cycles());
}

int main(int, char**) {
  UNITY_BEGIN();
  g_trace = getenv("LEAK_TRACE") != nullptr;
  const char* only = getenv("LEAK_ONLY");  // e.g. LEAK_ONLY=lua_ship to look at one group
  if (!only || strstr("meters_see_a_leak", only)) RUN_TEST(test_meters_see_a_leak);
  if (!only || strstr("system_screens", only)) RUN_TEST(test_system_screens);
  if (!only || strstr("reader", only)) RUN_TEST(test_reader);
  if (!only || strstr("browser", only)) RUN_TEST(test_browser);
  if (!only || strstr("lua_ship", only)) RUN_TEST(test_lua_ship);
  if (!only || strstr("apps_with_data", only)) RUN_TEST(test_apps_with_data);
  if (!only || strstr("apps_with_net_data", only)) RUN_TEST(test_apps_with_net_data);
  if (!only || strstr("update", only)) RUN_TEST(test_update);
  if (!only || strstr("dictionary", only)) RUN_TEST(test_dictionary);
  if (!only || strstr("notes_screens", only)) RUN_TEST(test_notes_screens);
  if (!only || strstr("lock_screens", only)) RUN_TEST(test_lock_screens);
  if (!only || strstr("lock_refresh", only)) RUN_TEST(test_lock_refresh);
  if (!only || strstr("sleep_sequence", only)) RUN_TEST(test_sleep_sequence);
  if (!only || strstr("tilt_page", only)) RUN_TEST(test_tilt_page);
  if (!only || strstr("home_frequent", only)) RUN_TEST(test_home_frequent);
  return UNITY_END();
}
