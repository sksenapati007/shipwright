// ship.random on the device: the hardware RNG.
// ponytail: esp_random is a true RNG only while Wi-Fi or Bluetooth is running, otherwise it is a high-quality PRNG
// fed by SAR noise; the low bits of the microsecond timer are mixed in so tosses with the radios off still differ.
// Upgrade path: bootloader_random_enable() around the call if a ship ever needs cryptographic quality.
#include <esp_random.h>
#include <esp_timer.h>

#include "hal/rng_dev.h"

namespace hal::rng {

uint32_t next32() { return esp_random() ^ (uint32_t)esp_timer_get_time(); }

void seed(uint64_t) {}

void secure_fill(uint8_t* out, size_t n) { esp_fill_random(out, n); }

}  // namespace hal::rng
