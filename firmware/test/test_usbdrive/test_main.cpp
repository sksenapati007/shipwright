// test_usbdrive (Phase 2, task 2F): scripted host HAL. Confirm required; radios off and fs unmounted before
// msc_start; Back, eject, 180 s suspend and error each stop and restart; start failure remounts and shows an error.
#include <setjmp.h>
#include <string.h>
#include <unity.h>

#include "apps/transfer.h"
#include "apps/usbdrive.h"
#include "ui/dl.h"
#include "ui/dl_render.h"
#include "hal/host/hooks.h"
#include "hal/host/usb_host_hooks.h"

using apps::Transfer;
using apps::UsbDrive;
using input::Key;
namespace H = hal::host;

static jmp_buf g_jb;
static void stop_hook() { longjmp(g_jb, 1); }

static const char* g_sd = "/tmp/sw_test_usbdrive_sd";

void setUp() {
  H::reset_all();
  system("mkdir -p /tmp/sw_test_usbdrive_sd");
  H::fs_set_root(g_sd);
  hal::fs::mount();
  H::usb_set_stop_hook(stop_hook);
}
void tearDown() {}

// Runs fn; true when it ended in msc_stop_and_restart (the noreturn call).
template <class F>
static bool stops(F fn) {
  if (setjmp(g_jb) == 0) {
    fn();
    return false;
  }
  return true;
}

static UsbDrive open_active() {
  UsbDrive d;
  d.enter();
  d.key(Key::Ok, false);
  return d;
}

// Builds a screen's display list and renders it, as the shell screens do.
template <class T>
static void render_of(const T& screen, uint8_t* fb) {
  ui::DisplayList dl;
  TEST_ASSERT_TRUE(dl.alloc());
  screen.build(dl);
  TEST_ASSERT_FALSE(dl.overflowed());
  ui::render(dl, fb);
  dl.release();
}

void test_confirm_required() {
  UsbDrive d;
  d.enter();
  TEST_ASSERT_EQUAL(UsbDrive::Phase::Confirm, d.phase());
  d.key(Key::Next, false);
  d.key(Key::Left, false);
  d.tick();
  TEST_ASSERT_EQUAL_INT(0, H::usb_start_count());
  TEST_ASSERT_TRUE(hal::fs::mounted());
  TEST_ASSERT_EQUAL(UsbDrive::Result::Close, d.key(Key::Back, false));
  TEST_ASSERT_EQUAL_INT(0, H::usb_start_count());
  TEST_ASSERT_EQUAL_INT(0, H::usb_stop_count());
}

void test_radios_released_and_fs_unmounted_before_start() {
  hal::net::wifi_on();
  TEST_ASSERT_TRUE(hal::net::join("ap", "pw", 1000));
  hal::ble::start("n", 123456, nullptr, nullptr);
  TEST_ASSERT_TRUE(hal::ble::send((const uint8_t*)"x", 1) == false);  // no link yet: just exercising the stub
  H::ble_set_connected(true);
  uint8_t b = 1;
  TEST_ASSERT_TRUE(hal::ble::send(&b, 1));
  UsbDrive d = open_active();
  TEST_ASSERT_EQUAL(UsbDrive::Phase::Active, d.phase());
  TEST_ASSERT_EQUAL_INT(1, H::usb_start_count());
  TEST_ASSERT_FALSE(H::usb_start_saw_fs_mounted());
  TEST_ASSERT_FALSE(H::usb_start_saw_wifi_joined());
  TEST_ASSERT_FALSE(hal::net::joined());
  TEST_ASSERT_FALSE(hal::ble::send(&b, 1));  // ble stopped
  TEST_ASSERT_FALSE(hal::fs::mounted());
}

void test_back_stops() {
  UsbDrive d = open_active();
  TEST_ASSERT_TRUE(stops([&] { d.key(Key::Back, false); }));
  TEST_ASSERT_EQUAL_INT(1, H::usb_stop_count());
}

void test_eject_stops() {
  UsbDrive d = open_active();
  H::usb_set_state(hal::usb::Msc::Connected);
  d.tick();
  TEST_ASSERT_EQUAL_INT(0, H::usb_stop_count());
  H::usb_set_state(hal::usb::Msc::Ejected);
  TEST_ASSERT_TRUE(stops([&] { d.tick(); }));
  TEST_ASSERT_EQUAL_INT(1, H::usb_stop_count());
}

