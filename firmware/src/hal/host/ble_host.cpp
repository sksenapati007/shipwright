// Host ble: length-prefixed (2 byte big endian) frames over optional stdio streams; always recorded in memory.
#include <string.h>

#include "budget.h"
#include "hal/ble_id.h"
#include "hal/host/ble_hooks.h"
#include "hal/host/hooks.h"

namespace {
hal::ble::Rx g_rx = nullptr;
void (*g_conn)(bool) = nullptr;
bool g_started = false, g_up = false;
int g_mtu = 247;
FILE *g_in = nullptr, *g_out = nullptr;
std::vector<std::vector<uint8_t>> g_sent;
char g_mac[18] = "02:00:00:00:A1:B2";
int g_starts = 0, g_stops = 0;
bool g_start_ok = true;
uint32_t g_adv_ms = 0;
bool g_linked = false;  // a central is connected; g_up additionally means authenticated
uint32_t g_unauth_ms = 0;
int g_unauth_drops = 0;
}  // namespace

namespace hal::host {
void ble_reset() {
  g_rx = nullptr;
  g_conn = nullptr;
  g_started = g_up = false;
  g_mtu = 247;
  g_in = g_out = nullptr;
  g_sent.clear();
  strcpy(g_mac, "02:00:00:00:A1:B2");
  g_starts = g_stops = 0;
  g_start_ok = true;
  g_adv_ms = 0;
  g_linked = false;
  g_unauth_ms = 0;
  g_unauth_drops = 0;
}
void ble_set_streams(FILE* in, FILE* out) {
  g_in = in;
  g_out = out;
}
void ble_set_connected(bool up) {
  g_up = up;
  g_linked = up;
  g_unauth_ms = 0;
  if (g_started && g_conn) g_conn(up);
}
void ble_inject(const uint8_t* p, size_t n) {
  if (g_started && g_rx) g_rx(p, n);
}
bool ble_pump() {
  if (!g_in) return false;
  uint8_t hdr[2];
  if (fread(hdr, 1, 2, g_in) != 2) return false;
  size_t n = ((size_t)hdr[0] << 8) | hdr[1];
  std::vector<uint8_t> buf(n);
  if (n && fread(buf.data(), 1, n, g_in) != n) return false;
  ble_inject(buf.data(), n);
  return true;
}
void ble_connect_unauthenticated() {
  if (!g_started) return;
  g_linked = true;
  g_up = false;
  g_unauth_ms = 0;
}
void ble_authenticate() {
  if (!g_started || !g_linked || g_up) return;
  g_up = true;
  if (g_conn) g_conn(true);
}
void ble_advance_ms(uint32_t ms) {
  if (!g_linked || g_up) return;
  g_unauth_ms += ms;
  if (g_unauth_ms >= budget::BLE_AUTH_TIMEOUT_MS) {
    g_linked = false;  // the device disconnects the unpaired central; conn(false) never fired because conn(true) never did
    g_unauth_ms = 0;
    g_unauth_drops++;
  }
}
bool ble_link_present() { return g_linked; }
int ble_unauth_drops() { return g_unauth_drops; }
void ble_set_mac(const char* mac) {
  strncpy(g_mac, mac, sizeof g_mac - 1);
  g_mac[sizeof g_mac - 1] = 0;
}
int ble_start_count() { return g_starts; }
int ble_stop_count() { return g_stops; }
void ble_set_start_ok(bool ok) { g_start_ok = ok; }
const std::vector<std::vector<uint8_t>>& ble_sent() { return g_sent; }
void ble_set_mtu(int mtu) { g_mtu = mtu; }
}  // namespace hal::host

namespace hal::ble {
void local_id(char* out, size_t cap) {
  if (cap < 18) {
    if (cap) out[0] = 0;
    return;
  }
  strcpy(out, g_mac);
}
uint32_t adv_interval_ms() { return g_adv_ms; }
bool start(const char*, uint32_t, Rx rx, void (*conn)(bool up)) {
  if (!g_start_ok) return false;
  g_starts++;
  g_adv_ms = kAdvIntervalMinMs;
  g_rx = rx;
  g_conn = conn;
  g_started = true;
  return true;
}
bool send(const uint8_t* p, size_t n) {
  if (!g_started || !g_up || n > 0xFFFF) return false;
  g_sent.emplace_back(p, p + n);
  if (g_out) {
    uint8_t hdr[2] = {(uint8_t)(n >> 8), (uint8_t)n};
    fwrite(hdr, 1, 2, g_out);
    fwrite(p, 1, n, g_out);
    fflush(g_out);
  }
  return true;
}
int mtu() { return g_mtu; }
void stop() {
  g_stops++;
  g_adv_ms = 0;
  g_started = false;
  g_up = false;
  g_linked = false;
  g_rx = nullptr;
  g_conn = nullptr;
}
}  // namespace hal::ble
