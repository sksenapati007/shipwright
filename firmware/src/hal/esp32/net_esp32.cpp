// Device net HAL. Phase 0 stub. Phase 5 wraps WiFi, HTTPClient and NetworkClientSecure.
#include "hal/net.h"

namespace hal::net {
bool wifi_on() { return false; }
void wifi_off() {}
int scan(Ap*, int) { return 0; }
bool join(const char*, const char*, uint32_t) { return false; }
bool joined() { return false; }
int http(const Req&, Sink, void*, size_t) { return -1; }
bool ntp(uint32_t) { return false; }
}  // namespace hal::net
