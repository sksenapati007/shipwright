#include "hal/host/hooks.h"

namespace hal::host {
void display_reset();
void input_reset();
void power_reset();
void clock_reset();
void fs_reset();
void kv_reset();
void net_reset();
void ble_reset();
void ota_reset();
void usb_reset();
void imu_reset();

void reset_all() {
  display_reset();
  input_reset();
  power_reset();
  clock_reset();
  fs_reset();
  kv_reset();
  net_reset();
  ble_reset();
  ota_reset();
  usb_reset();
  imu_reset();
}
}  // namespace hal::host
