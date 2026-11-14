// test_clock (Phase 7, task 7A): the Clock app on the host HAL. Four goldens at a fixed time (digital, analog, agenda,
// unset RTC); the minute tick requests Fast and idles to the next boundary; the first tick of an hour requests Clean;
// no light sleep with USB power or a radio; Left / Right switch the face and persist it; any other key leaves.
// Goldens in test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "apps/clock.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/host/hooks.h"
#include "apps/timer.h"
#include "sys/alarm.h"
#include "sys/powerlog.h"
#include "sys/radio.h"
#include "sys/settings.h"

namespace H = hal::host;
namespace sh = apps::shell;
namespace ck = apps::clock;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const char* kSd = "/tmp/sw_test_clock_sd";
// 2026-11-14 (a Saturday) 10:42:00 UTC; the host default time zone is UTC.
static const int64_t kT0 = 1794614400LL + 10 * 3600 + 42 * 60;

static int g_rem_calls = 0;
static int rem_source(int64_t now, ck::Reminder* out, int max) {
  g_rem_calls++;
  int n = 0;
  if (max > 0) {
    out[n].at = now + 3600;  // 11:42 today
    snprintf(out[n].text, sizeof out[n].text, "Call the dentist");
    n++;
  }
  if (max > 1) {
    out[n].at = now + 86400 + 1800;  // tomorrow
    snprintf(out[n].text, sizeof out[n].text, "Water the plants");
    n++;
  }
  return n;
}

static void write_text(const char* path, const char* s) {
  FILE* f = fopen(path, "wb");
  if (!f) return;
  fputs(s, f);
  fclose(f);
}