void test_error_stops() {
  UsbDrive d = open_active();
  H::usb_set_state(hal::usb::Msc::Error);
  TEST_ASSERT_TRUE(stops([&] { d.tick(); }));
  TEST_ASSERT_EQUAL_INT(1, H::usb_stop_count());
}

void test_suspend_180s_stops() {
  UsbDrive d = open_active();
  H::usb_set_host_suspended(true);
  d.tick();
  H::advance_ms(179999);
  TEST_ASSERT_FALSE(stops([&] { d.tick(); }));
  H::advance_ms(1);
  TEST_ASSERT_TRUE(stops([&] { d.tick(); }));
  TEST_ASSERT_EQUAL_INT(1, H::usb_stop_count());
}

void test_suspend_resets_when_host_wakes() {
  UsbDrive d = open_active();
  H::usb_set_host_suspended(true);
  d.tick();
  H::advance_ms(100000);
  d.tick();
  H::usb_set_host_suspended(false);
  d.tick();
  H::usb_set_host_suspended(true);
  d.tick();
  H::advance_ms(100000);
  TEST_ASSERT_FALSE(stops([&] { d.tick(); }));
  H::advance_ms(80000);
  TEST_ASSERT_TRUE(stops([&] { d.tick(); }));
}

void test_start_failure_remounts_and_shows_error() {
  H::usb_fail_next_start(true);
  UsbDrive d;
  d.enter();
  TEST_ASSERT_EQUAL(UsbDrive::Result::Stay, d.key(Key::Ok, false));
  TEST_ASSERT_EQUAL(UsbDrive::Phase::Failed, d.phase());
  TEST_ASSERT_EQUAL_INT(1, H::usb_start_count());
  TEST_ASSERT_FALSE(H::usb_start_saw_fs_mounted());
  TEST_ASSERT_TRUE(hal::fs::mounted());
  TEST_ASSERT_EQUAL_INT(0, H::usb_stop_count());
  // the error screen draws something different from the confirm screen
  static uint8_t a[48000], b[48000];
  UsbDrive c;
  c.enter();
  render_of(d, a);
  render_of(c, b);
  TEST_ASSERT_TRUE(memcmp(a, b, sizeof a) != 0);
  TEST_ASSERT_EQUAL(UsbDrive::Result::Close, d.key(Key::Back, false));
}

static int dark_pixels(const uint8_t* fb) {
  int dark = 0;
  for (size_t i = 0; i < 48000; i++) dark += (fb[i] != 0xFF);
  return dark;
}

void test_draw_each_phase_not_blank() {
  static uint8_t fb[48000];
  UsbDrive d;
  d.enter();
  render_of(d, fb);
  TEST_ASSERT_GREATER_THAN(100, dark_pixels(fb));
  d.key(Key::Ok, false);
  render_of(d, fb);
  TEST_ASSERT_GREATER_THAN(100, dark_pixels(fb));
}

void test_transfer_menu() {
  Transfer m;
  m.enter();
  TEST_ASSERT_EQUAL_INT(0, m.selected());
  TEST_ASSERT_EQUAL(Transfer::Action::OpenUsbDrive, m.key(Key::Ok, false));
  m.key(Key::Next, false);
  TEST_ASSERT_EQUAL_INT(1, m.selected());
  TEST_ASSERT_EQUAL(Transfer::Action::Stay, m.key(Key::Ok, false));  // not available yet
  m.key(Key::Next, false);
  TEST_ASSERT_EQUAL_INT(0, m.selected());
  m.key(Key::Prev, false);
  TEST_ASSERT_EQUAL_INT(1, m.selected());
  TEST_ASSERT_EQUAL(Transfer::Action::Back, m.key(Key::Back, false));
  static uint8_t fb[48000];
  render_of(m, fb);
  TEST_ASSERT_GREATER_THAN(100, dark_pixels(fb));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_confirm_required);
  RUN_TEST(test_radios_released_and_fs_unmounted_before_start);
  RUN_TEST(test_back_stops);
  RUN_TEST(test_eject_stops);
  RUN_TEST(test_error_stops);
  RUN_TEST(test_suspend_180s_stops);
  RUN_TEST(test_suspend_resets_when_host_wakes);
  RUN_TEST(test_start_failure_remounts_and_shows_error);
  RUN_TEST(test_draw_each_phase_not_blank);
  RUN_TEST(test_transfer_menu);
  return UNITY_END();
}
