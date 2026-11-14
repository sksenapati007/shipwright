// Host IMU: a scripted constant acceleration; read() answers only while a client holds the sensor awake.
#include "hal/host/hooks.h"
#include "hal/imu.h"

namespace {
bool g_present = true;
bool g_awake = false;
float g_a[3] = {0, 0, 1};
int g_starts = 0, g_stops = 0;
}  // namespace

namespace hal::host {
void imu_reset() {
  g_present = true;
  g_awake = false;
  g_a[0] = 0;
  g_a[1] = 0;
  g_a[2] = 1;
  g_starts = g_stops = 0;
}
void imu_set_present(bool v) { g_present = v; }
void imu_set_accel(float ax, float ay, float az) {
  g_a[0] = ax;
  g_a[1] = ay;
  g_a[2] = az;
}
bool imu_is_awake() { return g_awake; }
int imu_start_count() { return g_starts; }
int imu_stop_count() { return g_stops; }
}  // namespace hal::host

namespace hal::imu {
bool present() { return g_present; }
bool start(uint16_t) {
  if (!g_present) return false;
  if (!g_awake) g_starts++;
  g_awake = true;
  return true;
}
void stop() {
  if (g_awake) g_stops++;
  g_awake = false;
}
bool read(float& ax, float& ay, float& az) {
  if (!g_present || !g_awake) return false;
  ax = g_a[0];
  ay = g_a[1];
  az = g_a[2];
  return true;
}
}  // namespace hal::imu
