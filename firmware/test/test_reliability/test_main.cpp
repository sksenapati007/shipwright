// test_reliability (Phase 5.5b, task P3): factory reset, safe mode, crash reports, battery notices, charging screen,
// SD card states. Unit tests on sys/reset, sys/safemode, sys/crash, sys/cardcheck, then the shell through the host HAL.
// Goldens: test/golden/rel_*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/shell.h"
#include "lua/ship_screen.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/host/usb_host_hooks.h"
#include "hal/net.h"
#include "sys/otadata.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "sys/sleep.h"
#include "hal/host/reliability_hooks.h"
#include "input/keys.h"
#include "sys/cardcheck.h"
#include "sys/crash.h"
#include "sys/radio.h"
#include "sys/reset.h"
#include "sys/safemode.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

typedef std::vector<uint8_t> Bytes;
namespace apps::shell {
int home_ship_count();
int home_selected();
int home_position_of(const char* label);
int home_pin_count();
}
namespace H = hal::host;
namespace sh = apps::shell;
using apps::Flow;
using hal::display::Mode;

static std::string g_tmp;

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


static int step_n = 0;
static void step(int n = 1) {
  for (int i = 0; i < n; i++) {
    TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::loop_once());
    hal::power::idle(10);
  }
}
// A short press: held for 8 samples, released for 5 (the key arrives on release).
static void tap(uint8_t mask) {
  H::input_push(mask, 8);
  H::input_push(0, 5);
  step(14);
}

static void use_card(bool yes) {
  if (yes) {
    mkdir((g_tmp + "/sd").c_str(), 0755);
    H::fs_set_root((g_tmp + "/sd").c_str());
  } else {
    H::fs_set_root(nullptr);
  }
}

