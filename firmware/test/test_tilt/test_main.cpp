// test_tilt (phase 9.3, T1): the pure tilt detector (one tilt = one page, noise ignored, continuous value) and the
// service that owns the IMU power (asleep unless held, sleeps on release and shutdown, inert without the chip).
#include <climits>
#include <math.h>
#include <stdlib.h>
#include <unity.h>

#include "hal/clock.h"
#include "hal/host/hooks.h"
#include "hal/imu.h"
#include "sys/tilt.h"

namespace H = hal::host;
using sys::tilt::Detector;
using sys::tilt::Gesture;
namespace S = sys::tilt::service;

namespace {
constexpr float kDeg = 3.14159265f / 180.0f;
uint32_t g_t = 0;

// Portrait, screen tilted back 30 degrees (pitch), rolled `lat` degrees about the long axis.
void pose(float lat, float pitch, float* a) {
  const float c = cosf(lat * kDeg);
  a[0] = sinf(lat * kDeg);
  a[1] = c * sinf(pitch * kDeg);
  a[2] = c * cosf(pitch * kDeg);
}
Gesture feed(Detector& d, float lat, float pitch = 30) {
  float a[3];
  pose(lat, pitch, a);
  g_t += 40;
  return d.feed(a[0], a[1], a[2], g_t);
}
// Holds `lat` for ms; returns the number of gestures (Next minus nothing: counts all) and the last one.
int hold(Detector& d, float lat, uint32_t ms, Gesture* last = nullptr) {
  int n = 0;
  for (uint32_t t = 0; t < ms; t += 40) {
    const Gesture g = feed(d, lat);
    if (g != Gesture::None) {
      n++;
      if (last) *last = g;
    }
  }
  return n;
}
// Linear ramp from a to b over ms.
int ramp(Detector& d, float a, float b, uint32_t ms, Gesture* last = nullptr, uint32_t settle = 240) {
  int n = 0;
  const int steps = (int)(ms / 40);
  for (int i = 1; i <= steps; i++) {
    const Gesture g = feed(d, a + (b - a) * (float)i / (float)steps);
    if (g != Gesture::None) {
      n++;
      if (last) *last = g;
    }
  }
  if (settle) n += hold(d, b, settle, last);  // the low-pass filter lags the ramp end
  return n;
}
}  // namespace

void setUp() {
  H::reset_all();
  S::reset_for_test();
  g_t = 1000;
}
void tearDown() {}

void test_tilt_right_fires_next_once() {
  Detector d;
  hold(d, 0, 400);
  Gesture g = Gesture::None;
  TEST_ASSERT_EQUAL(1, ramp(d, 0, 40, 300, &g));
  TEST_ASSERT_EQUAL((int)Gesture::Next, (int)g);
  TEST_ASSERT_EQUAL(0, hold(d, 40, 3000));  // held far over: no second page
}

void test_tilt_left_fires_prev() {
  Detector d;
  hold(d, 0, 400);
  Gesture g = Gesture::None;
  TEST_ASSERT_EQUAL(1, ramp(d, 0, -40, 300, &g));
  TEST_ASSERT_EQUAL((int)Gesture::Prev, (int)g);
}

void test_small_tilt_below_threshold_is_ignored() {
  Detector d;
  hold(d, 0, 400);
  TEST_ASSERT_EQUAL(0, ramp(d, 0, 18, 300));
  TEST_ASSERT_EQUAL(0, hold(d, 18, 2000));
}

void test_no_double_fire_and_rearm_only_near_rest() {
  Detector d;
  hold(d, 0, 400);
  TEST_ASSERT_EQUAL(1, ramp(d, 0, 40, 200));
  // Back part of the way (still outside the rearm band), then over again: not re-armed, no event.
  ramp(d, 40, 20, 400);
  TEST_ASSERT_EQUAL(0, ramp(d, 20, 40, 400));
  TEST_ASSERT_FALSE(d.armed());
  // Full return to rest re-arms (after the cooldown) and the next tilt fires again.
  ramp(d, 40, 0, 400);
  hold(d, 0, 800);
  TEST_ASSERT_TRUE(d.armed());
  TEST_ASSERT_EQUAL(1, ramp(d, 0, 40, 300));
}

