// FROZEN in Phase 0 (plan 2.4).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::net {
struct Ap {
  char ssid[33];
  int8_t rssi;
  bool open;
};
bool wifi_on();
void wifi_off();
int scan(Ap* out, int max);
bool join(const char* ssid, const char* psk, uint32_t timeout_ms);
bool joined();
struct Req {
  const char* method;
  const char* url;
  const char* hdr[6];
  const uint8_t* body;
  size_t body_len;
};
using Sink = bool (*)(void* ctx, const uint8_t* p, size_t n);  // return false to abort
int http(const Req&, Sink, void* ctx, size_t max_bytes);       // HTTP status or <0 error
bool ntp(uint32_t timeout_ms);
}  // namespace hal::net