void setUp() {
  H::reset_all();
  H::reliability_reset();
  sys::safemode::reset();
  sys::reset::clear_request();
  sys::radio::reset();
  input::set_layout(input::Layout::Default);
  sys::settings::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/shell_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  H::ota_set_dir(g_tmp.c_str());
  sh::reset();
  sleepmgr::resume_clear();
  hal::clock::set(1794571200);  // 2026-11-13 12:00:00 UTC
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
  setup_banks(true);
  use_card(true);
}
void tearDown() {
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

static int shows() {
  int n = 0;
  for (auto& c : H::display_calls()) n += c.kind == H::DisplayCall::Show || c.kind == H::DisplayCall::ShowWindow;
  return n;
}

// ---- deep sleep capture ----
static jmp_buf g_jmp;
static bool g_slept = false, g_last_sleep = false, g_mounted = true, g_clean_before = false;
static void on_deep_sleep() {
  const auto& c = H::display_calls();
  g_slept = true;
  g_last_sleep = !c.empty() && c.back().kind == H::DisplayCall::Sleep;
  g_mounted = hal::fs::mounted();
  g_clean_before = false;
  for (size_t i = c.size(); i-- > 0;)
    if (c[i].kind == H::DisplayCall::Show) {
      g_clean_before = c[i].mode == Mode::Clean;
      break;
    }
  longjmp(g_jmp, 1);
}
// Steps the shell until it reaches deep_sleep or `max_steps` pass. True when it slept.
static bool run_until_sleep(int max_steps) {
  g_slept = false;
  H::power_set_deep_sleep_hook(on_deep_sleep);
  if (setjmp(g_jmp) == 0) {
    for (int i = 0; i < max_steps; i++) {
      sh::loop_once();
      hal::power::idle(10);
    }
  }
  H::power_set_deep_sleep_hook(nullptr);
  return g_slept;
}


static std::string sd(const char* rel) { return g_tmp + "/sd" + rel; }
static bool sd_has(const char* rel) {
  struct stat st;
  return stat(sd(rel).c_str(), &st) == 0;
}
static void sd_put(const char* rel, const std::string& text) {
  std::string full = sd(rel);
  for (size_t p = g_tmp.size() + 4; (p = full.find('/', p + 1)) != std::string::npos;) mkdir(full.substr(0, p).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(text.data(), 1, text.size(), f);
  fclose(f);
}
static std::string sd_get(const char* rel) {
  Bytes b;
  if (!read_file(sd(rel), b)) return "";
  return std::string(b.begin(), b.end());
}
static bool kv_has(const char* ns, const char* key) {
  char v[64];
  return hal::kv::get(ns, key, v, sizeof v);
}

static sys::crash::Summary fake_summary() {
  sys::crash::Summary s;
  memset(&s, 0, sizeof s);
  snprintf(s.reason, sizeof s.reason, "LoadProhibited");
  snprintf(s.task, sizeof s.task, "loopTask");
  s.pc = 0x4200abcd;
  s.cause = 28;
  s.vaddr = 0x4;
  s.depth = 3;
  s.bt[0] = 0x4200abcd;
  s.bt[1] = 0x42001234;
  s.bt[2] = 0x40376a5c;
  snprintf(s.elf_sha, sizeof s.elf_sha, "0123456789abcdef");
  return s;
}

// Lets the boot self-test pass (the shell restarts only after the image is confirmed).
static void confirm_image() {
  H::advance_ms(6000);
  step(3);
  TEST_ASSERT_EQUAL((int)apps::SelfTest::Passed, (int)sh::diag().self_test());
}

// Steps until the shell asks for a restart (or 30 passes). True when it did.
static bool run_until_restart() {
  for (int i = 0; i < 30; i++) {
    if (sh::loop_once() == Flow::Restart) return true;
    hal::power::idle(10);
  }
  return false;
}

// ======================= unit: safe mode chord and battery levels =======================
void test_chord_needs_left_and_right_without_back() {
  using namespace hal::input;
  TEST_ASSERT_TRUE(sys::safemode::chord(Left | Right));
  TEST_ASSERT_TRUE(sys::safemode::chord(Left | Right | Power));
  TEST_ASSERT_FALSE(sys::safemode::chord(Left));
  TEST_ASSERT_FALSE(sys::safemode::chord(Right | Ok));
  TEST_ASSERT_FALSE_MESSAGE(sys::safemode::chord(Left | Right | Back), "Back down means: boot the other bank");
  TEST_ASSERT_FALSE(sys::safemode::chord(0));
}

void test_battery_levels_and_hysteresis() {
  using sys::safemode::Level;
  TEST_ASSERT_EQUAL((int)Level::Normal, (int)sys::safemode::battery_level({true, 16, 3900, false}));
  TEST_ASSERT_EQUAL((int)Level::Low, (int)sys::safemode::battery_level({true, 15, 3700, false}));
  TEST_ASSERT_EQUAL((int)Level::Low, (int)sys::safemode::battery_level({true, 6, 3600, false}));
  TEST_ASSERT_EQUAL((int)Level::VeryLow, (int)sys::safemode::battery_level({true, 5, 3500, false}));
  TEST_ASSERT_EQUAL((int)Level::Normal, (int)sys::safemode::battery_level({true, 4, 3500, true}));  // charging
  TEST_ASSERT_EQUAL((int)Level::Normal, (int)sys::safemode::battery_level({false, 0, 0, false}));   // gauge silent
  TEST_ASSERT_TRUE(sys::safemode::very_low_next(false, {true, 5, 0, false}));
  TEST_ASSERT_FALSE(sys::safemode::very_low_next(false, {true, 6, 0, false}));
  TEST_ASSERT_TRUE_MESSAGE(sys::safemode::very_low_next(true, {true, 7, 0, false}), "stays on until 8 %");
  TEST_ASSERT_FALSE(sys::safemode::very_low_next(true, {true, 8, 0, false}));
  TEST_ASSERT_FALSE(sys::safemode::very_low_next(true, {true, 2, 0, true}));
  TEST_ASSERT_TRUE(sys::safemode::very_low_next(true, {false, 0, 0, false}));  // gauge silent: unchanged
  TEST_ASSERT_FALSE(sys::safemode::low_rearm({true, 19, 0, false}));
  TEST_ASSERT_TRUE(sys::safemode::low_rearm({true, 20, 0, false}));
  TEST_ASSERT_TRUE(sys::safemode::low_rearm({true, 3, 0, true}));
}

// ======================= unit: factory reset =======================
static void seed_reset_state() {
  sd_put("/data/settings.json", "{\"disp.fast\":1}");
  sd_put("/data/settings.json.tmp", "{}");
  sd_put("/books/a.epub", "BOOK");
  sd_put("/ships/mine.lua", "-- ship");
  sd_put("/data/books/abc/state.json", "{\"page\":3}");
  hal::fs::mount();
  sys::settings::load();
  sys::secrets::wifi_save("Home", "password1");
  hal::kv::set("sw_disp", "faults", "2");
  hal::kv::set("sw_disp", "exp_0_0", "900");
  hal::kv::set("sw", "boot_try", "0");
  hal::kv::set("sw", "shown_ver", "0.0.1");
  hal::kv::set("other_app", "keep", "me");
}

void test_reset_settings_keeps_wifi_books_and_other_namespaces() {
  seed_reset_state();
  TEST_ASSERT_EQUAL(1, (int)sys::settings::get_bool("disp.fast"));
  sys::reset::perform(sys::reset::Kind::Settings);
  TEST_ASSERT_FALSE(sd_has("/data/settings.json"));
  TEST_ASSERT_FALSE(sd_has("/data/settings.json.tmp"));
  TEST_ASSERT_FALSE(sys::settings::has("disp.fast"));  // memory is back to defaults too
  TEST_ASSERT_FALSE(kv_has("sw_disp", "faults"));
  TEST_ASSERT_FALSE(kv_has("sw_disp", "exp_0_0"));
  TEST_ASSERT_EQUAL(1, sys::secrets::wifi_count());
  TEST_ASSERT_TRUE(kv_has("sw", "boot_try"));  // the rollback counters are never reset (S5)
  TEST_ASSERT_TRUE(kv_has("sw", "shown_ver"));
  TEST_ASSERT_TRUE(kv_has("other_app", "keep"));
  TEST_ASSERT_TRUE(sd_has("/books/a.epub"));
  TEST_ASSERT_TRUE(sd_has("/ships/mine.lua"));
  TEST_ASSERT_TRUE(sd_has("/data/books/abc/state.json"));
  TEST_ASSERT_TRUE(sys::reset::restart_requested());
}

void test_erase_everything_also_forgets_wifi_and_accounts() {
  seed_reset_state();
  hal::kv::set("sw_sec", "acct.mail", "{\"token\":\"x\"}");
  sys::reset::perform(sys::reset::Kind::Everything);
  TEST_ASSERT_EQUAL(0, sys::secrets::wifi_count());
  TEST_ASSERT_FALSE(kv_has("sw_sec", "acct.mail"));
  TEST_ASSERT_FALSE(sd_has("/data/settings.json"));
  TEST_ASSERT_TRUE(kv_has("sw", "boot_try"));
  TEST_ASSERT_TRUE(kv_has("other_app", "keep"));
  TEST_ASSERT_TRUE(sd_has("/books/a.epub"));
  TEST_ASSERT_TRUE(sd_has("/ships/mine.lua"));
  TEST_ASSERT_TRUE(sys::reset::restart_requested());
}

void test_reset_without_card_still_clears_nvs() {
  seed_reset_state();
  hal::fs::unmount();
  sys::reset::perform(sys::reset::Kind::Everything);
  TEST_ASSERT_EQUAL(0, sys::secrets::wifi_count());
  TEST_ASSERT_TRUE(sd_has("/books/a.epub"));
}

// ======================= unit: crash reports =======================
void test_format_report_fields() {
  char out[600];
  const size_t n = sys::crash::format_report(fake_summary(), "9.9.9", "2026-11-13 12:00:00 UTC", out, sizeof out);
  TEST_ASSERT_EQUAL(strlen(out), n);
  TEST_ASSERT_NOT_NULL(strstr(out, "firmware: 9.9.9"));
  TEST_ASSERT_NOT_NULL(strstr(out, "reason: LoadProhibited"));
  TEST_ASSERT_NOT_NULL(strstr(out, "pc: 0x4200abcd"));
  TEST_ASSERT_NOT_NULL(strstr(out, "backtrace: 0x4200abcd 0x42001234 0x40376a5c"));
  TEST_ASSERT_NOT_NULL(strstr(out, "2026-11-13 12:00:00 UTC"));
  char small[40];
  sys::crash::format_report(fake_summary(), "9.9.9", "x", small, sizeof small);
  TEST_ASSERT_EQUAL(39, (int)strlen(small));  // truncated, still terminated
}

void test_crash_report_is_written_once_per_dump() {
  hal::fs::mount();
  H::crash_set(0x1111, fake_summary());
  char name[sys::crash::kNameCap];
  TEST_ASSERT_TRUE(sys::crash::report_if_new(name, sizeof name));
  TEST_ASSERT_EQUAL_STRING("20261113-120000.txt", name);
  const std::string text = sd_get("/data/crash/20261113-120000.txt");
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "LoadProhibited"));
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), SHIPWRIGHT_VERSION));
  TEST_ASSERT_FALSE_MESSAGE(sys::crash::report_if_new(), "same dump, second boot: no duplicate");
  TEST_ASSERT_TRUE(kv_has("sw", "crash_id"));
  hal::clock::set(1794571300);
  H::crash_set(0x2222, fake_summary());
  TEST_ASSERT_TRUE_MESSAGE(sys::crash::report_if_new(name, sizeof name), "a different dump is a new report");
  TEST_ASSERT_EQUAL_STRING("20261113-120140.txt", name);
  char names[8][sys::crash::kNameCap];
  TEST_ASSERT_EQUAL(2, sys::crash::list_reports(names, 8));
  TEST_ASSERT_EQUAL_STRING("20261113-120140.txt", names[0]);  // newest first
  TEST_ASSERT_EQUAL_STRING("20261113-120000.txt", names[1]);
}

