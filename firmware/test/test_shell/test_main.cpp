// test_shell (Phase 2, task 2E): the shell through the host HAL, the same loop main.cpp runs on the device.
// Boot gives home.png (home_nocard.png without a card); navigation reaches Settings (settings.png); the idle timeout and
// a short Power press draw the sleep screen (sleep.png) and run the full 2.6 sleep sequence; calibration "Sharp? no"
// keeps disp.fast=0. Goldens: test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1.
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
#include "sys/radio.h"
#include "sys/otadata.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "sys/sleep.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

typedef std::vector<uint8_t> Bytes;
namespace apps::shell {
int home_ship_count();
int home_selected();
int home_pin_count();
int home_builtin_count();
int home_position_of(const char* label);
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
  sys::settings::reset();
  sys::radio::reset();  // Wi-Fi now stays on while the screen is on: a link from the last test must not carry over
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

// ---- boot and navigation ----
void test_boot_gives_home_golden() {
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  TEST_ASSERT_EQUAL(1, shows());
  TEST_ASSERT_EQUAL((int)Mode::Deep, (int)H::display_calls().back().mode);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  check_golden("home");
}

static bool card_has(const char* rel) {
  struct stat st;
  return stat((g_tmp + "/sd" + rel).c_str(), &st) == 0;
}

void test_boot_installs_builtin_ships_and_home_lists_them() {
  TEST_ASSERT_FALSE(card_has("/ships/snake.lua"));
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());  // Home is entered before dg().boot() mounts the card
  TEST_ASSERT_TRUE_MESSAGE(card_has("/ships/snake.lua"), "built-in ships are written at boot");
  TEST_ASSERT_TRUE(card_has("/ships/blackjack.lua"));
  TEST_ASSERT_TRUE_MESSAGE(sh::home_ship_count() >= 2, "Home lists the ships after the mount");
}

void test_sleep_while_a_ship_runs_docks_it_so_it_can_save() {
  sh::boot();
  step(3);
  const std::string dir = g_tmp + "/sd/ships";
  mkdir(dir.c_str(), 0755);
  const std::string src =
      "-- @ship Saver\n-- @api 1\nfunction ship.render(ui) ui.heading('x') end\n"
      "function ship.dock() ship.save({docked = true}) end\n";
  FILE* f = fopen((dir + "/saver.lua").c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(src.data(), 1, src.size(), f);
  fclose(f);
  lua::ship_screen::set_ship("/ships/saver.lua");
  sh::push(&lua::ship_screen::screen);
  step(3);
  TEST_ASSERT_TRUE(lua::ship_screen::active());
  TEST_ASSERT_FALSE(card_has("/data/ships/saver/state.json"));
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE_MESSAGE(run_until_sleep(700), "Power never slept");
  TEST_ASSERT_TRUE_MESSAGE(card_has("/data/ships/saver/state.json"), "sleep must dock the running ship");
}

// Presses Next until the selection is on the named Home row (display order, from the top).
static void next_to(const char* label) {
  const int n = sh::home_position_of(label);
  TEST_ASSERT_TRUE_MESSAGE(n >= 0, label);
  for (int i = 0; i < n; i++) tap(hal::input::Next);
}

void test_missing_card_gives_home_nocard() {
  use_card(false);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  TEST_ASSERT_FALSE(sh::has_card());
  check_golden("home_nocard");
  step(3);
  next_to("Settings");  // the list still works without a card
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::settings_screen);
}

static void open_settings() {
  next_to("Settings");
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::settings_screen);
}

// Keys pressed while the panel refreshed (hal/input_queue.h): the samples are fed to the key logic in order, so two
// Next presses made during one refresh move the selection twice, with one redraw. The timing log names both keys.
static std::vector<std::string> g_ui_log;
static void ui_log(const char* l) { g_ui_log.push_back(l); }

