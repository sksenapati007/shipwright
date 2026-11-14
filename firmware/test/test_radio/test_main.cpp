// test_radio (Phase 5, task 5A): independent refcounts, BLE + Wi-Fi together, idle release, heap floor,
// USB Drive forcing both off, signal bars from the last scan.
#include <string.h>
#include <unity.h>

#include "budget.h"
#include "hal/host/hooks.h"
#include "sys/radio.h"

namespace H = hal::host;
namespace R = sys::radio;

static int g_conn_calls = 0;
static void on_conn(bool) { g_conn_calls++; }
static void on_rx(const uint8_t*, size_t) {}

void setUp() {
  H::reset_all();
  R::reset();
  H::power_set_heap(200 * 1024, 100 * 1024);
}
void tearDown() {}

static hal::net::Ap ap(const char* s, int8_t rssi) {
  hal::net::Ap a{};
  strncpy(a.ssid, s, 32);
  a.rssi = rssi;
  return a;
}

// Settings > Wi-Fi stays on (session 1): idle Wi-Fi is not turned off while the option is on.
void test_wifi_stays_on_when_set() {
  R::set_stay_on(true);
  TEST_ASSERT_EQUAL(R::Status::Ok, R::wifi_acquire());
  R::wifi_release();
  H::advance_ms(R::kIdleOffMs * 3);
  R::tick();
  TEST_ASSERT_TRUE_MESSAGE(R::wifi_up(), "stays up while the option is on");
  R::set_stay_on(false);
  R::tick();
  TEST_ASSERT_FALSE_MESSAGE(R::wifi_up(), "off again once the option is off and the idle time has passed");
  R::force_all_off();
}

void test_wifi_refcount() {
  TEST_ASSERT_EQUAL(R::Status::Ok, R::wifi_acquire());
  TEST_ASSERT_EQUAL(R::Status::Ok, R::wifi_acquire());
  TEST_ASSERT_EQUAL_INT(2, R::wifi_refs());
  R::wifi_release();
  TEST_ASSERT_EQUAL_INT(1, R::wifi_refs());
  R::tick();
  H::advance_ms(R::kIdleOffMs * 3);
  R::tick();
  TEST_ASSERT_TRUE_MESSAGE(R::wifi_up(), "still held");
  R::wifi_release();
  R::wifi_release();  // extra release is harmless
  TEST_ASSERT_EQUAL_INT(0, R::wifi_refs());
}

void test_ble_and_wifi_independent() {
  TEST_ASSERT_EQUAL(R::Status::Ok, R::wifi_acquire());
  TEST_ASSERT_EQUAL(R::Status::Ok, R::ble_acquire("Ship", 123456, on_rx, on_conn));
  TEST_ASSERT_TRUE(R::wifi_up());
  TEST_ASSERT_TRUE(R::ble_up());
  R::ble_release();
  TEST_ASSERT_FALSE(R::ble_up());
  TEST_ASSERT_TRUE_MESSAGE(R::wifi_up(), "BLE release leaves Wi-Fi alone");
  TEST_ASSERT_EQUAL_INT(1, R::wifi_refs());
  // other direction
  TEST_ASSERT_EQUAL(R::Status::Ok, R::ble_acquire("Ship", 123456, on_rx, on_conn));
  R::wifi_release();
  H::advance_ms(R::kIdleOffMs);
  R::tick();
  TEST_ASSERT_FALSE(R::wifi_up());
  TEST_ASSERT_TRUE_MESSAGE(R::ble_up(), "Wi-Fi idle release leaves BLE alone");
  TEST_ASSERT_EQUAL_INT(1, R::ble_refs());
}

void test_ble_shared_holders() {
  TEST_ASSERT_EQUAL(R::Status::Ok, R::ble_acquire("Ship", 1, on_rx, on_conn));
  TEST_ASSERT_EQUAL(R::Status::Ok, R::ble_acquire("Ship", 1, on_rx, on_conn));
  R::ble_release();
  TEST_ASSERT_TRUE(R::ble_up());
  R::ble_release();
  TEST_ASSERT_FALSE(R::ble_up());
}

void test_wifi_released_after_60s_idle() {
  R::wifi_acquire();
  H::advance_ms(5000);
  R::wifi_release();
  TEST_ASSERT_TRUE(R::wifi_up());
  H::advance_ms(R::kIdleOffMs - 1);
  R::tick();
  TEST_ASSERT_TRUE_MESSAGE(R::wifi_up(), "59.999 s after release");
  H::advance_ms(1);
  R::tick();
  TEST_ASSERT_FALSE_MESSAGE(R::wifi_up(), "60 s after release");
}

void test_reacquire_during_linger_cancels_off() {
  R::wifi_acquire();
  R::wifi_release();
  H::advance_ms(30000);
  R::wifi_acquire();
  H::advance_ms(R::kIdleOffMs);
  R::tick();
  TEST_ASSERT_TRUE(R::wifi_up());
  R::wifi_release();
  H::advance_ms(10000);
  R::tick();
  TEST_ASSERT_TRUE_MESSAGE(R::wifi_up(), "idle timer restarts at the last release");
}

