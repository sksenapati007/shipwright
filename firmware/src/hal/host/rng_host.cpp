// ship.random on the host: xorshift64* seeded by seed(); default seed fixed so runs repeat.
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "hal/rng_dev.h"

namespace hal::rng {
namespace {
uint64_t g_s = 0x9E3779B97F4A7C15ull;
}

void seed(uint64_t s) {
  g_s = s * 0x9E3779B97F4A7C15ull + 0xD1B54A32D192ED03ull;
  if (!g_s) g_s = 0x9E3779B97F4A7C15ull;
}

uint32_t next32() {
  g_s ^= g_s >> 12;
  g_s ^= g_s << 25;
  g_s ^= g_s >> 27;
  return (uint32_t)((g_s * 0x2545F4914F6CDD1Dull) >> 32);
}

void secure_fill(uint8_t* out, size_t n) {
  FILE* f = fopen("/dev/urandom", "rb");  // OS entropy; the ship.random seed never reaches this
  size_t got = f ? fread(out, 1, n, f) : 0;
  if (f) fclose(f);
  if (got != n) {  // no entropy source: fail loudly rather than emit a predictable nonce
    fprintf(stderr, "secure_fill: no OS entropy\n");
    abort();
  }
}

}  // namespace hal::rng