void test_keys_pressed_during_a_refresh_are_kept() {
  sh::boot();
  step(3);
  sh::set_log(ui_log);
  g_ui_log.clear();
  TEST_ASSERT_EQUAL(0, sh::home_selected());
  const uint32_t t0 = hal::clock::millis();
  hal::power::idle(400);  // the time the "refresh" took
  uint32_t t = t0;
  for (int k = 0; k < 2; k++) {  // two Next presses, 60 ms down, 60 ms up
    for (int i = 0; i < 6; i++) H::input_sample_push(hal::input::Next, t += 10);
    for (int i = 0; i < 6; i++) H::input_sample_push(0, t += 10);
  }
  const size_t shows0 = H::display_calls().size();
  step(1);
  TEST_ASSERT_EQUAL(2, sh::home_selected());
  TEST_ASSERT_EQUAL(1, (int)(H::display_calls().size() - shows0));  // one redraw for both presses
  bool logged = false;
  for (const auto& l : g_ui_log)
    if (l.find("ui: keys 2, key->shown") != std::string::npos) logged = true;
  TEST_ASSERT_TRUE_MESSAGE(logged, "timing log line for the redraw");
  sh::set_log(nullptr);
}

void test_navigation_to_settings_and_back() {
  sh::boot();
  step(3);
  const int before = shows();
  open_settings();
  TEST_ASSERT_TRUE(shows() > before);
  TEST_ASSERT_EQUAL((int)Mode::FastSafe, (int)H::display_calls().back().mode);  // a screen change: whole-panel Fast (FastSafe); the policy cleans every N
  check_golden("settings");
  tap(hal::input::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  // Back on Home does nothing.
  tap(hal::input::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_library_without_card_does_nothing() {
  use_card(false);
  sh::boot();
  step(3);
  tap(hal::input::Ok);  // Library needs the card
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_home_lists_builtins_then_ships_and_right_pins() {
  sh::boot();
  step(3);
  TEST_ASSERT_TRUE(sh::home_ship_count() >= 2);
  TEST_ASSERT_EQUAL(0, sh::home_selected());
  TEST_ASSERT_EQUAL(0, sh::home_pin_count());
  next_to("Weather");
  const int weather_pos = sh::home_selected();
  TEST_ASSERT_TRUE(weather_pos > 3);
  tap(hal::input::Right);  // pin: it moves to the top and the selection follows
  TEST_ASSERT_EQUAL(1, sh::home_pin_count());
  TEST_ASSERT_EQUAL(0, sh::home_selected());
  char pins[64];
  sys::settings::get_str("home.pins", pins, sizeof pins);
  TEST_ASSERT_EQUAL_STRING("Weather", pins);
  // Pin a ship too: it goes below Weather in pin order.
  for (int i = 0; i < sh::home_builtin_count(); i++) tap(hal::input::Next);  // the other built-ins, then the first ship
  tap(hal::input::Right);
  TEST_ASSERT_EQUAL(2, sh::home_pin_count());
  TEST_ASSERT_EQUAL(1, sh::home_selected());
  tap(hal::input::Prev);  // scroll back up so both pinned rows (Weather, then the ship) are on the panel
  TEST_ASSERT_EQUAL(0, sh::home_selected());
  check_golden("home_pinned");
  tap(hal::input::Next);  // the ship is selected again for the rest of the test
  TEST_ASSERT_EQUAL(1, sh::home_selected());
  // The pins are on the card.
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  sys::settings::get_str("home.pins", pins, sizeof pins);
  TEST_ASSERT_NOT_NULL(strstr(pins, "Weather|"));
  // Unpin the ship (selected): back to one pin; Ok on Weather still opens it.
  tap(hal::input::Right);
  TEST_ASSERT_EQUAL(1, sh::home_pin_count());
  TEST_ASSERT_EQUAL(sh::home_builtin_count(), sh::home_selected());
  for (int i = 0; i < sh::home_builtin_count(); i++) tap(hal::input::Prev);
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::weather_screen);
}

void test_pins_are_capped_at_eight() {
  sh::boot();
  step(3);
  const std::string dir = g_tmp + "/sd/ships";
  mkdir(dir.c_str(), 0755);
  for (int i = 0; i < 6; i++) {  // enough entries (4 built-ins + ships) to pin more than eight
    const std::string src = "-- @ship Extra" + std::to_string(i) + "\n-- @api 1\nfunction ship.render(ui) end\n";
    FILE* f = fopen((dir + "/extra" + std::to_string(i) + ".lua").c_str(), "wb");
    TEST_ASSERT_NOT_NULL(f);
    fwrite(src.data(), 1, src.size(), f);
    fclose(f);
  }
  sh::home_refresh();
  step(3);
  for (int i = 0; i < 12; i++) {
    tap(hal::input::Right);  // pin the selected entry (it moves up, the selection follows)
    tap(hal::input::Next);   // the next unpinned entry
  }
  TEST_ASSERT_TRUE(sh::home_pin_count() <= 8);
  TEST_ASSERT_EQUAL(8, sh::home_pin_count());
}

void test_settings_reader_keys_default_and_cycle() {
  sh::boot();
  step(3);
  char v[16];
  sys::settings::get_str("reader.font", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("serif", v);  // default Serif
  sys::settings::get_str("reader.spacing", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("normal", v);  // default Normal
  open_settings();
  for (int i = 0; i < 7; i++) tap(hal::input::Next);  // Font (after Invert colours, Button layout)
  tap(hal::input::Ok);
  sys::settings::get_str("reader.font", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("mono", v);
  tap(hal::input::Next);  // Line spacing
  tap(hal::input::Ok);
  sys::settings::get_str("reader.spacing", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("roomy", v);
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  sys::settings::get_str("reader.font", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("mono", v);  // the changed value was saved
  tap(hal::input::Ok);  // Line spacing back to normal
  sys::settings::get_str("reader.spacing", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("normal", v);
}

void test_settings_text_size_row_cycles_wraps_and_persists() {
  sh::boot();
  step(3);
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("text.size"));  // default Medium
  open_settings();
  for (int i = 0; i < 9; i++) tap(hal::input::Next);  // Font, Line spacing, Text size
  const int want[6] = {2, 3, 4, 0, 1, 2};
  for (int n = 0; n < 6; n++) {
    tap(hal::input::Ok);
    TEST_ASSERT_EQUAL(want[n], sys::settings::get_int("text.size"));  // Large, Extra large, Huge, wraps to Small, Medium
  }
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  TEST_ASSERT_EQUAL(2, sys::settings::get_int("text.size"));  // saved
}

void test_settings_invert_and_layout_rows() {
  sh::boot();
  step(3);
  open_settings();
  for (int i = 0; i < 5; i++) tap(hal::input::Next);  // Invert colours
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sys::settings::get_bool("display.invert"));
  TEST_ASSERT_TRUE(sh::display_config().invert);
  tap(hal::input::Next);  // Button layout
  tap(hal::input::Ok);
  char v[16];
  sys::settings::get_str("keys.layout", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("swap_sides", v);
  TEST_ASSERT_TRUE(input::layout() == input::Layout::SwapSides);
  input::set_layout(input::Layout::Default);
}

// Home > Connect > the item at `idx` of the Connect list (News 0, Pages 1, Messages 2, Companion 3, Gmail 4, Drive 5,
// Connections 6, Wi-Fi 7, Transfer 8, Harbor 9); leaves the Ok press on that item to the caller.
static void connect_to(int idx) {
  next_to("Connect");
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() != &sh::home_screen);
  for (int i = 0; i < idx; i++) tap(hal::input::Next);
}

void test_transfer_usb_drive_is_reachable_from_home() {
  sh::boot();
  step(3);
  hal::net::wifi_on();
  connect_to(8);  // Transfer
  tap(hal::input::Ok);  // Transfer
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::transfer_screen);
  check_golden("transfer");
  tap(hal::input::Ok);  // USB drive (confirm screen)
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::usbdrive_screen);
  check_golden("usbdrive_confirm");
  TEST_ASSERT_EQUAL(0, H::usb_start_count());
  tap(hal::input::Ok);  // confirm
  TEST_ASSERT_EQUAL(1, H::usb_start_count());
  check_golden("usbdrive_active");
  TEST_ASSERT_FALSE(H::usb_start_saw_fs_mounted());
  TEST_ASSERT_FALSE(H::usb_start_saw_wifi_joined());
  TEST_ASSERT_TRUE(sh::usb_drive_active());
  // Power does not sleep the shell while the drive is exporting.
  tap(hal::input::Power);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::usbdrive_screen);
}

void test_transfer_needs_a_card() {
  use_card(false);
  sh::boot();
  step(3);
  connect_to(8);  // Transfer
  const ui::Screen* connect = sh::stack().top();
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == connect);  // needs the card: stays on the Connect list
}

void test_settings_change_persists_to_the_card() {
  sh::boot();
  step(3);
  open_settings();
  TEST_ASSERT_EQUAL(300, sys::settings::get_int("sleep.idle_s"));
  tap(hal::input::Next);  // Sleep after
  tap(hal::input::Ok);    // 5 -> 10 minutes
  TEST_ASSERT_EQUAL(600, sys::settings::get_int("sleep.idle_s"));
  tap(hal::input::Prev);  // Time
  tap(hal::input::Ok);    // opens the Time page, first row is Time zone
  tap(hal::input::Ok);    // opens the city picker
  tap(hal::input::Next);  // Manual offset row
  tap(hal::input::Ok);    // UTC+01:00
  tap(hal::input::Back);  // picker -> Time page
  tap(hal::input::Back);
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  TEST_ASSERT_EQUAL(600, sys::settings::get_int("sleep.idle_s"));
  std::string tz;
  TEST_ASSERT_TRUE(sys::settings::get_raw("tz", tz));
  TEST_ASSERT_NOT_NULL(strstr(tz.c_str(), "\"offset_min\":60"));
}

static hal::net::Ap home_ap() {
  hal::net::Ap a{};
  strncpy(a.ssid, "home", 32);
  a.rssi = -50;
  return a;
}

void test_settings_sync_autojoins_remembered_network() {
  sh::boot();
  step(3);
  H::net_set_aps({home_ap()});
  TEST_ASSERT_EQUAL((int)sys::secrets::Result::Ok, (int)sys::secrets::wifi_save("home", "password123"));
  open_settings();
  tap(hal::input::Ok);    // Time
  tap(hal::input::Next);
  tap(hal::input::Next);  // Set from internet, not joined
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(hal::net::joined());
}

void test_settings_time_page_toggles_24h_and_sleep_line_follows() {
  sh::boot();
  step(3);
  open_settings();
  tap(hal::input::Ok);  // Time is the first row
  check_golden("settings_time");
  tap(hal::input::Next);  // Clock format
  tap(hal::input::Ok);    // 12-hour -> 24-hour
  TEST_ASSERT_TRUE(sys::settings::get_bool("clock.24h"));
  check_golden("settings_time_24h");
  tap(hal::input::Next);  // Set from internet, not joined
  tap(hal::input::Ok);
  check_golden("settings_time_nowifi");
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  TEST_ASSERT_TRUE(sys::settings::get_bool("clock.24h"));
  tap(hal::input::Back);
  tap(hal::input::Back);
  H::display_clear_calls();
  H::advance_ms(301000);
  TEST_ASSERT_TRUE(run_until_sleep(3));
  check_golden("sleep_idle_24h");
}

// ---- sleep ----
void test_idle_timeout_draws_sleep_screen_and_deep_sleeps() {
  sh::boot();
  step(3);
  H::display_clear_calls();
  H::advance_ms(299000);  // under the 5 minute default
  TEST_ASSERT_FALSE(run_until_sleep(3));
  H::advance_ms(2000);
  TEST_ASSERT_TRUE_MESSAGE(run_until_sleep(3), "idle timeout never reached deep_sleep");
  TEST_ASSERT_TRUE_MESSAGE(g_clean_before, "the sleep screen is drawn in Clean");
  TEST_ASSERT_TRUE_MESSAGE(g_last_sleep, "display sleep must be the last panel call before deep_sleep");
  TEST_ASSERT_FALSE_MESSAGE(g_mounted, "SD must be unmounted before deep_sleep");
  check_golden("sleep_idle");
}

void test_boot_guard_and_usb_host_guard() {
  sh::boot();
  sys::settings::set_int("sleep.idle_s", 120);
  step(3);
  H::advance_ms(20000);  // boot guard: 30 s after boot nothing sleeps, and 20 s is also under the 2 minute timeout
  TEST_ASSERT_FALSE(run_until_sleep(3));
  H::power_set_usb_host(true);  // "Stay awake on USB" defaults on
  H::advance_ms(3600000);
  TEST_ASSERT_FALSE(run_until_sleep(3));
  sys::settings::set_int("sleep.usb_awake", 0);
  TEST_ASSERT_TRUE(run_until_sleep(3));
}

void test_a_key_resets_the_idle_timer() {
  sh::boot();
  step(3);
  H::advance_ms(250000);
  step(1);
  tap(hal::input::Next);
  H::advance_ms(250000);
  TEST_ASSERT_FALSE(run_until_sleep(3));
  H::advance_ms(60000);
  TEST_ASSERT_TRUE(run_until_sleep(3));
}

void test_short_power_press_runs_the_full_sleep_sequence() {
  sh::boot();
  step(3);
  H::display_clear_calls();
  H::input_push(hal::input::Power, 8);  // 80 ms: a short press, delivered on release
  H::input_push(0, 5);
  TEST_ASSERT_TRUE_MESSAGE(run_until_sleep(700), "short Power press never reached deep_sleep");
  TEST_ASSERT_TRUE(g_clean_before);
  TEST_ASSERT_TRUE(g_last_sleep);
  TEST_ASSERT_FALSE(g_mounted);
  check_golden("sleep");
}

void test_power_tap_right_after_boot_sleeps_only_after_the_image_is_confirmed() {
  sh::boot();
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE_MESSAGE(run_until_sleep(700), "Power tap never slept");
  TEST_ASSERT_TRUE_MESSAGE(H::ota_marked_valid(), "slept before the self-test confirmed the image");
}

void test_power_press_that_woke_the_device_does_not_sleep_again() {
  H::input_push(hal::input::Power, 30);  // still held from the wake
  H::input_push(0, 5);
  sh::boot();
  TEST_ASSERT_FALSE(run_until_sleep(40));
}

void test_resume_state_returns_to_the_screen_before_sleep() {
  sh::boot();
  step(3);
  open_settings();
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_sleep(700));
  // Wake: a new boot with the card back.
  use_card(true);
  H::display_clear_calls();
  sh::reset();
  setup_banks(true);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::settings_screen);
  tap(hal::input::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

// Session 1: Diagnostics is never restored after a wake, and Back always leaves it.
void test_diagnostics_is_not_restored_after_sleep_and_back_leaves() {
  sh::boot();
  step(3);
  next_to("Diagnostics");
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::diagnostics_screen);
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_sleep(700));
  use_card(true);
  sh::reset();
  setup_banks(true);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  TEST_ASSERT_TRUE_MESSAGE(sh::stack().top() == &sh::home_screen, "a wake from Diagnostics starts on Home");
  // Back held also leaves.
  next_to("Diagnostics");
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::diagnostics_screen);
  H::input_push(hal::input::Back, 80);
  H::input_push(0, 5);
  step(90);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

// Diagnostics > Tilt test (session 1): hold Right twice from Diagnostics; the page holds the IMU and shows the numbers;
// leaving with Back releases it.
void test_diagnostics_tilt_page_holds_and_releases_the_imu() {
  H::imu_set_present(true);
  H::imu_set_accel(0.0f, 0.0f, 1.0f);
  sh::boot();
  step(3);
  next_to("Diagnostics");
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::diagnostics_screen);
  for (int i = 0; i < 2; i++) {  // hold Right: Power page, then Tilt test
    H::input_push(hal::input::Right, 80);
    H::input_push(0, 5);
    step(90);
  }
  step(120);  // a few samples and one redraw
  TEST_ASSERT_TRUE_MESSAGE(H::imu_is_awake(), "the Tilt test page holds the IMU");
  check_golden("diag_tilt");
  tap(hal::input::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  step(3);
  TEST_ASSERT_FALSE_MESSAGE(H::imu_is_awake(), "leaving Diagnostics releases the IMU");
}

void test_battery_flat_sleeps_again_after_the_self_test_confirms() {
  H::power_set_battery({true, 2, 3300, false});
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  check_golden("sleep_flat");
  const int shows_after_boot = shows();
  TEST_ASSERT_TRUE_MESSAGE(run_until_sleep(700), "flat battery never slept again");
  TEST_ASSERT_TRUE(g_last_sleep);
  TEST_ASSERT_EQUAL_MESSAGE(shows_after_boot, shows(), "nothing may replace the flat screen before deep_sleep");
  TEST_ASSERT_TRUE_MESSAGE(H::ota_marked_valid(), "the image is confirmed before the flat-battery sleep");
}

void test_battery_flat_with_usb_host_does_not_sleep_after_the_self_test() {
  H::power_set_battery({true, 2, 3300, false});
  H::power_set_usb_host(true);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(700), "a USB host is present: no flat-battery sleep");
  TEST_ASSERT_TRUE(H::ota_marked_valid());
  TEST_ASSERT_TRUE_MESSAGE(sh::stack().top() == &sh::home_screen, "the normal UI runs");
}

