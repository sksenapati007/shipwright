// test_harbor_screen (Phase 6, task 6B): the Harbor BLE sync screen on the host HAL. Opening acquires BLE and shows the
// device name and the passkey (golden); a transfer shows progress (golden); leaving releases BLE unless keep-link is
// on; Wi-Fi holds are unaffected; safe mode and a very low battery keep BLE off; BLE on-time reaches the power log;
// advertising is slow; a dropped link keeps the half file for a resume; the idle stop; the rx ring overflow.
// Goldens in test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "apps/harbor.h"
#include "apps/shell.h"
#include "budget.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/ble_id.h"
#include "hal/host/ble_hooks.h"
#include "hal/host/hooks.h"
#include "sync/codec.h"
#include "sys/powerlog.h"
#include "sys/radio.h"
#include "sys/safemode.h"
#include "sys/settings.h"

namespace sys::transfer_http {
void host_set_random(uint32_t v);
void host_reset();
}  // namespace sys::transfer_http

namespace H = hal::host;
namespace sh = apps::shell;
using apps::Harbor;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const char* kSd = "/tmp/sw_test_harbor_sd";

static_assert(hal::ble::kAdvIntervalMinMs >= 1000, "advertising interval must be at least 1 s");

void setUp() {
  H::reset_all();
  sys::radio::reset();
  sys::safemode::reset();
  sys::settings::reset();
  sys::powerlog::reset();
  sys::transfer_http::host_reset();
  sys::transfer_http::host_set_random(482915);
  sh::reset();
  sh::harbor_reset();
  H::power_set_heap(200 * 1024, 100 * 1024);
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_psram_total(8u * 1024 * 1024);
  (void)!system("rm -rf /tmp/sw_test_harbor_sd; mkdir -p /tmp/sw_test_harbor_sd/books");
  H::fs_set_root(kSd);
  hal::fs::mount();
  H::advance_ms(1000);
}
void tearDown() {}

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

// ---- helpers ----
static Harbor& hb() { return sh::harbor(); }
static void open_screen() { sh::harbor_screen.enter(); }
static void tick() { sh::harbor_screen.tick(); }
static void draw() { sh::harbor_screen.draw(); }
static void connect() {
  H::ble_set_connected(true);
  tick();
}
static void inject(uint8_t op, uint16_t rid, const void* p, size_t n) {
  uint8_t buf[600];
  const size_t k = hsync::encode(op, 0, rid, (const uint8_t*)p, n, buf, sizeof buf);
  TEST_ASSERT_TRUE(k > 0);
  H::ble_inject(buf, k);
}
static void inject_json(uint8_t op, uint16_t rid, const std::string& js) { inject(op, rid, js.data(), js.size()); }
static Bytes pattern(size_t n) {
  Bytes v(n);
  uint32_t x = 88172645u;
  for (auto& b : v) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    b = (uint8_t)x;
  }
  return v;
}
static std::string num(double d) {
  char b[40];
  snprintf(b, sizeof b, "%.0f", d);
  return b;
}
static void put_begin(const char* path, const Bytes& data, uint16_t rid) {
  inject_json(hsync::kPutBegin, rid,
              std::string("{\"path\":\"") + path + "\",\"size\":" + num((double)data.size()) + ",\"crc\":" +
                  num(hsync::crc32_update(0, data.data(), data.size())) + "}");
}
// Sends data[from, to) as PUT_DATA frames of 240 bytes.
static void put_data(const Bytes& data, size_t from, size_t to, uint16_t rid) {
  for (size_t o = from; o < to;) {
    const size_t n = to - o < 240 ? to - o : 240;
    inject(hsync::kPutData, rid, data.data() + o, n);
    o += n;
  }
}
static std::string last_response_json(uint8_t op, uint16_t rid) {
  const auto& sent = H::ble_sent();
  for (size_t i = sent.size(); i-- > 0;) {
    hsync::Frame f;
    if (hsync::decode(sent[i].data(), sent[i].size(), &f) && f.op == op && f.rid == rid && (f.flags & hsync::kResp))
      return std::string((const char*)f.payload, f.len);
  }
  return "<none>";
}

// ---- tests ----