void test_start_refused_under_heap_floor() {
  H::power_set_heap(budget::INTERNAL_FREE_FLOOR - 1, 1000);
  TEST_ASSERT_EQUAL(R::Status::LowMemory, R::wifi_acquire());
  TEST_ASSERT_FALSE(R::wifi_up());
  TEST_ASSERT_EQUAL_INT(0, R::wifi_refs());
  TEST_ASSERT_EQUAL(R::Status::LowMemory, R::ble_acquire("Ship", 1, on_rx, on_conn));
  TEST_ASSERT_FALSE(R::ble_up());
  TEST_ASSERT_EQUAL_STRING("Low memory", R::message(R::Status::LowMemory));
  H::power_set_heap(budget::INTERNAL_FREE_FLOOR, 1000);
  TEST_ASSERT_EQUAL(R::Status::Ok, R::wifi_acquire());
  // Already running: a second holder is not refused when the heap later dips.
  H::power_set_heap(1000, 1000);
  TEST_ASSERT_EQUAL(R::Status::Ok, R::wifi_acquire());
}

void test_usb_drive_forces_both_off() {
  R::wifi_acquire();
  R::wifi_acquire();
  R::ble_acquire("Ship", 1, on_rx, on_conn);
  H::net_set_aps({ap("home", -50)});
  hal::net::Ap tmp[4];
  R::scan(tmp, 4);
  TEST_ASSERT_TRUE(R::join("home", "pw", 1000));
  TEST_ASSERT_TRUE(hal::net::joined());
  R::force_all_off();
  TEST_ASSERT_FALSE(R::wifi_up());
  TEST_ASSERT_FALSE(R::ble_up());
  TEST_ASSERT_EQUAL_INT(0, R::wifi_refs());
  TEST_ASSERT_EQUAL_INT(0, R::ble_refs());
  TEST_ASSERT_FALSE(hal::net::joined());
  TEST_ASSERT_EQUAL_INT(-1, R::wifi_bars());
  // radios can be started again afterwards (the screen that follows USB Drive)
  TEST_ASSERT_EQUAL(R::Status::Ok, R::wifi_acquire());
}

void test_bars_mapping() {
  TEST_ASSERT_EQUAL_INT(4, R::bars_from_rssi(-40));
  TEST_ASSERT_EQUAL_INT(3, R::bars_from_rssi(-60));
  TEST_ASSERT_EQUAL_INT(2, R::bars_from_rssi(-70));
  TEST_ASSERT_EQUAL_INT(1, R::bars_from_rssi(-80));
  TEST_ASSERT_EQUAL_INT(0, R::bars_from_rssi(-95));
}

void test_bars_from_scan_of_joined_ap() {
  TEST_ASSERT_EQUAL_INT_MESSAGE(-1, R::wifi_bars(), "off");
  R::wifi_acquire();
  TEST_ASSERT_EQUAL_INT_MESSAGE(-1, R::wifi_bars(), "on, not joined");
  H::net_set_aps({ap("far", -85), ap("home", -50), ap("home2", -72)});
  TEST_ASSERT_TRUE(R::join("home", "pw", 1000));  // join scans first: SSID unseen
  TEST_ASSERT_EQUAL_INT(4, R::wifi_bars());
  hal::net::Ap tmp[8];
  H::net_set_aps({ap("home", -80)});
  R::scan(tmp, 8);  // a fresh scan updates the level
  TEST_ASSERT_EQUAL_INT(1, R::wifi_bars());
  H::net_set_aps({ap("other", -30)});
  R::scan(tmp, 8);  // joined AP not in this scan: keep the last known level
  TEST_ASSERT_EQUAL_INT(1, R::wifi_bars());
}

void test_failed_join_and_disconnect() {
  R::wifi_acquire();
  H::net_set_aps({ap("home", -50)});
  H::net_set_join_result(false);
  TEST_ASSERT_FALSE(R::join("home", "bad", 1000));
  TEST_ASSERT_EQUAL_INT(-1, R::wifi_bars());
  H::net_set_join_result(true);
  TEST_ASSERT_TRUE(R::join("home", "pw", 1000));
  TEST_ASSERT_EQUAL_INT(4, R::wifi_bars());
  R::disconnect();
  TEST_ASSERT_EQUAL_INT(-1, R::wifi_bars());
  TEST_ASSERT_TRUE(R::wifi_up());
}

void test_join_requires_radio_up() {
  TEST_ASSERT_FALSE(R::join("home", "pw", 1000));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_wifi_stays_on_when_set);
  RUN_TEST(test_wifi_refcount);
  RUN_TEST(test_ble_and_wifi_independent);
  RUN_TEST(test_ble_shared_holders);
  RUN_TEST(test_wifi_released_after_60s_idle);
  RUN_TEST(test_reacquire_during_linger_cancels_off);
  RUN_TEST(test_start_refused_under_heap_floor);
  RUN_TEST(test_usb_drive_forces_both_off);
  RUN_TEST(test_bars_mapping);
  RUN_TEST(test_bars_from_scan_of_joined_ap);
  RUN_TEST(test_failed_join_and_disconnect);
  RUN_TEST(test_join_requires_radio_up);
  return UNITY_END();
}