void test_battery_flat_at_boot_then_usb_host_appears_runs_the_normal_ui() {
  H::power_set_battery({true, 2, 3300, false});
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  const int shows_after_boot = shows();
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(2), "no sleep before the self-test confirms");
  H::power_set_usb_host(true);  // appears after boot, before the self-test passes
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(700), "a USB host appeared: no flat-battery sleep");
  TEST_ASSERT_TRUE(H::ota_marked_valid());
  TEST_ASSERT_TRUE_MESSAGE(sh::stack().top() == &sh::home_screen, "the normal UI runs");
  TEST_ASSERT_TRUE_MESSAGE(shows() > shows_after_boot, "the home screen replaced the flat screen");
}

void test_battery_flat_while_charging_does_not_sleep() {
  H::power_set_battery({true, 2, 3300, true});
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(700), "charging: no flat-battery sleep");
}

// ---- calibration ----
static void open_calibration() {
  open_settings();
  for (int i = 0; i < 4; i++) tap(hal::input::Next);  // Fast ink is the fifth row
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::calibration_screen);
}

void test_calibration_sharp_no_keeps_fast_off() {
  sh::boot();
  step(3);
  open_calibration();
  TEST_ASSERT_EQUAL((int)apps::Calibration::Stage::Intro, (int)sh::calibration().stage());
  check_golden("cal_intro");
  tap(hal::input::Ok);  // run the measurement
  TEST_ASSERT_EQUAL((int)apps::Calibration::Stage::Ask, (int)sh::calibration().stage());
  // Every tier was timed and stored as a learned timing.
  for (int i = 0; i < 4; i++) TEST_ASSERT_TRUE(sh::calibration().busy_ms(i) > 0);
  char v[16];
  TEST_ASSERT_TRUE(hal::kv::get("sw_disp", "e1_3", v, sizeof v));
  TEST_ASSERT_TRUE(atoi(v) > 0);
  check_golden("cal_ask");
  tap(hal::input::Ok);  // the dialog starts on "No"
  TEST_ASSERT_EQUAL((int)apps::Calibration::Stage::Result, (int)sh::calibration().stage());
  TEST_ASSERT_FALSE(sh::calibration().fast_enabled());
  TEST_ASSERT_EQUAL(0, sys::settings::get_int("disp.fast"));
  sys::settings::reset();
  sys::settings::load();
  TEST_ASSERT_EQUAL(0, sys::settings::get_int("disp.fast"));
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::settings_screen);
}

