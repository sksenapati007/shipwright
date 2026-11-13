// FROZEN in Phase 0 (plan 2.4).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::ble {
using Rx = void (*)(const uint8_t* p, size_t n);
bool start(const char* name, uint32_t passkey, Rx rx, void (*conn)(bool up));
bool send(const uint8_t* p, size_t n);
int mtu();
void stop();
}  // namespace hal::ble
