// test_bringup (Phase 1, task 1F): the bring-up shell through the host HAL (the same code the simulator runs).
// Boot gives the golden diag.png; the key tester highlights each scripted key; "time refresh tiers" runs each tier;
// a simulated self-test failure shows the reason screen and requests the other bank.
// Goldens: test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/diagnostics.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/host/clock_hooks.h"
#include "hal/host/hooks.h"
#include "hal/fs.h"
#include "hal/input.h"
#include "hal/kv.h"
#include "hal/ota.h"
#include "hal/power.h"
#include "sys/bootcommit.h"
#include "sys/otadata.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

typedef std::vector<uint8_t> Bytes;
namespace H = hal::host;
using apps::Diagnostics;
using apps::Flow;
using apps::SelfTest;
using hal::display::Mode;

static std::string g_tmp;
static std::vector<std::string> g_log;
static Diagnostics* g_d = nullptr;

static void log_cb(const char* line) { g_log.push_back(line); }
static bool log_has(const char* needle) {
  for (auto& l : g_log)
    if (l.find(needle) != std::string::npos) return true;
  return false;
}
static int log_count(const char* needle) {
  int n = 0;
  for (auto& l : g_log) n += l.find(needle) != std::string::npos;
  return n;
}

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

static void step(int n = 1) {
  for (int i = 0; i < n; i++) {
    TEST_ASSERT_EQUAL((int)Flow::Run, (int)g_d->loop_once());
    hal::power::idle(10);
  }
}

void setUp() {
  H::reset_all();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/bringup_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  H::ota_set_dir(g_tmp.c_str());
  g_log.clear();
  g_d = new Diagnostics();
  g_d->set_log(log_cb);
  // A fixed board state so the screen is reproducible.
  hal::clock::set(1794571200);  // 2026-11-13 12:00:00 UTC
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
  setup_banks(true);
}
void tearDown() {
  delete g_d;
  g_d = nullptr;
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---- goldens ----
static Bytes encode_screen() {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes out(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, out.data(), out.size());
  TEST_ASSERT_TRUE(n > 0);
  out.resize(n);
  return out;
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
  Bytes now = encode_screen();
  std::string path = std::string("test/golden/") + name + ".png";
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

static int shows() {
  int n = 0;
  for (auto& c : H::display_calls()) n += c.kind == H::DisplayCall::Show || c.kind == H::DisplayCall::ShowWindow;
  return n;
}

// ---- boot ----
void test_boot_gives_golden_diag() {
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)g_d->boot());
  TEST_ASSERT_EQUAL((int)SelfTest::Pending, (int)g_d->self_test());
  // First boot of this version: begin, then one Deep refresh.
  TEST_ASSERT_EQUAL(1, (int)shows());
  TEST_ASSERT_EQUAL((int)Mode::Deep, (int)H::display_calls().back().mode);
  // The serial log has one line per self-test probe.
  TEST_ASSERT_TRUE(log_has("selftest probe panel: ok"));
  TEST_ASSERT_TRUE(log_has("selftest probe refresh: ok"));
  TEST_ASSERT_TRUE(log_has("selftest probe rtc: ok"));
  TEST_ASSERT_TRUE(log_has("selftest probe gauge: ok"));
  TEST_ASSERT_TRUE(log_has("selftest probe keys: pending"));
  TEST_ASSERT_TRUE(log_has("selftest probe heap: "));
  TEST_ASSERT_TRUE(log_has("selftest probe psram: "));
  TEST_ASSERT_EQUAL(7, log_count("selftest probe "));
  check_golden("diag");
}

void test_second_boot_is_clean_not_deep() {
  g_d->boot();
  H::display_clear_calls();
  Diagnostics d2;
  d2.boot();
  TEST_ASSERT_EQUAL((int)Mode::Clean, (int)H::display_calls().back().mode);
}