void test_open_acquires_ble_and_shows_name_and_passkey() {
  open_screen();
  TEST_ASSERT_EQUAL(Harbor::Phase::Waiting, hb().phase());
  TEST_ASSERT_TRUE(sys::radio::ble_up());
  TEST_ASSERT_EQUAL_INT(1, sys::radio::ble_refs());
  TEST_ASSERT_EQUAL_INT(1, H::ble_start_count());
  TEST_ASSERT_EQUAL_STRING("Shipwright-A1B2", hb().name());
  TEST_ASSERT_EQUAL_STRING("482915", hb().passkey());
  TEST_ASSERT_TRUE(hal::ble::adv_interval_ms() >= 1000);
  draw();
  check_golden("harbor_waiting");
}

void test_unpaired_link_is_dropped_after_30s_and_a_paired_one_is_not() {
  open_screen();
  H::ble_connect_unauthenticated();
  TEST_ASSERT_TRUE(H::ble_link_present());
  H::ble_advance_ms((uint32_t)budget::BLE_AUTH_TIMEOUT_MS - 1);
  TEST_ASSERT_TRUE(H::ble_link_present());  // not yet
  H::ble_advance_ms(1);
  TEST_ASSERT_FALSE(H::ble_link_present());
  TEST_ASSERT_EQUAL_INT(1, H::ble_unauth_drops());
  // The slot is free again: another central pairs in time and stays past the timeout.
  H::ble_connect_unauthenticated();
  H::ble_advance_ms(20000);
  H::ble_authenticate();
  H::ble_advance_ms(60000);
  TEST_ASSERT_TRUE(H::ble_link_present());
  TEST_ASSERT_EQUAL_INT(1, H::ble_unauth_drops());
}

void test_passkey_is_six_digits_zero_padded() {
  sys::transfer_http::host_set_random(4271);
  open_screen();
  TEST_ASSERT_EQUAL_STRING("004271", hb().passkey());
}

void test_hello_progress_and_finish() {
  open_screen();
  connect();
  TEST_ASSERT_EQUAL(Harbor::Phase::Linked, hb().phase());
  TEST_ASSERT_TRUE(hb().linked());
  TEST_ASSERT_TRUE(hb().busy());
  TEST_ASSERT_TRUE(sh::harbor_busy());
  inject_json(hsync::kHello, 1, "{\"proto\":1,\"app\":\"harbor/1.0\"}");
  tick();
  const std::string hello = last_response_json(hsync::kHello, 1);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, hello.find("\"name\":\"Shipwright-A1B2\""));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, hello.find("\"id\":\"02:00:00:00:A1:B2\""));
  draw();
  check_golden("harbor_linked");

  const Bytes data = pattern(100000);
  put_begin("/books/story.epub", data, 7);
  put_data(data, 0, 41000, 7);
  hb().tick();  // not the screen tick: that one consumes the dirty flag
  TEST_ASSERT_TRUE(hb().transfer_active());
  TEST_ASSERT_EQUAL_INT(41, hb().progress_pct());
  TEST_ASSERT_TRUE(hb().dirty());
  char st[64];
  hb().status_text(st, sizeof st);
  TEST_ASSERT_EQUAL_STRING("RECEIVING  41%", st);
  draw();
  check_golden("harbor_progress");

  put_data(data, 41000, 100000, 7);
  tick();
  inject_json(hsync::kPutEnd, 7, "{}");
  tick();
  TEST_ASSERT_FALSE(hb().transfer_active());
  TEST_ASSERT_EQUAL_STRING("story.epub", hb().last_transfer());
  Bytes got;
  TEST_ASSERT_TRUE(read_file(std::string(kSd) + "/books/story.epub", got));
  TEST_ASSERT_TRUE(got == data);
  draw();
  check_golden("harbor_done");
}

void test_short_transfer_inside_one_tick_is_remembered() {
  open_screen();
  connect();
  const Bytes data = pattern(1000);
  put_begin("/books/tiny.txt", data, 3);
  put_data(data, 0, 1000, 3);
  inject_json(hsync::kPutEnd, 3, "{}");
  tick();
  TEST_ASSERT_EQUAL_STRING("tiny.txt", hb().last_transfer());
}

