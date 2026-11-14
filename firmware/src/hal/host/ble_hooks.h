// Extra host hooks for hal::ble (6B), kept apart from hooks.h. Host only.
#pragma once
#include <stdint.h>

namespace hal::host {
void ble_set_mac(const char* mac);  // "AA:BB:CC:DD:EE:FF"; default "02:00:00:00:A1:B2"
int ble_start_count();              // successful hal::ble::start() calls since ble_reset()
int ble_stop_count();               // hal::ble::stop() calls since ble_reset()
void ble_set_start_ok(bool ok);     // false: start() fails (StartFailed)
// Unpaired-link model (device drops a link not authenticated within budget::BLE_AUTH_TIMEOUT_MS):
void ble_connect_unauthenticated();  // a central connects but has not paired; conn(true) is NOT fired
void ble_authenticate();             // pairing completes: conn(true) fires, send() works
void ble_advance_ms(uint32_t ms);    // virtual time; an unauthenticated link older than the timeout is dropped
bool ble_link_present();             // a central is connected (authenticated or not)
int ble_unauth_drops();              // links dropped for not authenticating since ble_reset()
}  // namespace hal::host
