// Host ble: length-prefixed (2 byte big endian) frames over optional stdio streams; always recorded in memory.
#include <string.h>

#include "hal/host/hooks.h"

namespace {
hal::ble::Rx g_rx = nullptr;
void (*g_conn)(bool) = nullptr;
bool g_started = false, g_up = false;
int g_mtu = 247;
FILE *g_in = nullptr, *g_out = nullptr;
std::vector<std::vector<uint8_t>> g_sent;
}  // namespace

namespace hal::host {
void ble_reset() {
  g_rx = nullptr;
  g_conn = nullptr;
  g_started = g_up = false;
  g_mtu = 247;
  g_in = g_out = nullptr;
  g_sent.clear();
}
void ble_set_streams(FILE* in, FILE* out) {
  g_in = in;
  g_out = out;
}
void ble_set_connected(bool up) {
  g_up = up;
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
const std::vector<std::vector<uint8_t>>& ble_sent() { return g_sent; }
void ble_set_mtu(int mtu) { g_mtu = mtu; }
}  // namespace hal::host

namespace hal::ble {
bool start(const char*, uint32_t, Rx rx, void (*conn)(bool up)) {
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
  g_started = false;
  g_up = false;
  g_rx = nullptr;
  g_conn = nullptr;
}
}  // namespace hal::ble