void test_progress_redraw_is_throttled() {
  open_screen();
  connect();
  (void)hb().dirty();
  const Bytes data = pattern(100000);
  put_begin("/books/a.bin", data, 5);
  put_data(data, 0, 10000, 5);
  hb().tick();
  TEST_ASSERT_TRUE(hb().dirty());  // the transfer started
  put_data(data, 10000, 20000, 5);
  hb().tick();
  TEST_ASSERT_FALSE(hb().dirty());  // 20 %: moved a bucket but under 3 s since the last redraw
  H::advance_ms(Harbor::kProgressRedrawMs);
  put_data(data, 20000, 24000, 5);
  hb().tick();
  TEST_ASSERT_TRUE(hb().dirty());
  put_data(data, 24000, 25000, 5);
  hb().tick();
  TEST_ASSERT_FALSE(hb().dirty());  // same bucket
}

void test_leave_releases_ble_unless_keep_link() {
  open_screen();
  sh::harbor_screen.leave();
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::ble_refs());
  TEST_ASSERT_EQUAL_INT(1, H::ble_stop_count());
  TEST_ASSERT_FALSE(hb().holding());
  sh::harbor_screen.leave();  // idempotent
  TEST_ASSERT_EQUAL_INT(1, H::ble_stop_count());
}

void test_back_key_closes_and_releases() {
  open_screen();
  sh::harbor_screen.key(Key::Back, false);  // pop() on the (empty) stack does nothing; the screen asks to close
  TEST_ASSERT_EQUAL(Harbor::Action::Close, hb().key(Key::Back, false));
  sh::harbor_screen.leave();
  TEST_ASSERT_FALSE(sys::radio::ble_up());
}

void test_keep_link_keeps_ble_and_serves_in_background() {
  open_screen();
  TEST_ASSERT_FALSE(hb().keep_link());
  sh::harbor_screen.key(Key::Ok, false);  // toggles keep-link and saves it
  TEST_ASSERT_TRUE(hb().keep_link());
  TEST_ASSERT_TRUE(sys::settings::get_bool("harbor.keep"));
  sh::harbor_screen.leave();
  TEST_ASSERT_TRUE(sys::radio::ble_up());
  TEST_ASSERT_EQUAL_INT(0, H::ble_stop_count());
  // Link comes up while the screen is closed: the loop's background tick serves it.
  H::ble_set_connected(true);
  sh::harbor_background_tick();
  TEST_ASSERT_TRUE(hb().linked());
  TEST_ASSERT_TRUE(sh::harbor_busy());
  inject_json(hsync::kHello, 2, "{\"proto\":1,\"app\":\"harbor/1.0\"}");
  sh::harbor_background_tick();
  TEST_ASSERT_NOT_EQUAL(std::string::npos, last_response_json(hsync::kHello, 2).find("Shipwright-A1B2"));
  // Light sleep stays off while BLE is up (powerlog rule).
  TEST_ASSERT_FALSE(sys::powerlog::light_sleep_allowed_now());
  // Re-opening shows the live state without a second start.
  open_screen();
  TEST_ASSERT_EQUAL_INT(1, H::ble_start_count());
  TEST_ASSERT_EQUAL_INT(1, sys::radio::ble_refs());
  TEST_ASSERT_EQUAL(Harbor::Phase::Linked, hb().phase());
  // Keep-link off again: leaving stops everything.
  sh::harbor_screen.key(Key::Ok, false);
  TEST_ASSERT_FALSE(hb().keep_link());
  sh::harbor_screen.leave();
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  TEST_ASSERT_FALSE(hb().linked());
}

void test_stop_ends_even_with_keep_link() {
  sys::settings::set_bool("harbor.keep", true);
  open_screen();
  sh::harbor_screen.leave();
  TEST_ASSERT_TRUE(sys::radio::ble_up());
  sh::harbor_stop();  // sleep_now / reset
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  TEST_ASSERT_FALSE(hb().holding());
}

void test_wifi_hold_unaffected() {
  TEST_ASSERT_EQUAL(sys::radio::Status::Ok, sys::radio::wifi_acquire());
  open_screen();
  TEST_ASSERT_EQUAL_INT(1, sys::radio::wifi_refs());
  TEST_ASSERT_TRUE(sys::radio::wifi_up());
  TEST_ASSERT_TRUE(sys::radio::ble_up());
  sh::harbor_screen.leave();
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  TEST_ASSERT_EQUAL_INT(1, sys::radio::wifi_refs());
  TEST_ASSERT_TRUE(sys::radio::wifi_up());
  // And the other way round: Wi-Fi released while Harbor is open leaves BLE alone.
  open_screen();
  sys::radio::wifi_release();
  TEST_ASSERT_TRUE(sys::radio::ble_up());
  sh::harbor_screen.leave();
}