void test_crash_report_waits_for_a_card_and_room() {
  H::crash_set(0x3333, fake_summary());
  use_card(false);
  hal::fs::unmount();
  TEST_ASSERT_FALSE(sys::crash::report_if_new());
  TEST_ASSERT_FALSE_MESSAGE(kv_has("sw", "crash_id"), "not remembered: it must be retried");
  use_card(true);
  hal::fs::mount();
  H::cardinfo_set_free(true, 1000);  // card full
  TEST_ASSERT_FALSE(sys::crash::report_if_new());
  TEST_ASSERT_FALSE(sd_has("/data/crash"));
  H::cardinfo_set_free(false, 0);
  TEST_ASSERT_TRUE(sys::crash::report_if_new());
}

void test_crash_without_summary_still_leaves_a_report_and_no_dump_no_report() {
  hal::fs::mount();
  TEST_ASSERT_FALSE(sys::crash::report_if_new());
  H::crash_set(0x4444, fake_summary());
  H::crash_set_summary_fails(true);
  char name[sys::crash::kNameCap];
  TEST_ASSERT_TRUE(sys::crash::report_if_new(name, sizeof name));
  const std::string text = sd_get((std::string("/data/crash/") + name).c_str());
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "summary unreadable"));
}

void test_crash_reports_are_pruned_and_names_validated() {
  hal::fs::mount();
  for (int i = 0; i < 24; i++) {
    hal::clock::set(1794571200 + i * 10);
    H::crash_set(0x5000 + i, fake_summary());
    TEST_ASSERT_TRUE(sys::crash::report_if_new());
  }
  char names[40][sys::crash::kNameCap];
  TEST_ASSERT_EQUAL(sys::crash::kKeep, sys::crash::list_reports(names, 40));
  char buf[64];
  TEST_ASSERT_FALSE(sys::crash::read_report("../settings.json", buf, sizeof buf));
  TEST_ASSERT_FALSE(sys::crash::read_report("x/y.txt", buf, sizeof buf));
  TEST_ASSERT_TRUE(sys::crash::read_report(names[0], buf, sizeof buf));
  char head[96];
  TEST_ASSERT_TRUE(sys::crash::report_headline(names[0], head, sizeof head));
  TEST_ASSERT_EQUAL_STRING("LoadProhibited  pc 0x4200abcd", head);
}

