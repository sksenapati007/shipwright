// Device IMU HAL: wraps the SDK Imu driver (QMI8658 at 0x6B). The driver shares the board sensor I2C bus (SDA 39 /
// SCL 38) with the BM8563 RTC and the CW2017 gauge exactly like the Rtc and BatteryMonitor libraries do: each lib opens
// Wire with the same pins on first use, and every access is a short blocking transaction from the main loop only.
#include <Imu.h>

#include "hal/imu.h"

namespace {
freeink::Imu g_imu;
bool g_init = false;
bool g_awake = false;

void ensure() {
  if (g_init) return;
  g_init = true;
  if (!g_imu.begin()) return;  // absent or WHO_AM_I mismatch: present() stays false
  g_imu.sleep();               // never leave the sensor sampling until a client holds it
}
}  // namespace

namespace hal::imu {
bool present() {
  ensure();
  return g_imu.present();
}

// ponytail: the SDK driver fixes the output data rate, so rate_hz is advisory (the caller paces its reads);
// upgrade path: write the QMI8658 CTRL2 ODR bits for the requested rate.
bool start(uint16_t) {
  if (!present()) return false;
  if (g_awake) return true;
  g_awake = g_imu.wake();
  return g_awake;
}

void stop() {
  // Always reach standby, even when this boot never held the IMU: a warm reset can leave the chip sampling, and a cold
  // boot leaves it in its power-on state. ensure() runs begin() then sleep() once per boot.
  ensure();
  if (!g_imu.present()) return;
  g_imu.sleep();
  g_awake = false;
}

bool read(float& ax, float& ay, float& az) {
  if (!g_awake) return false;
  freeink::Imu::Sample s;
  if (!g_imu.read(s)) return false;
  ax = s.ax;
  ay = s.ay;
  az = s.az;
  return true;
}
}  // namespace hal::imu