void test_safe_mode_blocks_ble() {
  sys::safemode::set_active(true);
  open_screen();
  TEST_ASSERT_EQUAL(Harbor::Phase::Blocked, hb().phase());
  TEST_ASSERT_EQUAL_INT(0, H::ble_start_count());
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  TEST_ASSERT_NOT_NULL(strstr(hb().failure(), "Safe mode"));
  draw();
  check_golden("harbor_blocked");
}

void test_very_low_battery_blocks_ble() {
  H::power_set_battery({true, 5, 3300, false});  // the live gauge, before the shell's hysteresis flag exists
  open_screen();
  TEST_ASSERT_EQUAL(Harbor::Phase::Blocked, hb().phase());
  TEST_ASSERT_EQUAL_INT(0, H::ble_start_count());
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  // 6 % is fine; charging at 4 % is fine too.
  H::power_set_battery({true, 6, 3400, false});
  open_screen();
  TEST_ASSERT_EQUAL(Harbor::Phase::Waiting, hb().phase());
  sh::harbor_screen.leave();
  H::power_set_battery({true, 4, 3300, true});
  open_screen();
  TEST_ASSERT_EQUAL(Harbor::Phase::Waiting, hb().phase());
}

void test_radios_forced_off_mid_session() {
  open_screen();
  connect();
  const Bytes data = pattern(5000);
  put_begin("/books/cut.bin", data, 9);
  put_data(data, 0, 2400, 9);
  tick();
  sys::safemode::set_active(true);
  sys::radio::force_all_off();  // what the shell does on safe mode / very low battery
  tick();
  TEST_ASSERT_EQUAL(Harbor::Phase::Blocked, hb().phase());
  TEST_ASSERT_FALSE(hb().holding());
  TEST_ASSERT_FALSE(hb().linked());
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  sh::harbor_screen.leave();  // still safe
}

void test_start_failure_and_low_memory() {
  H::ble_set_start_ok(false);
  open_screen();
  TEST_ASSERT_EQUAL(Harbor::Phase::Failed, hb().phase());
  TEST_ASSERT_EQUAL_STRING("Bluetooth did not start", hb().failure());
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  H::ble_set_start_ok(true);
  H::power_set_heap(1024, 512);
  open_screen();
  TEST_ASSERT_EQUAL(Harbor::Phase::Failed, hb().phase());
  TEST_ASSERT_EQUAL_STRING("Low memory", hb().failure());
}

void test_no_card() {
  H::fs_set_root(nullptr);
  hal::fs::unmount();
  open_screen();
  TEST_ASSERT_EQUAL(Harbor::Phase::NoCard, hb().phase());
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  draw();
  check_golden("harbor_nocard");
}

void test_disconnect_mid_put_keeps_part_and_resumes() {
  open_screen();
  connect();
  const Bytes data = pattern(20000);
  put_begin("/books/resume.bin", data, 4);
  put_data(data, 0, 9600, 4);
  tick();
  TEST_ASSERT_TRUE(hb().transfer_active());
  H::ble_set_connected(false);
  tick();
  TEST_ASSERT_FALSE(hb().linked());
  TEST_ASSERT_EQUAL(Harbor::Phase::Waiting, hb().phase());
  TEST_ASSERT_TRUE(sys::radio::ble_up());  // still advertising for the next try
  // The half file is kept as a .part under /books.
  const std::string cmd = std::string("ls ") + kSd + "/books/resume.bin.*.part > /dev/null 2>&1";
  TEST_ASSERT_EQUAL_INT(0, system(cmd.c_str()));
  // Reconnect and begin the same PUT: the server resumes from the received offset.
  H::ble_set_connected(true);
  tick();
  TEST_ASSERT_TRUE(hb().linked());
  put_begin("/books/resume.bin", data, 6);
  tick();
  const std::string r = last_response_json(hsync::kPutBegin, 6);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, r.find("\"from\":9600"));
  put_data(data, 9600, 20000, 6);
  inject_json(hsync::kPutEnd, 6, "{}");
  tick();
  Bytes got;
  TEST_ASSERT_TRUE(read_file(std::string(kSd) + "/books/resume.bin", got));
  TEST_ASSERT_TRUE(got == data);
}