// ======================= unit: card states =======================
void test_card_states() {
  using namespace sys::cardcheck;
  use_card(false);
  hal::fs::unmount();
  TEST_ASSERT_EQUAL((int)State::NoCard, (int)state());
  H::cardinfo_set_presence(Presence::Present);
  TEST_ASSERT_EQUAL_MESSAGE((int)State::Unreadable, (int)state(), "card present but not mountable");
  H::cardinfo_set_presence(Presence::Unknown);
  use_card(true);
  hal::fs::mount();
  TEST_ASSERT_EQUAL((int)State::Ok, (int)state());
  H::cardinfo_set_free(true, kFullMargin - 1);
  TEST_ASSERT_EQUAL((int)State::Full, (int)state());
  TEST_ASSERT_FALSE(has_room(1));
  H::cardinfo_set_free(true, kFullMargin + 5000);
  TEST_ASSERT_TRUE(has_room(5000));
  TEST_ASSERT_FALSE(has_room(5001));
  H::cardinfo_set(false, 0, "unknown");  // capacity unknown: never claim Full
  H::cardinfo_set_free(true, 0);
  TEST_ASSERT_EQUAL((int)State::Ok, (int)state());
  TEST_ASSERT_NOT_NULL(strstr(title(State::NoCard), "No SD card"));
  TEST_ASSERT_NOT_NULL(strstr(title(State::Unreadable), "unreadable"));
  TEST_ASSERT_NOT_NULL(strstr(title(State::Full), "full"));
  TEST_ASSERT_TRUE(strlen(hint(State::Full)) > 20);
}

