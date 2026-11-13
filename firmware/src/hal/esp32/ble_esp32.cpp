// Device BLE HAL. Phase 0 stub. Phase 6 wraps NimBLE-Arduino (peripheral, host pools in PSRAM).
#include "hal/ble.h"

namespace hal::ble {
bool start(const char*, uint32_t, Rx, void (*)(bool)) { return false; }
bool send(const uint8_t*, size_t) { return false; }
int mtu() { return 23; }
void stop() {}
}  // namespace hal::ble