void test_ble_on_time_reaches_powerlog() {
  open_screen();
  sys::powerlog::poll();
  H::advance_ms(60 * 1000);
  sys::powerlog::poll();
  const uint32_t on = sys::powerlog::totals().ble_ms;
  TEST_ASSERT_TRUE(on >= 59 * 1000);
  sh::harbor_screen.leave();
  H::advance_ms(60 * 1000);
  sys::powerlog::poll();
  TEST_ASSERT_TRUE(sys::powerlog::totals().ble_ms <= on + 1000);
}

void test_idle_stop_after_ten_minutes() {
  open_screen();
  H::advance_ms(budget::TRANSFER_IDLE_STOP_MS - 1);
  tick();
  TEST_ASSERT_EQUAL(Harbor::Phase::Waiting, hb().phase());
  H::advance_ms(2);
  tick();
  TEST_ASSERT_EQUAL(Harbor::Phase::Idle, hb().phase());
  TEST_ASSERT_FALSE(sys::radio::ble_up());
  draw();
  check_golden("harbor_idle");
}

void test_keep_link_does_not_idle_stop() {
  sys::settings::set_bool("harbor.keep", true);
  open_screen();
  H::advance_ms(30u * 60 * 1000);
  tick();
  TEST_ASSERT_EQUAL(Harbor::Phase::Waiting, hb().phase());
  TEST_ASSERT_TRUE(sys::radio::ble_up());
}

void test_rx_ring_overflow_drops_the_link() {
  open_screen();
  connect();
  const Bytes data = pattern(150000);
  put_begin("/books/big.bin", data, 8);
  tick();
  put_data(data, 0, 120000, 8);  // a client that ignores the 64 KiB window: more than the ring holds before a tick
  tick();
  TEST_ASSERT_FALSE(hb().linked());
  TEST_ASSERT_EQUAL(Harbor::Phase::Waiting, hb().phase());
  TEST_ASSERT_EQUAL_INT(2, H::ble_start_count());  // the stack was cycled, which drops the link
  TEST_ASSERT_TRUE(sys::radio::ble_up());
}

void test_get_streams_from_the_screen_tick() {
  Bytes data = pattern(3000);
  write_file(std::string(kSd) + "/books/out.bin", data);
  open_screen();
  connect();
  inject_json(hsync::kGet, 11, "{\"path\":\"/books/out.bin\",\"from\":0}");
  tick();
  size_t got = 0;
  bool end = false;
  for (const auto& fr : H::ble_sent()) {
    hsync::Frame f;
    TEST_ASSERT_TRUE(hsync::decode(fr.data(), fr.size(), &f));
    if (f.op == hsync::kGetData) got += f.len;
    if (f.op == hsync::kGetEnd) end = true;
  }
  TEST_ASSERT_EQUAL_UINT32(3000, got);
  TEST_ASSERT_TRUE(end);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_open_acquires_ble_and_shows_name_and_passkey);
  RUN_TEST(test_unpaired_link_is_dropped_after_30s_and_a_paired_one_is_not);
  RUN_TEST(test_passkey_is_six_digits_zero_padded);
  RUN_TEST(test_hello_progress_and_finish);
  RUN_TEST(test_short_transfer_inside_one_tick_is_remembered);
  RUN_TEST(test_progress_redraw_is_throttled);
  RUN_TEST(test_leave_releases_ble_unless_keep_link);
  RUN_TEST(test_back_key_closes_and_releases);
  RUN_TEST(test_keep_link_keeps_ble_and_serves_in_background);
  RUN_TEST(test_stop_ends_even_with_keep_link);
  RUN_TEST(test_wifi_hold_unaffected);
  RUN_TEST(test_safe_mode_blocks_ble);
  RUN_TEST(test_very_low_battery_blocks_ble);
  RUN_TEST(test_radios_forced_off_mid_session);
  RUN_TEST(test_start_failure_and_low_memory);
  RUN_TEST(test_no_card);
  RUN_TEST(test_disconnect_mid_put_keeps_part_and_resumes);
  RUN_TEST(test_ble_on_time_reaches_powerlog);
  RUN_TEST(test_idle_stop_after_ten_minutes);
  RUN_TEST(test_keep_link_does_not_idle_stop);
  RUN_TEST(test_rx_ring_overflow_drops_the_link);
  RUN_TEST(test_get_streams_from_the_screen_tick);
  return UNITY_END();
}
