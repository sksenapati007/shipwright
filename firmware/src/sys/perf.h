// CPU frequency policy (Shipwright power work). The device runs at kBaseMhz; heavy work (chapter layout, Lua
// callbacks, TLS/HTTP, JSON parsing) holds a perf::Boost, which raises it to kBoostMhz while any boost is alive.
// Boosts nest: the clock drops back only when the last one is destroyed.
// Portable: the device clock change is injected through set_backend() (hal/esp32/power_esp32.cpp installs it).
// On the host nothing changes the clock; boosts_started() and depth() let tests see what ran under a boost.
#pragma once
#include <stdint.h>

namespace sys::perf {

constexpr int kBaseMhz = 80;
constexpr int kBoostMhz = 240;

class Boost {
 public:
  Boost();
  ~Boost();
  Boost(const Boost&) = delete;
  Boost& operator=(const Boost&) = delete;
};

int depth();               // boosts alive now
uint32_t boosts_started();  // outermost boosts since reset() (a nested one does not count)
uint32_t total_started();   // every Boost constructed since reset()
int mhz();                  // the frequency the policy currently wants

// Installs the function that actually sets the CPU clock and applies the current level at once. nullptr = host.
void set_backend(void (*set_mhz)(int mhz));
void reset();  // tests: depth 0, counters 0, backend cleared

}  // namespace sys::perf
