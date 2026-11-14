#include "sys/radio.h"

#include <string.h>

#include "budget.h"
#include "hal/clock.h"
#include "hal/power.h"
#include "sys/safemode.h"

namespace sys {
namespace radio {
namespace {
int g_wifi_refs = 0, g_ble_refs = 0;
bool g_wifi_on = false, g_ble_on = false;
uint32_t g_wifi_idle_since = 0;

constexpr int kMaxCache = 24;
hal::net::Ap g_scan[kMaxCache];
int g_scan_n = 0;
char g_joined_ssid[33] = "";
bool g_joined_known = false;  // g_joined_rssi is valid
int g_joined_rssi = 0;

bool heap_ok() { return hal::power::heap_free() >= budget::INTERNAL_FREE_FLOOR; }

void forget_link() {
  g_joined_ssid[0] = 0;
  g_joined_known = false;
}
void wifi_stop() {
  hal::net::wifi_off();
  g_wifi_on = false;
  g_scan_n = 0;
  forget_link();
}
void remember_rssi(const char* ssid) {
  // Keeps the last known level when the joined AP is missing from this scan.
  bool found = false;
  for (int i = 0; i < g_scan_n; i++)
    if (strcmp(g_scan[i].ssid, ssid) == 0 && (!found || g_scan[i].rssi > g_joined_rssi)) {
      g_joined_rssi = g_scan[i].rssi;
      found = true;
    }
  if (found) g_joined_known = true;
}
}  // namespace

const char* message(Status s) {
  switch (s) {
    case Status::Ok: return "";
    case Status::LowMemory: return "Low memory";
    case Status::Blocked: return "Radios off";
    default: return "Radio failed to start";
  }
}

void reset() {
  g_wifi_refs = g_ble_refs = 0;
  g_wifi_on = g_ble_on = false;
  g_wifi_idle_since = 0;
  g_scan_n = 0;
  forget_link();
}

Status wifi_acquire() {
  if (sys::safemode::radios_blocked()) return Status::Blocked;
  if (!g_wifi_on) {
    if (!heap_ok()) return Status::LowMemory;
    if (!hal::net::wifi_on()) return Status::StartFailed;
    g_wifi_on = true;
  }
  g_wifi_refs++;
  return Status::Ok;
}
void wifi_release() {
  if (g_wifi_refs <= 0) return;
  if (--g_wifi_refs == 0) g_wifi_idle_since = hal::clock::millis();
}
int wifi_refs() { return g_wifi_refs; }
bool wifi_up() { return g_wifi_on; }

int scan(hal::net::Ap* out, int max) {
  if (!g_wifi_on || !out || max <= 0) return 0;
  int n = hal::net::scan(out, max);
  if (n < 0) n = 0;
  g_scan_n = n < kMaxCache ? n : kMaxCache;
  memcpy(g_scan, out, sizeof(hal::net::Ap) * g_scan_n);
  if (g_joined_ssid[0]) remember_rssi(g_joined_ssid);
  return n;
}

bool join(const char* ssid, const char* psk, uint32_t timeout_ms) {
  if (!g_wifi_on || !ssid || !ssid[0] || strlen(ssid) > 32) return false;
  // Learn the signal level of the target before joining (the scan also shows whether it exists).
  hal::net::Ap tmp[kMaxCache];
  bool seen = false;
  for (int i = 0; i < g_scan_n; i++)
    if (strcmp(g_scan[i].ssid, ssid) == 0) seen = true;
  if (!seen) radio::scan(tmp, kMaxCache);
  if (!hal::net::join(ssid, psk, timeout_ms)) {
    forget_link();
    return false;
  }
  strncpy(g_joined_ssid, ssid, sizeof g_joined_ssid - 1);
  g_joined_ssid[sizeof g_joined_ssid - 1] = 0;
  g_joined_known = false;
  remember_rssi(g_joined_ssid);
  return true;
}
void disconnect() {
  forget_link();
  if (g_wifi_on) {
    // ponytail: the HAL has no "leave" call, so the link is dropped by cycling the stack; upgrade path: hal::net::leave.
    hal::net::wifi_off();
    hal::net::wifi_on();
  }
}

int bars_from_rssi(int rssi) {
  if (rssi > -55) return 4;
  if (rssi > -67) return 3;
  if (rssi > -78) return 2;
  if (rssi > -88) return 1;
  return 0;
}
int wifi_bars() {
  if (!g_wifi_on || !hal::net::joined()) return -1;
  // ponytail: joined with no scan entry (joined elsewhere) shows 2 bars; upgrade path: hal::net RSSI of the link.
  return g_joined_known ? bars_from_rssi(g_joined_rssi) : 2;
}

Status ble_acquire(const char* name, uint32_t passkey, hal::ble::Rx rx, void (*conn)(bool)) {
  if (sys::safemode::radios_blocked()) return Status::Blocked;
  if (!g_ble_on) {
    if (!heap_ok()) return Status::LowMemory;
    if (!hal::ble::start(name, passkey, rx, conn)) return Status::StartFailed;
    g_ble_on = true;
  }
  g_ble_refs++;
  return Status::Ok;
}
void ble_release() {
  if (g_ble_refs <= 0) return;
  if (--g_ble_refs == 0 && g_ble_on) {
    hal::ble::stop();
    g_ble_on = false;
  }
}
int ble_refs() { return g_ble_refs; }
bool ble_up() { return g_ble_on; }

static bool g_stay_on = false;  // the shell applies Settings > Wi-Fi stays on (default on) at boot
void set_stay_on(bool on) { g_stay_on = on; }

void tick() {
  if (g_stay_on) return;  // owner's choice (session 1): Wi-Fi stays up while the screen is on
  if (g_wifi_on && g_wifi_refs == 0 && hal::clock::millis() - g_wifi_idle_since >= kIdleOffMs) wifi_stop();
}

void force_all_off() {
  g_wifi_refs = g_ble_refs = 0;
  hal::ble::stop();  // always call the HAL, even when untracked
  g_ble_on = false;
  wifi_stop();  // always call the HAL, even when untracked, so a stray link is gone
}

}  // namespace radio
}  // namespace sys
