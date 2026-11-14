// test_wifi (Phase 5, task 5B): fake APs. Scan sorted by RSSI (golden), join through the on-screen keyboard,
// saved to sw_sec, auto-join picks the strongest remembered, forget, 6 networks max with the oldest evicted,
// "storage full" when kv is full, unsupported passwords rejected, passwords never logged.
// Goldens in test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "apps/shell.h"
#include "apps/wifi.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "ui/widgets.h"

namespace H = hal::host;
namespace sec = sys::secrets;
namespace W = apps::wifi;
namespace sh = apps::shell;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const char* kSd = "/tmp/sw_test_wifi_sd";

void setUp() {
  H::reset_all();
  sys::radio::reset();
  sh::reset();
  W::reset();
  H::power_set_heap(200 * 1024, 100 * 1024);
  system("rm -rf /tmp/sw_test_wifi_sd; mkdir -p /tmp/sw_test_wifi_sd");
  H::fs_set_root(kSd);
  hal::fs::mount();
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

static hal::net::Ap ap(const char* s, int8_t rssi, bool open = false) {
  hal::net::Ap a{};
  strncpy(a.ssid, s, 32);
  a.rssi = rssi;
  a.open = open;
  return a;
}
static void fake_aps() {
  H::net_set_aps({ap("Cafe", -80), ap("HomeNet", -45), ap("Library Guest", -70, true), ap("Neighbour", -62),
                  ap("HomeNet", -85), ap("", -50)});
}

static void press(Key k, bool held = false) { sh::wifi_screen.key(k, held); }
// The shell draws, then ticks; the screen only does its blocking work after a frame was shown.
static void settle() {
  for (int i = 0; i < 4; i++) {
    sh::wifi_screen.draw();
    sh::wifi_screen.tick();
  }
}
static void open_screen() {
  sh::wifi_screen.enter();
  settle();
}
static int row_of(const char* ssid) {
  for (int i = 0; i < W::count(); i++)
    if (!strcmp(W::ssid_at(i), ssid)) return i;
  return -1;
}
static void select_row(const char* ssid) {
  const int r = row_of(ssid);
  TEST_ASSERT_TRUE_MESSAGE(r >= 0, ssid);
  while (W::selected() != r) press(Key::Next);
}

// Presses that move a probe keyboard to a key for which `pred` holds (grid scan; rows wrap, columns wrap).
template <class P>
static std::vector<Key> path_to(P pred) {
  ui::Keyboard probe;
  probe.open("x", "", 63, true);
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
// Types text on the open password keyboard of the screen by pressing Ok on each character.
static void type(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::vector<Key> keys = path_to([&](ui::Keyboard& k) {
      ui::Keyboard t = k;
      t.key(Key::Ok);
      return strlen(t.text()) == 1 && t.text()[0] == *c;
    });
    for (Key k : keys) press(k);
    press(Key::Ok);
    // back to the origin: the probe always starts from the top-left key, so reset by wrapping the same distance
    for (size_t i = 0; i < keys.size(); i++) press(keys[i] == Key::Next ? Key::Prev : Key::Left);
  }
}
static void submit() {
  const std::vector<Key> keys = path_to([](ui::Keyboard& k) {
    ui::Keyboard t = k;
    return t.key(Key::Ok) == ui::Keyboard::Result::Submit;
  });
  for (Key k : keys) press(k);
  press(Key::Ok);
}

// ---------------- secrets ----------------

void test_secrets_save_find_forget() {
  TEST_ASSERT_EQUAL(sec::Result::Ok, sec::wifi_save("HomeNet", "hunter22x"));
  TEST_ASSERT_EQUAL(sec::Result::Ok, sec::wifi_save("Cafe", "latte-latte"));
  sec::Wifi w;
  TEST_ASSERT_TRUE(sec::wifi_find("HomeNet", &w));
  TEST_ASSERT_EQUAL_STRING("hunter22x", w.psk);
  TEST_ASSERT_EQUAL_INT(2, sec::wifi_count());
  char v[400];
  TEST_ASSERT_TRUE(hal::kv::get("sw_sec", "wifi.0", v, sizeof v));  // plan 3.2: wifi.<n> in sw_sec
  TEST_ASSERT_NOT_NULL(strstr(v, "\"ssid\":\"HomeNet\""));
  TEST_ASSERT_EQUAL(sec::Result::Ok, sec::wifi_save("HomeNet", "new-password1"));  // update in place
  TEST_ASSERT_EQUAL_INT(2, sec::wifi_count());
  TEST_ASSERT_TRUE(sec::wifi_find("HomeNet", &w));
  TEST_ASSERT_EQUAL_STRING("new-password1", w.psk);
  TEST_ASSERT_TRUE(sec::wifi_forget("Cafe"));
  TEST_ASSERT_FALSE(sec::wifi_find("Cafe", nullptr));
  TEST_ASSERT_FALSE(sec::wifi_forget("Cafe"));
  TEST_ASSERT_EQUAL_INT(1, sec::wifi_count());
}

void test_secrets_escaping_roundtrip() {
  TEST_ASSERT_EQUAL(sec::Result::Ok, sec::wifi_save("My \"Net\" \\ 5G", "pa\"ss\\word12"));
  sec::Wifi w;
  TEST_ASSERT_TRUE(sec::wifi_find("My \"Net\" \\ 5G", &w));
  TEST_ASSERT_EQUAL_STRING("pa\"ss\\word12", w.psk);
}

void test_secrets_max_six_oldest_evicted() {
  for (int i = 0; i < 6; i++) {
    char s[16];
    snprintf(s, sizeof s, "net%d", i);
    TEST_ASSERT_EQUAL(sec::Result::Ok, sec::wifi_save(s, "password123"));
  }
  TEST_ASSERT_EQUAL(sec::Result::Ok, sec::wifi_save("net0", "password123"));  // net0 becomes the newest
  TEST_ASSERT_EQUAL(sec::Result::Ok, sec::wifi_save("net6", "password123"));  // evicts net1 (now the oldest)
  TEST_ASSERT_EQUAL_INT(6, sec::wifi_count());
  TEST_ASSERT_FALSE(sec::wifi_find("net1", nullptr));
  TEST_ASSERT_TRUE(sec::wifi_find("net0", nullptr));
  TEST_ASSERT_TRUE(sec::wifi_find("net6", nullptr));
  sec::Wifi l[6];
  TEST_ASSERT_EQUAL_INT(6, sec::wifi_list(l, 6));
  TEST_ASSERT_EQUAL_STRING("net2", l[0].ssid);  // oldest first
  TEST_ASSERT_EQUAL_STRING("net6", l[5].ssid);
}

void test_secrets_kv_full_gives_storage_full() {
  H::kv_set_limit(1);
  TEST_ASSERT_EQUAL(sec::Result::Ok, sec::wifi_save("One", "password123"));
  const sec::Result r = sec::wifi_save("Two", "password123");
  TEST_ASSERT_EQUAL(sec::Result::NoSpace, r);
  TEST_ASSERT_EQUAL_STRING("Storage full", sec::message(r));
  TEST_ASSERT_EQUAL_INT(1, sec::wifi_count());
}

void test_secrets_reject_bad_input() {
  TEST_ASSERT_EQUAL(sec::Result::BadPsk, sec::wifi_save("Net", "pass\x01word"));
  TEST_ASSERT_EQUAL(sec::Result::BadPsk, sec::wifi_save("Net", "pass\xC3\xA9word"));  // non-ASCII
  TEST_ASSERT_EQUAL(sec::Result::BadPsk, sec::wifi_save("Net", "short"));
  TEST_ASSERT_EQUAL(sec::Result::BadPsk, sec::wifi_save("Net", std::string(64, 'a').c_str()));
  TEST_ASSERT_EQUAL(sec::Result::BadSsid, sec::wifi_save("", "password123"));
  TEST_ASSERT_EQUAL(sec::Result::BadSsid, sec::wifi_save("a\nb", "password123"));
  TEST_ASSERT_EQUAL(sec::Result::BadSsid, sec::wifi_save(std::string(33, 'a').c_str(), "password123"));
  TEST_ASSERT_EQUAL_INT(0, sec::wifi_count());
  TEST_ASSERT_TRUE(sec::psk_ok(std::string(63, 'a').c_str()));
  TEST_ASSERT_TRUE(sec::psk_ok(""));
}

void test_pick_strongest_remembered() {
  sec::wifi_save("Cafe", "password123");
  sec::wifi_save("Neighbour", "password456");
  sec::wifi_save("Faraway", "password789");
  const hal::net::Ap aps[] = {ap("Unknown", -30), ap("Cafe", -80), ap("Neighbour", -62), ap("Neighbour", -90)};
  sec::Wifi w;
  TEST_ASSERT_EQUAL_INT(2, sec::wifi_pick(aps, 4, &w));
  TEST_ASSERT_EQUAL_STRING("Neighbour", w.ssid);
  TEST_ASSERT_EQUAL_STRING("password456", w.psk);
  TEST_ASSERT_EQUAL_INT(-1, sec::wifi_pick(aps, 1, &w));
}

// ---------------- screen ----------------

void test_scan_sorted_by_rssi_golden() {
  fake_aps();
  sec::wifi_save("Neighbour", "password456");
  sec::wifi_save("Faraway", "password789");  // remembered, out of range
  open_screen();
  TEST_ASSERT_EQUAL(W::Phase::List, W::phase());
  TEST_ASSERT_EQUAL_INT(5, W::count());  // 4 distinct in range + Faraway; empty SSID dropped; HomeNet deduped
  TEST_ASSERT_EQUAL_STRING("HomeNet", W::ssid_at(0));
  TEST_ASSERT_EQUAL_INT(-45, W::rssi_at(0));
  TEST_ASSERT_EQUAL_STRING("Neighbour", W::ssid_at(1));
  TEST_ASSERT_EQUAL_STRING("Library Guest", W::ssid_at(2));
  TEST_ASSERT_EQUAL_STRING("Cafe", W::ssid_at(3));
  TEST_ASSERT_EQUAL_STRING("Faraway", W::ssid_at(4));
  TEST_ASSERT_TRUE(W::saved_at(1));
  TEST_ASSERT_FALSE(W::saved_at(0));
  TEST_ASSERT_EQUAL_INT(1, sys::radio::wifi_refs());
  sh::wifi_screen.draw();
  check_golden("wifi_list");
  sh::wifi_screen.leave();
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
}

void test_join_via_keyboard_and_save() {
  fake_aps();
  open_screen();
  select_row("HomeNet");
  press(Key::Ok);
  TEST_ASSERT_EQUAL(W::Phase::Password, W::phase());
  sh::wifi_screen.draw();
  check_golden("wifi_password");
  type("hunter22x");
  submit();
  TEST_ASSERT_EQUAL(W::Phase::Join, W::phase());
  settle();
  TEST_ASSERT_EQUAL(W::Phase::List, W::phase());
  TEST_ASSERT_TRUE(hal::net::joined());
  TEST_ASSERT_EQUAL_STRING("HomeNet", W::connected_ssid());
  TEST_ASSERT_NOT_NULL(strstr(W::message(), "Connected to HomeNet"));
  sec::Wifi w;
  TEST_ASSERT_TRUE(sec::wifi_find("HomeNet", &w));
  TEST_ASSERT_EQUAL_STRING("hunter22x", w.psk);
  TEST_ASSERT_TRUE(W::saved_at(row_of("HomeNet")));
  sh::wifi_screen.draw();
  check_golden("wifi_connected");
  // Ok on the connected row does not rejoin
  press(Key::Ok);
  TEST_ASSERT_EQUAL(W::Phase::List, W::phase());
  TEST_ASSERT_NOT_NULL(strstr(W::message(), "Already connected"));
  // the password is not in the log
  Bytes log;
  if (read_file(std::string(kSd) + "/log.txt", log)) {
    log.push_back(0);
    TEST_ASSERT_NULL(strstr((const char*)log.data(), "hunter22x"));
  }
}

// The password is never drawn in clear: dots, with the last typed character visible for about a second.
void test_password_is_masked_and_last_character_fades() {
  fake_aps();
  open_screen();
  select_row("HomeNet");
  press(Key::Ok);
  type("hunter22x");
  sh::wifi_screen.draw();
  check_golden("wifi_password_masked");  // eight dots and the x
  H::advance_ms(1200);
  sh::wifi_screen.tick();  // the reveal ran out: the screen asks for a redraw
  sh::wifi_screen.draw();
  check_golden("wifi_password_masked_hidden");  // nine dots
  TEST_ASSERT_EQUAL(W::Phase::Password, W::phase());
}

void test_wrong_password_not_saved() {
  fake_aps();
  H::net_set_join_result(false);
  open_screen();
  select_row("HomeNet");
  press(Key::Ok);
  type("badpass99");
  submit();
  settle();
  TEST_ASSERT_EQUAL(W::Phase::List, W::phase());
  TEST_ASSERT_NOT_NULL(strstr(W::message(), "Could not join"));
  TEST_ASSERT_FALSE(sec::wifi_find("HomeNet", nullptr));
  TEST_ASSERT_FALSE(hal::net::joined());
}

void test_short_password_rejected_in_keyboard() {
  fake_aps();
  open_screen();
  select_row("HomeNet");
  press(Key::Ok);
  type("abc");
  submit();
  TEST_ASSERT_EQUAL(W::Phase::Password, W::phase());  // stays on the keyboard
  TEST_ASSERT_NOT_NULL(strstr(W::message(), "8 to 63"));
  press(Key::Back);  // cancel
  TEST_ASSERT_EQUAL(W::Phase::List, W::phase());
  TEST_ASSERT_EQUAL_INT(0, sec::wifi_count());
}

void test_saved_network_joins_without_keyboard() {
  fake_aps();
  sec::wifi_save("Neighbour", "password456");
  open_screen();
  select_row("Neighbour");
  press(Key::Ok);
  TEST_ASSERT_EQUAL(W::Phase::Join, W::phase());
  settle();
  TEST_ASSERT_TRUE(hal::net::joined());
  TEST_ASSERT_EQUAL_STRING("Neighbour", W::connected_ssid());
}

void test_open_network_joins_and_is_not_saved() {
  fake_aps();
  open_screen();
  select_row("Library Guest");
  press(Key::Ok);
  TEST_ASSERT_EQUAL(W::Phase::Join, W::phase());
  settle();
  TEST_ASSERT_TRUE(hal::net::joined());
  TEST_ASSERT_EQUAL_INT(0, sec::wifi_count());
}

void test_save_failure_says_storage_full() {
  fake_aps();
  H::kv_set_limit(0);
  open_screen();
  select_row("HomeNet");
  press(Key::Ok);
  type("hunter22x");
  submit();
  settle();
  TEST_ASSERT_TRUE(hal::net::joined());  // the join itself worked
  TEST_ASSERT_NOT_NULL(strstr(W::message(), "Storage full"));
  TEST_ASSERT_EQUAL_INT(0, sec::wifi_count());
}

void test_forget_with_confirm() {
  fake_aps();
  sec::wifi_save("Neighbour", "password456");
  open_screen();
  select_row("Neighbour");
  press(Key::Ok, true);  // hold Ok
  TEST_ASSERT_EQUAL(W::Phase::Forget, W::phase());
  sh::wifi_screen.draw();
  check_golden("wifi_forget");
  press(Key::Back);  // cancel
  TEST_ASSERT_TRUE(sec::wifi_find("Neighbour", nullptr));
  press(Key::Ok, true);
  press(Key::Ok);  // confirm
  TEST_ASSERT_EQUAL(W::Phase::List, W::phase());
  TEST_ASSERT_FALSE(sec::wifi_find("Neighbour", nullptr));
  TEST_ASSERT_FALSE(W::saved_at(row_of("Neighbour")));
  // hold Ok on a network that is not saved does nothing
  select_row("Cafe");
  press(Key::Ok, true);
  TEST_ASSERT_EQUAL(W::Phase::List, W::phase());
}

void test_forget_connected_drops_link() {
  fake_aps();
  sec::wifi_save("Neighbour", "password456");
  open_screen();
  select_row("Neighbour");
  press(Key::Ok);
  settle();
  TEST_ASSERT_TRUE(hal::net::joined());
  press(Key::Ok, true);
  press(Key::Ok);
  TEST_ASSERT_FALSE(hal::net::joined());
  TEST_ASSERT_EQUAL_STRING("", W::connected_ssid());
}

void test_hold_next_rescans() {
  fake_aps();
  open_screen();
  TEST_ASSERT_EQUAL_INT(4, W::count());
  H::net_set_aps({ap("OnlyOne", -50)});
  press(Key::Next, true);
  TEST_ASSERT_EQUAL(W::Phase::Scan, W::phase());
  settle();
  TEST_ASSERT_EQUAL_INT(1, W::count());
  TEST_ASSERT_EQUAL_STRING("OnlyOne", W::ssid_at(0));
}

void test_no_networks_and_low_memory() {
  H::net_set_aps({});
  open_screen();
  TEST_ASSERT_EQUAL_INT(0, W::count());
  TEST_ASSERT_NOT_NULL(strstr(W::message(), "No networks"));
  sh::wifi_screen.draw();
  check_golden("wifi_empty");
  sh::wifi_screen.leave();
  W::reset();
  sys::radio::force_all_off();  // the stack lingered after leave(); a cold start is refused under the heap floor
  H::power_set_heap(1000, 1000);
  sh::wifi_screen.enter();
  TEST_ASSERT_EQUAL(W::Phase::List, W::phase());
  TEST_ASSERT_NOT_NULL(strstr(W::message(), "memory"));
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
  sh::wifi_screen.leave();
}

void test_back_pops_and_releases_radio() {
  fake_aps();
  sh::push(&sh::home_screen);
  sh::push(&sh::wifi_screen);
  settle();
  TEST_ASSERT_EQUAL(2, sh::stack().depth());
  TEST_ASSERT_EQUAL_INT(1, sys::radio::wifi_refs());
  press(Key::Back);
  TEST_ASSERT_EQUAL(1, sh::stack().depth());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
}

void test_autojoin_picks_strongest_remembered() {
  fake_aps();
  sec::wifi_save("Cafe", "password123");
  sec::wifi_save("Neighbour", "password456");
  TEST_ASSERT_EQUAL(sys::radio::Status::Ok, sys::radio::wifi_acquire());
  TEST_ASSERT_TRUE(W::autojoin());
  TEST_ASSERT_EQUAL_STRING("Neighbour", W::connected_ssid());
  TEST_ASSERT_TRUE(W::autojoin());  // already joined: true without a rescan
}

void test_autojoin_nothing_remembered_in_range() {
  fake_aps();
  sec::wifi_save("Faraway", "password123");
  TEST_ASSERT_EQUAL(sys::radio::Status::Ok, sys::radio::wifi_acquire());
  TEST_ASSERT_FALSE(W::autojoin());
  TEST_ASSERT_FALSE(hal::net::joined());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_secrets_save_find_forget);
  RUN_TEST(test_secrets_escaping_roundtrip);
  RUN_TEST(test_secrets_max_six_oldest_evicted);
  RUN_TEST(test_secrets_kv_full_gives_storage_full);
  RUN_TEST(test_secrets_reject_bad_input);
  RUN_TEST(test_pick_strongest_remembered);
  RUN_TEST(test_scan_sorted_by_rssi_golden);
  RUN_TEST(test_join_via_keyboard_and_save);
  RUN_TEST(test_password_is_masked_and_last_character_fades);
  RUN_TEST(test_wrong_password_not_saved);
  RUN_TEST(test_short_password_rejected_in_keyboard);
  RUN_TEST(test_saved_network_joins_without_keyboard);
  RUN_TEST(test_open_network_joins_and_is_not_saved);
  RUN_TEST(test_save_failure_says_storage_full);
  RUN_TEST(test_forget_with_confirm);
  RUN_TEST(test_forget_connected_drops_link);
  RUN_TEST(test_hold_next_rescans);
  RUN_TEST(test_no_networks_and_low_memory);
  RUN_TEST(test_back_pops_and_releases_radio);
  RUN_TEST(test_autojoin_picks_strongest_remembered);
  RUN_TEST(test_autojoin_nothing_remembered_in_range);
  return UNITY_END();
}
