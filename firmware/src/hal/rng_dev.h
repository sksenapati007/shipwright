// hal/rng_dev.h: random numbers for ship.random (Phase 8.5, Coin). A new header, not one of the frozen HAL headers.
// Device: the hardware RNG (esp_random). Host: a seeded xorshift generator, so drydock --seed gives identical runs.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::rng {
// Next 32 random bits.
uint32_t next32();
// Host: reseeds the generator (same seed, same sequence). Device: no-op (the hardware RNG cannot be seeded).
void seed(uint64_t s);
// Unseedable entropy for key material and AES-GCM nonces, kept apart from the ship.random generator.
// Device: esp_fill_random. Host: getentropy (OS entropy). Never affected by seed().
void secure_fill(uint8_t* out, size_t n);
}  // namespace hal::rng
