// Radio manager (plan 1.7): two independent reference counts, Wi-Fi and BLE. Neither tears the other down.
//  - A start is refused with LowMemory when internal free heap is under budget::INTERNAL_FREE_FLOOR.
//  - Wi-Fi stays up for kIdleOffMs after its last release (so a quick re-open does not restart the stack), then
//    tick() turns it off. BLE stops at once when its last holder releases.
//  - USB Drive calls force_all_off().
// Also the one place the status bar asks about Wi-Fi: wifi_bars() derives the signal level from the RSSI of the
// joined AP found in the last scan (the frozen hal::net has no "RSSI of the link" call).
// Portable: only HAL headers.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "hal/ble.h"
#include "hal/net.h"

namespace sys {
namespace radio {

constexpr uint32_t kIdleOffMs = 60000;

enum class Status : uint8_t { Ok, LowMemory, StartFailed, Blocked };  // Blocked: safe mode or very low battery
const char* message(Status s);  // "" for Ok, otherwise a user-facing line ("Low memory")

void reset();  // forget all state (tests; the HAL is reset separately)

// ---- Wi-Fi ----
Status wifi_acquire();
void wifi_release();
int wifi_refs();
bool wifi_up();  // the stack is on (held or lingering)

// Scan through the HAL and remember the result for wifi_bars(). Requires the radio to be up.
int scan(hal::net::Ap* out, int max);
// Join; scans first when the SSID is not in the last scan so the signal level is known.
bool join(const char* ssid, const char* psk, uint32_t timeout_ms);
void disconnect();  // joined link dropped, radio stays up

// Signal level 0..4 of the joined AP, or -1 when Wi-Fi is off or not joined. Joined with no scan data: 2.
int wifi_bars();
int bars_from_rssi(int rssi_dbm);

// ---- BLE ----
Status ble_acquire(const char* name, uint32_t passkey, hal::ble::Rx rx, void (*conn)(bool up));
void ble_release();
int ble_refs();
bool ble_up();

// ---- policy ----
// Settings > Wi-Fi stays on (wifi.stay_on, default on): while true, idle Wi-Fi is not turned off by tick(); it still
// goes off on deep sleep (sleep_now) and with force_all_off().
void set_stay_on(bool on);
void tick();           // call from the main loop: turns idle Wi-Fi off after kIdleOffMs
void force_all_off();  // USB Drive: both radios off, all holds dropped

}  // namespace radio
}  // namespace sys