void test_calibration_sharp_yes_enables_fast() {
  sh::boot();
  step(3);
  open_calibration();
  tap(hal::input::Ok);
  tap(hal::input::Prev);  // move to "Yes"
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::calibration().fast_enabled());
  sys::settings::reset();
  sys::settings::load();
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("disp.fast"));
  // The next boot applies it.
  TEST_ASSERT_TRUE(sh::display_config().fast);
}

void test_calibration_aborts_and_stays_off_when_the_panel_fails() {
  sh::boot();
  step(3);
  open_calibration();
  H::display_script_busy(100, false);  // first tier fails ...
  H::display_script_busy(100, false);  // ... and its retry
  tap(hal::input::Ok);
  TEST_ASSERT_EQUAL((int)apps::Calibration::Stage::Aborted, (int)sh::calibration().stage());
  TEST_ASSERT_EQUAL(0, sys::settings::get_int("disp.fast"));
}

void test_calibration_refused_after_a_display_fault() {
  H::display_set_fault_latched(true);
  sh::boot();
  step(3);
  open_calibration();
  tap(hal::input::Ok);
  TEST_ASSERT_EQUAL((int)apps::Calibration::Stage::Aborted, (int)sh::calibration().stage());
  TEST_ASSERT_EQUAL(0, sys::settings::get_int("disp.fast"));
}

