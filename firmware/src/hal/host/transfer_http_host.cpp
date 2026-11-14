// Host stand-in for the Wi-Fi transfer HTTP server: no sockets, it records that it was started. Tests drive
// sys::transfer::Logic directly (the same calls the device glue makes).
#include "sys/transfer_http.h"

#include <string.h>

namespace sys {
namespace transfer_http {
namespace {
bool g_running = false;
int g_polls = 0;
uint32_t g_random = 4271;
bool g_fail = false;
}  // namespace

// Test hooks (declared by the tests that use them).
void host_set_random(uint32_t v) { g_random = v; }
void host_set_fail_start(bool v) { g_fail = v; }
int host_poll_count() { return g_polls; }
void host_reset() {
  g_running = false;
  g_polls = 0;
  g_random = 4271;
  g_fail = false;
}

bool start(transfer::Logic*) {
  if (g_fail) return false;
  g_running = true;
  return true;
}
void poll() {
  if (g_running) g_polls++;
}
void stop() { g_running = false; }
bool running() { return g_running; }
uint32_t requests() { return 0; }  // the host stub serves no real requests
void local_ip(char* out, size_t cap) {
  if (cap) out[0] = 0;
}
uint32_t random32() { return g_random; }

}  // namespace transfer_http
}  // namespace sys
