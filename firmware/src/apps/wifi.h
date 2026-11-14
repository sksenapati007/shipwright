// Wi-Fi app (plan Phase 5, task 5B): scan, join (on-screen keyboard for passwords), remember networks in sw_sec
// (sys/secrets), forget, and auto-join for the other network apps. Portable: hal/* and portable modules only.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace shell {
extern const ui::Screen wifi_screen;  // Home / Settings push this
}  // namespace shell

namespace wifi {

// Joins the strongest remembered network that is in range. The caller holds the radio (sys::radio::wifi_acquire).
// True when already joined or the join succeeded. Never logs credentials.
bool autojoin(uint32_t timeout_ms = 15000);
// SSID of the network joined through this module ("" when none; stale once the radio drops, see hal::net::joined).
const char* connected_ssid();

// ---- test hooks ----
enum class Phase : uint8_t { Scan, List, Password, Join, Forget };
Phase phase();
int count();                  // rows in the list
const char* ssid_at(int i);
int rssi_at(int i);           // dBm, 0 when out of range
bool saved_at(int i);
int selected();
const char* message();
void reset();                 // forget module state (tests)

}  // namespace wifi
}  // namespace apps