void test_recapture_after_a_fire_when_settling_below_threshold() {
  Detector d;
  hold(d, 0, 400);
  TEST_ASSERT_EQUAL(1, ramp(d, 0, 35, 200));
  ramp(d, 35, 16, 400);
  TEST_ASSERT_EQUAL(0, hold(d, 16, 4000));  // steady new pose: becomes the rest and re-arms
  TEST_ASSERT_TRUE(d.armed());
  TEST_ASSERT_EQUAL(1, ramp(d, 16, 50, 250));  // deliberate further tilt: exactly one page
  ramp(d, 50, 16, 400);
  hold(d, 16, 1000);
  TEST_ASSERT_EQUAL(0, ramp(d, 16, 0, 400));  // return toward the old rest: no opposite page
  TEST_ASSERT_EQUAL(0, hold(d, 0, 1000));
}

void test_cooldown_blocks_a_quick_second_tilt() {
  Detector d;
  hold(d, 0, 400);
  TEST_ASSERT_EQUAL(1, ramp(d, 0, 40, 120, nullptr, 80));
  // Snap back and over to the other side inside 600 ms of the first event.
  int n = ramp(d, 40, 0, 80, nullptr, 0);
  n += ramp(d, 0, -40, 80, nullptr, 0);
  TEST_ASSERT_EQUAL(0, n);
  // After the cooldown a fresh quick tilt to the left fires once (a pose held over since before is a slow lean).
  TEST_ASSERT_EQUAL(0, hold(d, 0, 1200));
  TEST_ASSERT_EQUAL(1, ramp(d, 0, -40, 200));
}

void test_rest_pose_is_the_start_pose_not_level() {
  // The reader holds the device already rolled 15 degrees: rest is that pose, so +18 from it is needed.
  Detector d;
  hold(d, 15, 400);
  TEST_ASSERT_EQUAL(0, ramp(d, 15, 30, 300));  // 15 deg from rest
  Detector e;
  hold(e, 15, 400);
  Gesture g = Gesture::None;
  TEST_ASSERT_EQUAL(1, ramp(e, 15, 50, 300, &g));  // 35 deg from rest
  TEST_ASSERT_EQUAL((int)Gesture::Next, (int)g);
}

void test_rest_recapture_after_a_steady_new_pose() {
  Detector d;
  hold(d, 0, 400);
  TEST_ASSERT_EQUAL(0, ramp(d, 0, 40, 6000));  // a slow lean (under ~11 deg/s) is a posture change, not a gesture
  hold(d, 40, 3600);  // user settled into the new posture: it becomes the rest pose (>= 3 s)
  TEST_ASSERT_TRUE(d.armed());
  TEST_ASSERT_TRUE(fabsf(d.lateral_deg()) < 3.0f);
  Gesture g = Gesture::None;
  TEST_ASSERT_EQUAL(1, ramp(d, 40, 75, 300, &g));  // 35 from the new rest
  TEST_ASSERT_EQUAL((int)Gesture::Next, (int)g);
}

void test_tilt_hold_long_and_return_is_exactly_one_gesture() {
  Detector d;
  hold(d, 0, 400);
  int n = ramp(d, 0, 35, 300);
  n += hold(d, 35, 4000);  // reading while the page refreshes: the held pose must not become the rest
  n += ramp(d, 35, 0, 300);
  n += hold(d, 0, 1000);
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_TRUE(d.armed());
}

void test_slow_lean_and_back_is_no_gesture() {
  Detector d;
  hold(d, 0, 400);
  int n = ramp(d, 0, 30, 5000);
  n += hold(d, 30, 500);
  n += ramp(d, 30, 0, 5000);
  n += hold(d, 0, 1000);
  TEST_ASSERT_EQUAL(0, n);
}

void test_recenter_makes_next_sample_the_rest() {
  Detector d;
  hold(d, 0, 400);
  d.recenter();
  hold(d, 20, 400);  // 20 from the old rest, but the new rest is the first sample after recenter
  TEST_ASSERT_TRUE(fabsf(d.lateral_deg()) < 3.0f);
}

void test_noise_is_ignored() {
  Detector d;
  hold(d, 0, 400);
  srand(7);
  int n = 0;
  for (int i = 0; i < 500; i++) {
    const float noise = ((float)(rand() % 2001) / 1000.0f - 1.0f) * 6.0f;  // +-6 degrees
    n += feed(d, noise) != Gesture::None;
  }
  TEST_ASSERT_EQUAL(0, n);
}