void test_selftest_passes_after_key_window_and_confirms() {
  g_d->boot();
  hal::kv::set("sw", "boot_try", "2");
  step(400);
  TEST_ASSERT_EQUAL((int)SelfTest::Pending, (int)g_d->self_test());
  TEST_ASSERT_FALSE(H::ota_marked_valid());
  step(150);
  TEST_ASSERT_EQUAL((int)SelfTest::Passed, (int)g_d->self_test());
  TEST_ASSERT_TRUE(H::ota_marked_valid());
  char v[8];
  TEST_ASSERT_TRUE(hal::kv::get("sw", "boot_try", v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("0", v);
  TEST_ASSERT_TRUE(log_has("selftest result: PASS"));
}

void test_back_held_at_boot_selects_other_bank_without_drawing() {
  H::input_push(hal::input::Back, 1);
  TEST_ASSERT_EQUAL((int)Flow::Restart, (int)g_d->boot());
  TEST_ASSERT_EQUAL(0, (int)H::display_calls().size());
  uint8_t s[2][32];
  TEST_ASSERT_TRUE(hal::ota::otadata_read(s));
  TEST_ASSERT_EQUAL(0, sys::otadata::current(s).bank);
}

// ---- key tester ----
static std::vector<uint8_t> snapshot() { return std::vector<uint8_t>(hal::display::fb(), hal::display::fb() + 48000); }

void test_key_tester_highlights_each_key() {
  g_d->boot();
  step(3);
  const uint8_t bits[7] = {hal::input::Back, hal::input::Ok,   hal::input::Left, hal::input::Right,
                           hal::input::Prev, hal::input::Next, hal::input::Power};
  std::vector<std::vector<bool>> diffs;
  for (int k = 0; k < 7; k++) {
    const std::vector<uint8_t> idle = snapshot();  // settled screen before this key goes down
    H::input_push(bits[k], 4);
    step(4);
    const std::vector<uint8_t> s = snapshot();
    std::vector<bool> d(48000);
    int n = 0;
    for (int i = 0; i < 48000; i++) {
      // Only the key tester block (logical y >= 340): the clock row above it ticks on its own.
      d[i] = (i % 100) >= 43 && s[i] != idle[i];
    }
    step(40);  // release, deliver the short press, let the screen settle
    // The box: what the press changed and the release changed back. The "Last:" label is not part of it (an arrow
    // key updates it on key-down, the other keys on release).
    const std::vector<uint8_t> after = snapshot();
    for (int i = 0; i < 48000; i++) {
      d[i] = d[i] && s[i] != after[i];
      n += d[i];
    }
    TEST_ASSERT_TRUE_MESSAGE(n > 200, "pressed key box must change");
    diffs.push_back(d);
  }
  // The highlighted regions of different keys do not overlap.
  for (int a = 0; a < 7; a++)
    for (int b = a + 1; b < 7; b++)
      for (int i = 0; i < 48000; i++)
        if (diffs[a][i] && diffs[b][i]) {
          char m[64];
          snprintf(m, sizeof m, "key boxes %d and %d overlap at byte %d", a, b, i);
          TEST_FAIL_MESSAGE(m);
        }
  TEST_ASSERT_TRUE(log_has("key: Back"));
  TEST_ASSERT_TRUE(log_has("key: Power"));
}

void test_key_golden_ok_pressed() {
  g_d->boot();
  H::input_push(hal::input::Ok, 8);
  step(8);
  check_golden("diag_ok_pressed");
}

void test_short_press_shows_last_key() {
  g_d->boot();
  H::input_push(hal::input::Right, 6);
  step(40);
  TEST_ASSERT_TRUE(log_has("key: Right"));
  TEST_ASSERT_FALSE(log_has("key: Right held"));
}

// ---- hold Power: S6 / 2.6 sleep sequence ----
static jmp_buf g_ds_jmp;
static int g_ds_calls_seen = -1;
static bool g_ds_last_sleep = false, g_ds_asleep = false, g_ds_mounted = true;
static void on_deep_sleep() {
  const auto& c = H::display_calls();
  g_ds_calls_seen = (int)c.size();
  g_ds_last_sleep = !c.empty() && c.back().kind == H::DisplayCall::Sleep;
  g_ds_asleep = H::display_is_asleep();
  g_ds_mounted = hal::fs::mounted();
  longjmp(g_ds_jmp, 1);
}
void test_hold_power_sleeps_panel_and_unmounts_sd_before_deep_sleep() {
  mkdir((g_tmp + "/sd").c_str(), 0755);
  H::fs_set_root((g_tmp + "/sd").c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  g_d->boot();
  H::input_push(hal::input::Power, 90);  // 900 ms: crosses the hold
  H::power_set_deep_sleep_hook(on_deep_sleep);
  if (setjmp(g_ds_jmp) == 0) {
    step(95);
    H::power_set_deep_sleep_hook(nullptr);
    TEST_FAIL_MESSAGE("hold Power never reached deep_sleep");
  }
  H::power_set_deep_sleep_hook(nullptr);
  TEST_ASSERT_TRUE_MESSAGE(g_ds_calls_seen > 0, "deep_sleep reached");
  TEST_ASSERT_TRUE_MESSAGE(g_ds_last_sleep, "display sleep must be the last panel call before deep_sleep");
  TEST_ASSERT_TRUE(g_ds_asleep);
  TEST_ASSERT_FALSE_MESSAGE(g_ds_mounted, "SD must be unmounted before deep_sleep");
}

// ---- refresh tiers ----
void test_hold_ok_times_each_tier() {
  g_d->boot();
  H::display_clear_calls();
  H::input_push(hal::input::Ok, 90);  // 900 ms: crosses the 600 ms hold
  step(95);
  TEST_ASSERT_TRUE(g_d->tiers_run());
  TEST_ASSERT_EQUAL_UINT32(3500, g_d->tier_busy_ms(0));
  TEST_ASSERT_EQUAL_UINT32(1500, g_d->tier_busy_ms(1));
  TEST_ASSERT_EQUAL_UINT32(600, g_d->tier_busy_ms(2));
  TEST_ASSERT_EQUAL_UINT32(300, g_d->tier_busy_ms(3));
  TEST_ASSERT_TRUE(log_has("tiers: Deep 3500 ms"));
  TEST_ASSERT_TRUE(log_has("tiers: Fast 300 ms"));
  // Deep, Clean, FastSafe, then Fast (windowed or not), in that order, among the calls.
  std::vector<int> modes;
  bool seen_deep = false;
  for (auto& c : H::display_calls()) {
    if (c.kind == H::DisplayCall::Show && c.mode == Mode::Deep) seen_deep = true;
    if (seen_deep && (c.kind == H::DisplayCall::Show || c.kind == H::DisplayCall::ShowWindow)) modes.push_back((int)c.mode);
  }
  TEST_ASSERT_TRUE(modes.size() >= 4);
  TEST_ASSERT_EQUAL((int)Mode::Deep, modes[0]);
  TEST_ASSERT_EQUAL((int)Mode::Clean, modes[1]);
  TEST_ASSERT_EQUAL((int)Mode::FastSafe, modes[2]);
  TEST_ASSERT_EQUAL((int)Mode::Fast, modes[3]);
  step(5);
  check_golden("diag_tiers");
}

// ---- self-test failure ----
void test_failed_selftest_shows_reason_and_requests_other_bank() {
  H::clock_set_rtc_present(false);
  TEST_ASSERT_EQUAL((int)Flow::Restart, (int)g_d->boot());
  TEST_ASSERT_EQUAL((int)SelfTest::Failed, (int)g_d->self_test());
  TEST_ASSERT_EQUAL_STRING("RTC not answering", g_d->verdict().text);
  // The reason screen was refreshed before the restart request.
  TEST_ASSERT_TRUE(shows() >= 2);
  char v[48];
  TEST_ASSERT_TRUE(hal::kv::get("sw", "last_fail", v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("RTC not answering", v);
  uint8_t s[2][32];
  TEST_ASSERT_TRUE(hal::ota::otadata_read(s));
  TEST_ASSERT_EQUAL(0, sys::otadata::current(s).bank);  // app0, the other firmware, is selected again
  TEST_ASSERT_TRUE(log_has("selftest result: FAIL"));
  TEST_ASSERT_TRUE(log_has("selftest: other bank selected"));
  check_golden("diag_fail");
}

void test_failed_selftest_without_other_bank_stays() {
  setup_banks(false);
  H::clock_set_rtc_present(false);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)g_d->boot());
  TEST_ASSERT_EQUAL((int)SelfTest::Failed, (int)g_d->self_test());
  TEST_ASSERT_TRUE(log_has("no valid other bank"));
  uint8_t s[2][32];
  TEST_ASSERT_TRUE(hal::ota::otadata_read(s));
  TEST_ASSERT_EQUAL(1, sys::otadata::current(s).bank);  // unchanged
}

void test_stuck_key_fails_selftest() {
  g_d->boot();
  H::input_push(hal::input::Ok, 700);  // held longer than the 5 s window
  Flow f = Flow::Run;
  for (int i = 0; i < 600 && f == Flow::Run; i++) {
    f = g_d->loop_once();
    hal::power::idle(10);
  }
  TEST_ASSERT_EQUAL((int)Flow::Restart, (int)f);
  TEST_ASSERT_EQUAL((int)SelfTest::Failed, (int)g_d->self_test());
  TEST_ASSERT_EQUAL_STRING("key stuck", g_d->verdict().text);
}

void test_low_heap_fails_selftest() {
  H::power_set_heap(10 * 1024, 8 * 1024);
  TEST_ASSERT_EQUAL((int)Flow::Restart, (int)g_d->boot());
  TEST_ASSERT_EQUAL_STRING("internal heap low", g_d->verdict().text);
}

void test_rtc_time_lost_is_clock_not_set_not_a_selftest_failure() {
  // The BM8563 ACKs but its VL flag is set (battery backup lost): rtc_ok() is false, rtc_present() true.
  H::clock_set_rtc_ok(false);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)g_d->boot());
  TEST_ASSERT_NOT_EQUAL((int)SelfTest::Failed, (int)g_d->self_test());
  TEST_ASSERT_TRUE(log_has("selftest probe rtc: ok"));
  step(550);
  TEST_ASSERT_EQUAL((int)SelfTest::Passed, (int)g_d->self_test());
  TEST_ASSERT_TRUE(H::ota_marked_valid());
}

void test_single_latched_display_fault_does_not_fail_the_selftest() {
  H::display_set_fault_latched(true);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)g_d->boot());
  TEST_ASSERT_NOT_EQUAL((int)SelfTest::Failed, (int)g_d->self_test());
  TEST_ASSERT_TRUE(log_has("selftest probe refresh: ok"));
  TEST_ASSERT_TRUE(log_has("latched fault from the previous boot ignored"));
  step(550);
  TEST_ASSERT_EQUAL((int)SelfTest::Passed, (int)g_d->self_test());
}

