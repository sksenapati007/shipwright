// Optional HAL: the 6-axis IMU (QMI8658 at I2C 0x6B on the X4 Classic, no interrupt line). It is not part of the frozen
// Phase 0 headers: boards without an IMU report present() == false and every call is inert. The IMU is asleep unless a
// caller holds it between start() and stop() (sys/tilt owns that).
#pragma once
#include <stdint.h>

namespace hal::imu {
bool present();               // chip answered WHO_AM_I (checked once, lazily); false = everything below is a no-op
bool start(uint16_t rate_hz); // wake and sample; false when absent or on I2C error
void stop();                  // back to hardware standby
// One acceleration sample in g, in the device frame. False when absent, asleep or on I2C error.
bool read(float& ax, float& ay, float& az);
}  // namespace hal::imu