void test_walking_jitter_is_ignored() {
  Detector d;
  hold(d, 0, 400);
  int n = 0;
  for (int i = 0; i < 400; i++) {  // 2 Hz sway of +-20 degrees with a pitch bob, 16 s
    const float ph = 2.0f * 3.14159265f * 2.0f * (float)i * 0.04f;
    n += feed(d, 20.0f * sinf(ph), 30.0f + 10.0f * sinf(ph * 1.7f)) != Gesture::None;
  }
  TEST_ASSERT_EQUAL(0, n);
}

void test_single_sample_spike_and_shake_are_ignored() {
  Detector d;
  hold(d, 0, 400);
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)feed(d, 70));
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)feed(d, 0));
  // A hard shake (|a| far from 1 g) is not a reading at all.
  g_t += 40;
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)d.feed(2.5f, 0, 0, g_t));
  g_t += 40;
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)d.feed(2.5f, 0, 0, g_t));
  TEST_ASSERT_EQUAL(0, hold(d, 0, 400));
}

void test_pitch_nod_does_not_turn_pages() {
  Detector d;
  hold(d, 0, 400);
  int n = 0;
  for (int i = 1; i <= 15; i++) n += feed(d, 0, 30 + 3.0f * (float)i) != Gesture::None;  // nod 45 degrees
  TEST_ASSERT_EQUAL(0, n);
}

void test_continuous_dead_zone_and_clamp() {
  Detector d;
  hold(d, 0, 400);
  hold(d, 4, 600);  // inside the 6 degree dead zone
  TEST_ASSERT_EQUAL_FLOAT(0.0f, d.x());
  hold(d, 18, 800);  // (18-6)/(30-6) = 0.5; filter has settled
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 0.5f, d.x());
  hold(d, 60, 800);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, d.x());
  hold(d, -60, 800);
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, d.x());
}

void test_continuous_pitch_axis_is_independent() {
  sys::tilt::Config c;
  c.auto_rest = false;
  Detector d(c);
  for (int i = 0; i < 20; i++) feed(d, 0, 30);
  for (int i = 0; i < 40; i++) feed(d, 0, 48);  // pitch +18
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 0.5f, d.y());
  TEST_ASSERT_EQUAL_FLOAT(0.0f, d.x());
}

void test_steady_hold_keeps_value_without_auto_rest() {
  sys::tilt::Config c;
  c.auto_rest = false;  // what a ship holding the IMU gets
  Detector d(c);
  for (int i = 0; i < 20; i++) feed(d, 0);
  for (int i = 0; i < 400; i++) feed(d, 20);  // 16 s of a steady tilt
  TEST_ASSERT_TRUE(d.x() > 0.4f);
}

// ---- service ----

static void run_ms(uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 10) {
    H::advance_ms(10);
    S::tick();
  }
}
static void set_lat(float lat) {
  float a[3];
  pose(lat, 30, a);
  H::imu_set_accel(a[0], a[1], a[2]);
}

void test_service_imu_asleep_without_a_holder() {
  TEST_ASSERT_FALSE(H::imu_is_awake());
  run_ms(500);
  TEST_ASSERT_FALSE(H::imu_is_awake());
  TEST_ASSERT_EQUAL(0, H::imu_start_count());
  TEST_ASSERT_FALSE(S::active());
}

void test_service_wakes_on_hold_and_sleeps_on_last_release() {
  TEST_ASSERT_TRUE(S::hold(S::Holder::Reader));
  TEST_ASSERT_TRUE(H::imu_is_awake());
  TEST_ASSERT_TRUE(S::hold(S::Holder::Ship));
  TEST_ASSERT_EQUAL(1, H::imu_start_count());
  S::release(S::Holder::Reader);
  TEST_ASSERT_TRUE(H::imu_is_awake());  // the ship still holds it
  S::release(S::Holder::Ship);
  TEST_ASSERT_FALSE(H::imu_is_awake());
  TEST_ASSERT_EQUAL(1, H::imu_stop_count());
  S::release(S::Holder::Ship);  // idempotent
  TEST_ASSERT_EQUAL(1, H::imu_stop_count());
}

void test_service_turns_a_tilt_into_one_page_gesture() {
  set_lat(0);
  S::hold(S::Holder::Reader);
  run_ms(600);
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)S::take_gesture());
  set_lat(40);
  run_ms(400);
  TEST_ASSERT_EQUAL((int)Gesture::Next, (int)S::take_gesture());
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)S::take_gesture());
  run_ms(3000);
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)S::take_gesture());
}