void test_repeated_latched_display_faults_fail_the_selftest() {
  hal::kv::set("sw_disp", "faults", "2");  // two earlier boots latched a fault; this is the third in a row
  H::display_set_fault_latched(true);
  TEST_ASSERT_EQUAL((int)Flow::Restart, (int)g_d->boot());
  TEST_ASSERT_EQUAL((int)SelfTest::Failed, (int)g_d->self_test());
  TEST_ASSERT_EQUAL_STRING("first refresh failed", g_d->verdict().text);
}

void test_boot_try_write_failure_is_logged() {
  while (hal::kv::free_entries() > 0) {  // fill NVS: the new sw.boot_try key cannot be stored
    char k[16];
    snprintf(k, sizeof k, "f%d", hal::kv::free_entries());
    hal::kv::set("fill", k, "1");
  }
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)g_d->boot());
  TEST_ASSERT_TRUE(sys::bootcommit::boot_try_write_failed());
  TEST_ASSERT_TRUE(log_has("sw.boot_try write FAILED"));
}

void test_sd_absent_does_not_fail() {
  H::fs_set_root(nullptr);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)g_d->boot());
  TEST_ASSERT_NOT_EQUAL((int)SelfTest::Failed, (int)g_d->self_test());
}

// ---- gfx ----
void test_to_logical_rotates_portrait_pixel() {
  uint8_t fb[48000];
  memset(fb, 0xFF, sizeof fb);
  gfx::Target t(fb);
  t.fill(5, 7, 1, 1, gfx::Ink::Black);
  static uint8_t lg[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(fb, lg);
  int ink = 0;
  for (int i = 0; i < gfx::LOGICAL_STRIDE * gfx::H; i++)
    for (int b = 0; b < 8; b++) ink += !((lg[i] >> b) & 1);
  TEST_ASSERT_EQUAL(1, ink);
  TEST_ASSERT_EQUAL_HEX8(0xFF & ~(0x80 >> 5), lg[7 * gfx::LOGICAL_STRIDE + 0]);
}

void test_png_structure() {
  uint8_t rows[8 * 2];
  memset(rows, 0xAA, sizeof rows);
  uint8_t out[512];
  size_t n = gfx::png_encode(rows, 16, 8, 2, out, sizeof out);
  TEST_ASSERT_TRUE(n > 50);
  static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(sig, out, 8);
  TEST_ASSERT_EQUAL_MEMORY("IHDR", out + 12, 4);
  TEST_ASSERT_EQUAL_HEX8(16, out[19]);  // width low byte
  TEST_ASSERT_EQUAL_HEX8(8, out[23]);   // height low byte
  TEST_ASSERT_EQUAL_HEX8(1, out[24]);   // bit depth
  TEST_ASSERT_EQUAL_MEMORY("IEND", out + n - 8, 4);
  TEST_ASSERT_EQUAL(0, (int)gfx::png_encode(rows, 16, 8, 2, out, 20));  // too small
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_boot_gives_golden_diag);
  RUN_TEST(test_second_boot_is_clean_not_deep);
  RUN_TEST(test_selftest_passes_after_key_window_and_confirms);
  RUN_TEST(test_back_held_at_boot_selects_other_bank_without_drawing);
  RUN_TEST(test_key_tester_highlights_each_key);
  RUN_TEST(test_key_golden_ok_pressed);
  RUN_TEST(test_short_press_shows_last_key);
  RUN_TEST(test_hold_ok_times_each_tier);
  RUN_TEST(test_hold_power_sleeps_panel_and_unmounts_sd_before_deep_sleep);
  RUN_TEST(test_failed_selftest_shows_reason_and_requests_other_bank);
  RUN_TEST(test_failed_selftest_without_other_bank_stays);
  RUN_TEST(test_stuck_key_fails_selftest);
  RUN_TEST(test_low_heap_fails_selftest);
  RUN_TEST(test_rtc_time_lost_is_clock_not_set_not_a_selftest_failure);
  RUN_TEST(test_single_latched_display_fault_does_not_fail_the_selftest);
  RUN_TEST(test_repeated_latched_display_faults_fail_the_selftest);
  RUN_TEST(test_boot_try_write_failure_is_logged);
  RUN_TEST(test_sd_absent_does_not_fail);
  RUN_TEST(test_to_logical_rotates_portrait_pixel);
  RUN_TEST(test_png_structure);
  return UNITY_END();
}