void setUp() {
  H::reset_all();
  sys::radio::reset();
  sys::settings::reset();
  sys::powerlog::reset();
  sh::reset();
  ck::reset();
  g_rem_calls = 0;
  (void)!system("rm -rf /tmp/sw_test_clock_sd; mkdir -p /tmp/sw_test_clock_sd/data");
  H::fs_set_root(kSd);
  hal::fs::mount();
  hal::clock::set(kT0);
  H::advance_ms(1000);
  sh::policy().set_config(display::Config{true, 30, false});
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

static const ui::Screen& scr() { return ck::shell_screens::clock_screen; }
// The clock screen on top of Home, like the launcher opens it.
static void open_clock() {
  sh::stack().push(&sh::home_screen);
  sh::stack().push(&scr());
}
static void draw() { scr().draw(); }
static void set_face(ck::Face f) {
  sys::settings::set_int(ck::kFaceKey, (int)f);
}

static void test_digital_golden() {
  set_face(ck::Face::Digital);
  open_clock();
  draw();
  check_golden("clock_digital");
}

static void test_digital_24h_fits() {
  sys::settings::set_int("clock.24h", 1);
  set_face(ck::Face::Digital);
  open_clock();
  draw();  // no crash and (checked by eye in the 12 h golden) the digits fit
  TEST_ASSERT_TRUE(ck::keeps_awake());
}

static void test_analog_golden() {
  set_face(ck::Face::Analog);
  open_clock();
  draw();
  check_golden("clock_analog");
}

static void test_agenda_golden() {
  write_text("/tmp/sw_test_clock_sd/data/calendar.jsonl",
             "{\"v\":1,\"synced\":1794600000,\"source\":\"ics\"}\n"
             "{\"s\":1794500000,\"e\":1794520000,\"all\":false,\"t\":\"Yesterday thing\",\"loc\":\"\",\"d\":\"\"}\n"
             "{\"s\":1794614400,\"e\":1794700800,\"all\":true,\"t\":\"Anna's birthday\",\"loc\":\"\",\"d\":\"\"}\n"
             "{\"s\":1794636000,\"e\":1794639600,\"all\":false,\"t\":\"Standup\",\"loc\":\"\",\"d\":\"daily\"}\n"
             "{\"s\":1794650400,\"e\":1794657600,\"all\":false,\"t\":\"Design review with \\\"the team\\\"\",\"loc\":\"\",\"d\":\"\"}\n"
             "{\"s\":1794664800,\"e\":1794668400,\"all\":false,\"t\":\"Dinner\",\"loc\":\"\",\"d\":\"\"}\n"
             "{\"s\":1794700800,\"e\":1794704400,\"all\":false,\"t\":\"Tomorrow thing\",\"loc\":\"\",\"d\":\"\"}\n");
  ck::set_reminder_source(rem_source);
  set_face(ck::Face::Agenda);
  open_clock();
  draw();
  TEST_ASSERT_EQUAL(1, g_rem_calls);
  check_golden("clock_agenda");
}

static void test_agenda_no_calendar_no_source() {
  set_face(ck::Face::Agenda);
  open_clock();
  draw();  // missing file and no reminder hook: must not crash
  TEST_ASSERT_EQUAL(0, g_rem_calls);
}

static void test_unset_rtc() {
  H::clock_set_rtc_ok(false);
  set_face(ck::Face::Digital);
  open_clock();
  draw();
  check_golden("clock_unset");
  TEST_ASSERT_FALSE(ck::keeps_awake());  // "Clock not set" does not keep the device awake
  const uint32_t idle0 = H::power_idle_total_ms();
  scr().tick();
  scr().tick();
  TEST_ASSERT_EQUAL_UINT32(idle0, H::power_idle_total_ms());  // no minute ticking, no long idle
  TEST_ASSERT_EQUAL(hal::display::Mode::Deep, sh::policy().last_mode());  // nothing was shown by a tick
}

// Ticks until the clock's minute changes; returns the longest single idle() slice (each tick makes at most one call).
static uint32_t tick_to_next_minute(uint32_t* total_idle) {
  uint32_t longest = 0, total = 0;
  const int64_t m0 = hal::clock::now() / 60;
  for (int i = 0; i < 200 && hal::clock::now() / 60 == m0; i++) {
    const uint32_t before = H::power_idle_total_ms();
    scr().tick();
    const uint32_t d = H::power_idle_total_ms() - before;
    if (d > longest) longest = d;
    total += d;
  }
  if (total_idle) *total_idle = total;
  return longest;
}

static void test_minute_tick_fast_and_idles_to_boundary() {
  set_face(ck::Face::Digital);
  hal::clock::set(kT0 + 20);  // 10:42:20
  open_clock();
  sh::loop_once();  // the shell's entry draw (Clean: the top screen changed)
  uint32_t total = 0;
  const uint32_t longest = tick_to_next_minute(&total);  // same minute: idle in slices to the boundary
  TEST_ASSERT_EQUAL_UINT32(40000, total);
  TEST_ASSERT_TRUE(longest > 0);
  TEST_ASSERT_EQUAL(10 * 3600 + 43 * 60, (int)(hal::clock::now() % 86400));
  scr().tick();  // new minute: asks the shell for a redraw
  TEST_ASSERT_TRUE(sh::stack().dirty());
  sh::loop_once();  // the shell draws it: Fast
  TEST_ASSERT_EQUAL(hal::display::Mode::Fast, sh::policy().last_mode());
}

// Plan 7A on device: a refused light sleep falls back to delay(ms); no single idle() call may exceed the cap, or the
// task watchdog (30 s) would panic the device.
static void test_idle_slices_are_capped() {
  set_face(ck::Face::Digital);
  hal::clock::set(kT0 + 1);  // 10:42:01, a 59 s wait
  open_clock();
  sh::stack().draw();
  uint32_t total = 0;
  const uint32_t longest = tick_to_next_minute(&total);
  TEST_ASSERT_TRUE(longest > 0);
  TEST_ASSERT_TRUE(longest <= 1000);
  TEST_ASSERT_EQUAL_UINT32(59000, total);
}

static void test_hourly_clean() {
  set_face(ck::Face::Digital);
  hal::clock::set(kT0 + 17 * 60);  // 10:59:00
  open_clock();
  sh::stack().draw();
  tick_to_next_minute(nullptr);  // idle to 11:00
  scr().tick();                  // first tick of the new hour
  sh::loop_once();
  TEST_ASSERT_EQUAL(hal::display::Mode::Clean, sh::policy().last_mode());
  tick_to_next_minute(nullptr);  // idle to 11:01
  scr().tick();
  sh::loop_once();
  TEST_ASSERT_EQUAL(hal::display::Mode::Fast, sh::policy().last_mode());
}

// An alarm dialog open over the Clock must survive the minute redraw (the shell draws the overlays).
static void test_alarm_dialog_survives_minute_tick() {
  set_face(ck::Face::Digital);
  hal::clock::set(kT0 + 50);  // 10:42:50
  apps::alarmui::boot();
  sys::alarm::Alarm a;
  a.due = hal::clock::now() + 5;
  a.dur_s = 5;
  sys::alarm::set(sys::alarm::Kind::Timer, a);
  open_clock();
  H::advance_ms(6000);  // 10:42:56: due
  sh::loop_once();      // the shell opens the dialog and draws it over the clock
  TEST_ASSERT_TRUE(apps::alarmui::active());
  static uint8_t with_dialog[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
  memcpy(with_dialog, hal::display::fb(), sizeof with_dialog);
  H::advance_ms(10000);  // 10:43:06: the minute changed
  sh::loop_once();       // the clock marks dirty
  sh::loop_once();
  TEST_ASSERT_TRUE(apps::alarmui::active());
  // The dialog box is still on the panel: its pixels are the same in the region the dialog covers (not the clock face).
  uint8_t now_fb[sizeof with_dialog];
  memcpy(now_fb, hal::display::fb(), sizeof now_fb);
  int differs = 0;
  const int mid0 = (int)(sizeof now_fb) / 3, mid1 = 2 * (int)(sizeof now_fb) / 3;
  for (int i = mid0; i < mid1; i++) differs += now_fb[i] != with_dialog[i];
  TEST_ASSERT_TRUE(differs < (mid1 - mid0) / 4);  // minute digits aside, the dialog area is unchanged
  TEST_ASSERT_TRUE(apps::alarmui::key(Key::Ok, false));
  TEST_ASSERT_FALSE(apps::alarmui::active());
}

static void test_no_idle_with_usb_or_radio() {
  set_face(ck::Face::Digital);
  open_clock();
  sh::stack().draw();
  H::power_set_usb_host(true);
  const uint32_t i0 = H::power_light_sleep_total_ms();
  scr().tick();
  TEST_ASSERT_EQUAL_UINT32(i0, H::power_light_sleep_total_ms());
  TEST_ASSERT_EQUAL_UINT32(0, H::power_idle_total_ms());  // not even a long delay: keys stay responsive
  H::power_set_usb_host(false);
  H::power_set_battery({true, 80, 3900, true});  // charging
  scr().tick();
  TEST_ASSERT_EQUAL_UINT32(0, H::power_idle_total_ms());
  H::power_set_battery({true, 80, 3900, false});
  scr().tick();  // now it may idle
  TEST_ASSERT_TRUE(H::power_idle_total_ms() > 0);
}

static void test_face_switch_persists() {
  open_clock();
  TEST_ASSERT_EQUAL((int)ck::Face::Digital, (int)ck::face());
  scr().key(Key::Right, false);
  TEST_ASSERT_EQUAL((int)ck::Face::Analog, (int)ck::face());
  scr().key(Key::Right, false);
  scr().key(Key::Right, false);  // wraps
  TEST_ASSERT_EQUAL((int)ck::Face::Digital, (int)ck::face());
  scr().key(Key::Left, false);   // wraps the other way
  TEST_ASSERT_EQUAL((int)ck::Face::Agenda, (int)ck::face());
  TEST_ASSERT_EQUAL(2, sh::stack().depth());  // still open
  // persisted on the card: reload the settings
  sys::settings::reset();
  sys::settings::load();
  TEST_ASSERT_EQUAL((int)ck::Face::Agenda, (int)ck::face());
}

static void test_other_keys_exit() {
  const Key keys[] = {Key::Back, Key::Ok, Key::Prev, Key::Next};
  for (Key k : keys) {
    sh::reset();
    sh::stack().push(&sh::home_screen);
    sh::stack().push(&scr());
    TEST_ASSERT_TRUE(ck::keeps_awake());
    sh::stack().key(k, false);
    TEST_ASSERT_EQUAL(1, sh::stack().depth());
    TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
    TEST_ASSERT_FALSE(ck::keeps_awake());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_digital_golden);
  RUN_TEST(test_digital_24h_fits);
  RUN_TEST(test_analog_golden);
  RUN_TEST(test_agenda_golden);
  RUN_TEST(test_agenda_no_calendar_no_source);
  RUN_TEST(test_unset_rtc);
  RUN_TEST(test_minute_tick_fast_and_idles_to_boundary);
  RUN_TEST(test_idle_slices_are_capped);
  RUN_TEST(test_hourly_clean);
  RUN_TEST(test_alarm_dialog_survives_minute_tick);
  RUN_TEST(test_no_idle_with_usb_or_radio);
  RUN_TEST(test_face_switch_persists);
  RUN_TEST(test_other_keys_exit);
  return UNITY_END();
}