void test_card_rw_test_cleans_up() {
  const char* why = nullptr;
  hal::fs::unmount();
  TEST_ASSERT_FALSE(sys::cardcheck::rw_test(&why));
  TEST_ASSERT_EQUAL_STRING("No card mounted", why);
  hal::fs::mount();
  TEST_ASSERT_TRUE(sys::cardcheck::rw_test(&why));
  TEST_ASSERT_FALSE(sd_has("/data/.cardtest.tmp"));
}

// ======================= shell: helpers =======================
static void goto_settings_row(int row) {
  for (int i = 0, n = sh::home_position_of("Settings"); i < n; i++) tap(hal::input::Next);
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::settings_screen);
  for (int i = 0; i < row; i++) tap(hal::input::Next);
}
enum { kRowCard = 11, kRowCrash = 12, kRowSafe = 13, kRowReset = 14 };

// ======================= shell: Settings > Reset =======================
void test_settings_reset_flow_confirm_then_restart() {
  sd_put("/data/settings.json", "{\"disp.clean_every\":16}");
  sh::boot();
  step(3);
  confirm_image();
  sys::secrets::wifi_save("Home", "password1");
  hal::kv::set("sw_disp", "faults", "1");
  goto_settings_row(kRowReset);
  check_golden("rel_settings_reset_row");
  tap(hal::input::Ok);  // the Reset page
  check_golden("rel_reset_choose");
  tap(hal::input::Ok);  // "Reset settings": confirm dialog, Cancel is the default
  check_golden("rel_reset_confirm");
  tap(hal::input::Ok);  // Cancel
  TEST_ASSERT_TRUE(sd_has("/data/settings.json"));
  TEST_ASSERT_FALSE(sys::reset::restart_requested());
  tap(hal::input::Ok);  // open again, Back cancels too
  tap(hal::input::Back);
  TEST_ASSERT_TRUE(sd_has("/data/settings.json"));
  TEST_ASSERT_FALSE(sys::reset::restart_requested());
  tap(hal::input::Ok);
  tap(hal::input::Next);  // dialog: Reset
  H::input_push(hal::input::Ok, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE_MESSAGE(run_until_restart(), "the shell must ask for a restart after the reset");
  TEST_ASSERT_FALSE(sd_has("/data/settings.json"));
  TEST_ASSERT_FALSE(kv_has("sw_disp", "faults"));
  TEST_ASSERT_EQUAL_MESSAGE(1, sys::secrets::wifi_count(), "Reset settings keeps Wi-Fi");
  TEST_ASSERT_TRUE(sd_has("/ships/snake.lua"));
}

void test_settings_erase_everything_forgets_wifi() {
  sh::boot();
  step(3);
  confirm_image();
  sys::secrets::wifi_save("Home", "password1");
  goto_settings_row(kRowReset);
  tap(hal::input::Ok);
  tap(hal::input::Next);  // "Erase everything"
  tap(hal::input::Ok);
  check_golden("rel_erase_confirm");
  tap(hal::input::Next);
  H::input_push(hal::input::Ok, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_restart());
  TEST_ASSERT_EQUAL(0, sys::secrets::wifi_count());
  TEST_ASSERT_TRUE(sd_has("/ships/snake.lua"));
}

// ======================= shell: safe mode =======================
static void boot_with_chord() {
  H::input_push(hal::input::Left | hal::input::Right, 8);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  H::input_clear();  // the rest of the scripted hold: the user lets go after boot
}

void test_safe_mode_boot_disables_ships_radios_and_custom_display() {
  sd_put("/data/settings.json", "{\"disp.fast\":1,\"display.invert\":1,\"keys.layout\":\"left_handed\"}");
  sys::radio::wifi_acquire();
  boot_with_chord();
  TEST_ASSERT_TRUE(sys::safemode::active());
  TEST_ASSERT_TRUE(sys::safemode::radios_blocked());
  TEST_ASSERT_FALSE(sys::safemode::ships_enabled());
  TEST_ASSERT_FALSE(sys::radio::wifi_up());
  TEST_ASSERT_FALSE(sh::policy().config().fast);
  TEST_ASSERT_FALSE(sh::policy().config().invert);
  TEST_ASSERT_EQUAL((int)input::Layout::Default, (int)input::layout());
  TEST_ASSERT_FALSE_MESSAGE(sh::display_config().fast, "settings.json keeps its values, safe mode only overrides them");
  TEST_ASSERT_TRUE(sd_get("/data/settings.json").find("left_handed") != std::string::npos);
  step(3);
  TEST_ASSERT_TRUE_MESSAGE(sh::stack().top() == &sh::home_screen, "safe mode still reaches Home");
  check_golden("rel_safemode_home");
}

void test_normal_boot_is_not_safe_mode_and_back_wins_over_the_chord() {
  sd_put("/data/settings.json", "{\"disp.fast\":1}");
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  TEST_ASSERT_FALSE(sys::safemode::active());
  TEST_ASSERT_TRUE(sh::policy().config().fast);
  sh::reset();
  H::display_clear_calls();
  H::input_push(hal::input::Back | hal::input::Left | hal::input::Right, 100);
  TEST_ASSERT_EQUAL_MESSAGE((int)Flow::Restart, (int)sh::boot(), "Back held at boot still boots the other bank");
  TEST_ASSERT_FALSE(sys::safemode::active());
  TEST_ASSERT_EQUAL(0, shows());
}

void test_safe_mode_row_restarts_normally() {
  sd_put("/books/a.epub", "BOOK");
  boot_with_chord();
  confirm_image();
  goto_settings_row(kRowSafe);
  H::input_push(hal::input::Ok, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_restart());
  TEST_ASSERT_TRUE_MESSAGE(sd_has("/books/a.epub"), "nothing is erased by leaving safe mode");
}

void test_safe_mode_row_does_nothing_when_not_in_safe_mode() {
  sh::boot();
  step(3);
  goto_settings_row(kRowSafe);
  tap(hal::input::Ok);
  step(20);
  TEST_ASSERT_FALSE(sys::reset::restart_requested());
}

// ======================= shell: crash reports =======================
void test_boot_writes_the_crash_report_once_and_settings_lists_it() {
  H::crash_set(0x7777, fake_summary());
  sh::boot();
  step(3);
  TEST_ASSERT_TRUE(sd_has("/data/crash/20261113-120000.txt"));
  sh::reset();
  sh::boot();  // next boot: same dump, no second report
  step(3);
  char names[8][sys::crash::kNameCap];
  TEST_ASSERT_EQUAL(1, sys::crash::list_reports(names, 8));
  goto_settings_row(kRowCrash);
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() != &sh::settings_screen);
  check_golden("rel_crash_list");
  tap(hal::input::Ok);
  check_golden("rel_crash_detail");
  tap(hal::input::Back);
  tap(hal::input::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::settings_screen);
}

