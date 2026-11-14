// The HTTP side of Wi-Fi transfer (plan 2.10): a small web server on port 80 plus mDNS "shipwright.local", driving a
// sys::transfer::Logic. Implemented by hal/esp32/transfer_http_esp32.cpp (Arduino WebServer + ESPmDNS) and by a
// recording stub on the host (hal/host/transfer_http_host.cpp). Portable header.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "sys/transfer_logic.h"

namespace sys {
namespace transfer_http {

// Starts the server and the mDNS name; `logic` must outlive the server. False when the server could not start.
bool start(transfer::Logic* logic);
// Serves pending clients (call every loop pass while running). May block for the length of one upload.
void poll();
void stop();
bool running();
// HTTP requests served since start() (the Wi-Fi transfer idle timer polls it: any page load counts as activity).
uint32_t requests();
// Dotted station IP, or "" when not joined.
void local_ip(char* out, size_t cap);
// A fresh random value for the PIN (esp_random on the device).
uint32_t random32();

}  // namespace transfer_http
}  // namespace sys
