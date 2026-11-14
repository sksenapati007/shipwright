// Extra host hooks for hal::ble (6B), kept apart from hooks.h. Host only.
#pragma once
#include <stdint.h>

namespace hal::host {
void ble_set_mac(const char* mac);  // "AA:BB:CC:DD:EE:FF"; default "02:00:00:00:A1:B2"
int ble_start_count();              // successful hal::ble::start() calls since ble_reset()
int ble_stop_count();               // hal::ble::stop() calls since ble_reset()
void ble_set_start_ok(bool ok);     // false: start() fails (StartFailed)
}  // namespace hal::host