void test_crash_page_without_reports() {
  sh::boot();
  step(3);
  goto_settings_row(kRowCrash);
  tap(hal::input::Ok);
  check_golden("rel_crash_empty");
}

// ======================= shell: battery notices =======================
void test_battery_low_dialog_appears_once_and_ok_closes_it() {
  H::power_set_battery({true, 14, 3650, false});
  sh::boot();
  step(3);
  check_golden("rel_battery_low");
  const int before = shows();
  tap(hal::input::Next);  // the dialog is modal: the key goes to it, Home's selection does not move
  TEST_ASSERT_EQUAL(0, sh::home_selected());
  tap(hal::input::Ok);
  TEST_ASSERT_EQUAL(0, sh::home_selected());
  TEST_ASSERT_TRUE(shows() > before);
  H::advance_ms(10000);
  step(5);
  tap(hal::input::Next);  // no second dialog: Next moves the selection
  TEST_ASSERT_EQUAL(1, sh::home_selected());
  TEST_ASSERT_FALSE_MESSAGE(sys::safemode::radios_blocked(), "14 % only warns");
}

void test_battery_low_dialog_rearms_after_charging_up() {
  H::power_set_battery({true, 15, 3650, false});
  sh::boot();
  step(3);
  tap(hal::input::Ok);
  H::power_set_battery({true, 40, 3900, false});
  H::advance_ms(3000);
  step(3);
  H::power_set_battery({true, 12, 3650, false});
  H::advance_ms(3000);
  step(3);
  tap(hal::input::Next);  // swallowed by the second dialog
  TEST_ASSERT_EQUAL(0, sh::home_selected());
}

