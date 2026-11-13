// Minimal PNG writer for 1-bit grayscale frames (simulator screenshots and golden tests). Stored (uncompressed)
// deflate blocks, so there is no zlib dependency and the output is byte-for-byte deterministic.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace gfx {

// Encodes `rows` (h rows of `stride` bytes, MSB first, 1 = white) into `out`. Returns the PNG size, or 0 when `cap`
// is too small. png_size_bound() is a safe capacity.
size_t png_encode(const uint8_t* rows, int w, int h, int stride, uint8_t* out, size_t cap);
size_t png_size_bound(int w, int h, int stride);

// Convenience: encode and write a file. False on any I/O failure.
bool png_write(const char* path, const uint8_t* rows, int w, int h, int stride);

}  // namespace gfx