void test_service_samples_about_25_hz() {
  // Count reads through the detector: after 1 s held, a 90 degree jump must not have been seen between ticks faster
  // than the period. Indirect check: tick() every 10 ms still yields a response only once the filter settles.
  set_lat(0);
  S::hold(S::Holder::Reader);
  run_ms(400);
  set_lat(40);
  run_ms(40);  // one sample: filtered 16 degrees, no event yet
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)S::take_gesture());
}

void test_service_continuous_value_and_ship_mode() {
  set_lat(0);
  S::hold(S::Holder::Ship);
  run_ms(600);
  TEST_ASSERT_FALSE(S::detector().config().auto_rest);
  set_lat(60);
  run_ms(800);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, S::x());
  S::release(S::Holder::Ship);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, S::x());
}

void test_service_shutdown_sleeps_the_imu_for_deep_sleep() {
  S::hold(S::Holder::Reader);
  S::hold(S::Holder::Ship);
  TEST_ASSERT_TRUE(H::imu_is_awake());
  S::shutdown();
  TEST_ASSERT_FALSE(H::imu_is_awake());
  TEST_ASSERT_FALSE(S::active());
  run_ms(200);
  TEST_ASSERT_FALSE(H::imu_is_awake());
}

void test_service_absent_imu_is_inert() {
  H::imu_set_present(false);
  TEST_ASSERT_FALSE(S::available());
  TEST_ASSERT_FALSE(S::hold(S::Holder::Reader));
  TEST_ASSERT_FALSE(S::active());
  run_ms(500);
  TEST_ASSERT_EQUAL((int)Gesture::None, (int)S::take_gesture());
  TEST_ASSERT_EQUAL_FLOAT(0.0f, S::x());
  TEST_ASSERT_FALSE(H::imu_is_awake());
  S::release(S::Holder::Reader);
  S::shutdown();
}

void test_hal_read_only_while_awake() {
  float a, b, c;
  TEST_ASSERT_FALSE(hal::imu::read(a, b, c));
  hal::imu::start(25);
  TEST_ASSERT_TRUE(hal::imu::read(a, b, c));
  hal::imu::stop();
  TEST_ASSERT_FALSE(hal::imu::read(a, b, c));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_tilt_right_fires_next_once);
  RUN_TEST(test_tilt_left_fires_prev);
  RUN_TEST(test_small_tilt_below_threshold_is_ignored);
  RUN_TEST(test_no_double_fire_and_rearm_only_near_rest);
  RUN_TEST(test_recapture_after_a_fire_when_settling_below_threshold);
  RUN_TEST(test_cooldown_blocks_a_quick_second_tilt);
  RUN_TEST(test_rest_pose_is_the_start_pose_not_level);
  RUN_TEST(test_rest_recapture_after_a_steady_new_pose);
  RUN_TEST(test_tilt_hold_long_and_return_is_exactly_one_gesture);
  RUN_TEST(test_slow_lean_and_back_is_no_gesture);
  RUN_TEST(test_recenter_makes_next_sample_the_rest);
  RUN_TEST(test_noise_is_ignored);
  RUN_TEST(test_walking_jitter_is_ignored);
  RUN_TEST(test_single_sample_spike_and_shake_are_ignored);
  RUN_TEST(test_pitch_nod_does_not_turn_pages);
  RUN_TEST(test_continuous_dead_zone_and_clamp);
  RUN_TEST(test_continuous_pitch_axis_is_independent);
  RUN_TEST(test_steady_hold_keeps_value_without_auto_rest);
  RUN_TEST(test_service_imu_asleep_without_a_holder);
  RUN_TEST(test_service_wakes_on_hold_and_sleeps_on_last_release);
  RUN_TEST(test_service_turns_a_tilt_into_one_page_gesture);
  RUN_TEST(test_service_samples_about_25_hz);
  RUN_TEST(test_service_continuous_value_and_ship_mode);
  RUN_TEST(test_service_shutdown_sleeps_the_imu_for_deep_sleep);
  RUN_TEST(test_service_absent_imu_is_inert);
  RUN_TEST(test_hal_read_only_while_awake);
  return UNITY_END();
}