void test_no_dialog_while_charging() {
  H::power_set_battery({true, 10, 3650, true});
  sh::boot();
  step(3);
  tap(hal::input::Next);
  TEST_ASSERT_EQUAL(1, sh::home_selected());
}

void test_battery_very_low_forces_radios_off_and_shows_status_line() {
  H::power_set_battery({true, 50, 3900, false});
  sh::boot();
  step(3);
  TEST_ASSERT_EQUAL((int)sys::radio::Status::Ok, (int)sys::radio::wifi_acquire());
  TEST_ASSERT_TRUE(sys::radio::wifi_up());
  H::power_set_battery({true, 5, 3500, false});
  H::advance_ms(3000);
  step(3);
  TEST_ASSERT_TRUE(sys::safemode::very_low());
  TEST_ASSERT_TRUE(sys::safemode::radios_blocked());
  TEST_ASSERT_FALSE(sys::radio::wifi_up());
  tap(hal::input::Ok);  // closes the Battery low dialog
  check_golden("rel_battery_very_low");
  H::power_set_battery({true, 5, 3500, true});  // charging lifts it
  H::advance_ms(3000);
  step(3);
  TEST_ASSERT_FALSE(sys::safemode::radios_blocked());
}

void test_three_percent_still_sleeps_flat() {
  H::power_set_battery({true, 2, 3300, false});
  sh::boot();
  TEST_ASSERT_TRUE_MESSAGE(run_until_sleep(700), "the 3 % flat sleep stays");
}

