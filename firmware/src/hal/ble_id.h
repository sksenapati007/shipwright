// BLE extras that the frozen hal/ble.h does not carry (Phase 6B): the local identity and the advertising policy.
// Implemented next to hal::ble in hal/esp32/ble_esp32.cpp and hal/host/ble_host.cpp. Portable.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::ble {

// Advertising interval (plan power rules): at least 1 s while waiting for Harbor, so the radio duty cycle stays tiny.
constexpr uint32_t kAdvIntervalMinMs = 1000;
constexpr uint32_t kAdvIntervalMaxMs = 1200;

// The local Bluetooth MAC as "AA:BB:CC:DD:EE:FF" (17 characters + NUL, cap of at least 18; smaller writes ""). It is
// readable before start(): the screen needs the "Shipwright-XXXX" name (last two MAC bytes) to pass to start().
void local_id(char* out, size_t cap);

// Advertising interval actually configured by the last start(), in ms (0 when stopped). Lets a screen test the policy.
uint32_t adv_interval_ms();

}  // namespace hal::ble