// ---- diagnostics from Settings ----
void test_diagnostics_opens_and_backs_out() {
  sh::boot();
  step(3);
  next_to("Diagnostics");
  tap(hal::input::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::diagnostics_screen);
  tap(hal::input::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_self_test_confirms_the_image_from_the_shell() {
  sh::boot();
  step(600);  // KEY_STUCK_MS window
  TEST_ASSERT_EQUAL((int)apps::SelfTest::Passed, (int)sh::diag().self_test());
  TEST_ASSERT_TRUE(H::ota_marked_valid());
}

void test_back_held_at_boot_restarts_into_the_other_bank_without_drawing() {
  H::input_push(hal::input::Back, 100);
  TEST_ASSERT_EQUAL((int)Flow::Restart, (int)sh::boot());
  TEST_ASSERT_EQUAL(0, shows());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_boot_gives_home_golden);
  RUN_TEST(test_boot_installs_builtin_ships_and_home_lists_them);
  RUN_TEST(test_sleep_while_a_ship_runs_docks_it_so_it_can_save);
  RUN_TEST(test_missing_card_gives_home_nocard);
  RUN_TEST(test_keys_pressed_during_a_refresh_are_kept);
  RUN_TEST(test_navigation_to_settings_and_back);
  RUN_TEST(test_library_without_card_does_nothing);
  RUN_TEST(test_home_lists_builtins_then_ships_and_right_pins);
  RUN_TEST(test_pins_are_capped_at_eight);
  RUN_TEST(test_settings_reader_keys_default_and_cycle);
  RUN_TEST(test_settings_text_size_row_cycles_wraps_and_persists);
  RUN_TEST(test_settings_invert_and_layout_rows);
  RUN_TEST(test_transfer_usb_drive_is_reachable_from_home);
  RUN_TEST(test_transfer_needs_a_card);
  RUN_TEST(test_settings_change_persists_to_the_card);
  RUN_TEST(test_settings_time_page_toggles_24h_and_sleep_line_follows);
  RUN_TEST(test_settings_sync_autojoins_remembered_network);
  RUN_TEST(test_idle_timeout_draws_sleep_screen_and_deep_sleeps);
  RUN_TEST(test_boot_guard_and_usb_host_guard);
  RUN_TEST(test_a_key_resets_the_idle_timer);
  RUN_TEST(test_short_power_press_runs_the_full_sleep_sequence);
  RUN_TEST(test_power_tap_right_after_boot_sleeps_only_after_the_image_is_confirmed);
  RUN_TEST(test_power_press_that_woke_the_device_does_not_sleep_again);
  RUN_TEST(test_resume_state_returns_to_the_screen_before_sleep);
  RUN_TEST(test_diagnostics_is_not_restored_after_sleep_and_back_leaves);
  RUN_TEST(test_diagnostics_tilt_page_holds_and_releases_the_imu);
  RUN_TEST(test_battery_flat_sleeps_again_after_the_self_test_confirms);
  RUN_TEST(test_battery_flat_with_usb_host_does_not_sleep_after_the_self_test);
  RUN_TEST(test_battery_flat_at_boot_then_usb_host_appears_runs_the_normal_ui);
  RUN_TEST(test_battery_flat_while_charging_does_not_sleep);
  RUN_TEST(test_calibration_sharp_no_keeps_fast_off);
  RUN_TEST(test_calibration_sharp_yes_enables_fast);
  RUN_TEST(test_calibration_aborts_and_stays_off_when_the_panel_fails);
  RUN_TEST(test_calibration_refused_after_a_display_fault);
  RUN_TEST(test_diagnostics_opens_and_backs_out);
  RUN_TEST(test_self_test_confirms_the_image_from_the_shell);
  RUN_TEST(test_back_held_at_boot_restarts_into_the_other_bank_without_drawing);
  return UNITY_END();
}