// ======================= shell: charging sleep screen =======================
void test_sleep_screen_shows_bolt_and_percent_while_charging() {
  H::power_set_battery({true, 62, 4000, true});
  sh::boot();
  step(3);
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_sleep(700));
  check_golden("rel_sleep_charging");
}

void test_sleep_screen_says_charged_at_100() {
  H::power_set_battery({true, 100, 4200, false});
  H::power_set_usb_host(true);
  sh::boot();
  step(3);
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_sleep(700));
  check_golden("rel_sleep_charged");
}

void test_sleep_screen_unchanged_when_not_charging() {
  sh::boot();
  step(3);
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_sleep(700));
  check_golden("sleep");  // the shell test's golden: nothing new on the normal sleep screen
}

// ======================= shell: Check card =======================
void test_check_card_page_ok() {
  H::cardinfo_set(true, 30ull << 30, "FAT32");
  H::cardinfo_set_free(true, 12ull << 30);  // the host disk's real free space must not leak into the golden
  sh::boot();
  step(3);
  goto_settings_row(kRowCard);
  tap(hal::input::Ok);
  check_golden("rel_card_ok");
  TEST_ASSERT_FALSE(sd_has("/data/.cardtest.tmp"));
}

void test_check_card_page_no_card_unreadable_and_full() {
  use_card(false);
  sh::boot();
  step(3);
  goto_settings_row(kRowCard);
  tap(hal::input::Ok);
  check_golden("rel_card_none");
  H::cardinfo_set_presence(sys::cardcheck::Presence::Present);
  tap(hal::input::Ok);  // Ok on the page runs the check again
  check_golden("rel_card_unreadable");
  H::cardinfo_set_presence(sys::cardcheck::Presence::Unknown);
  use_card(true);
  H::cardinfo_set_free(true, 4096);
  tap(hal::input::Ok);
  check_golden("rel_card_full");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_chord_needs_left_and_right_without_back);
  RUN_TEST(test_battery_levels_and_hysteresis);
  RUN_TEST(test_reset_settings_keeps_wifi_books_and_other_namespaces);
  RUN_TEST(test_erase_everything_also_forgets_wifi_and_accounts);
  RUN_TEST(test_reset_without_card_still_clears_nvs);
  RUN_TEST(test_format_report_fields);
  RUN_TEST(test_crash_report_is_written_once_per_dump);
  RUN_TEST(test_crash_report_waits_for_a_card_and_room);
  RUN_TEST(test_crash_without_summary_still_leaves_a_report_and_no_dump_no_report);
  RUN_TEST(test_crash_reports_are_pruned_and_names_validated);
  RUN_TEST(test_card_states);
  RUN_TEST(test_card_rw_test_cleans_up);
  RUN_TEST(test_settings_reset_flow_confirm_then_restart);
  RUN_TEST(test_settings_erase_everything_forgets_wifi);
  RUN_TEST(test_safe_mode_boot_disables_ships_radios_and_custom_display);
  RUN_TEST(test_normal_boot_is_not_safe_mode_and_back_wins_over_the_chord);
  RUN_TEST(test_safe_mode_row_restarts_normally);
  RUN_TEST(test_safe_mode_row_does_nothing_when_not_in_safe_mode);
  RUN_TEST(test_boot_writes_the_crash_report_once_and_settings_lists_it);
  RUN_TEST(test_crash_page_without_reports);
  RUN_TEST(test_battery_low_dialog_appears_once_and_ok_closes_it);
  RUN_TEST(test_battery_low_dialog_rearms_after_charging_up);
  RUN_TEST(test_no_dialog_while_charging);
  RUN_TEST(test_battery_very_low_forces_radios_off_and_shows_status_line);
  RUN_TEST(test_three_percent_still_sleeps_flat);
  RUN_TEST(test_sleep_screen_shows_bolt_and_percent_while_charging);
  RUN_TEST(test_sleep_screen_says_charged_at_100);
  RUN_TEST(test_sleep_screen_unchanged_when_not_charging);
  RUN_TEST(test_check_card_page_ok);
  RUN_TEST(test_check_card_page_no_card_unreadable_and_full);
  return UNITY_END();
}
