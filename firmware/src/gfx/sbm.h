// .sbm ship art (plan 2.9): "SBM1", u16le width, u16le height, then h rows of ceil(w/8) bytes, packed 1-bit,
// MSB first. Bit set = white (same convention as the framebuffer). Portable.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "gfx/target.h"

namespace gfx {

constexpr int SBM_HEADER = 8;
constexpr int SBM_MAX_W = W;  // art never exceeds the logical screen
constexpr int SBM_MAX_H = H;

struct Sbm {
  int w, h, stride;
  const uint8_t* rows;  // points into the parsed buffer
};

// Validates and parses. False on a short buffer, wrong magic, zero or oversize dimensions, or a payload shorter than
// the header promises (extra trailing bytes are ignored).
bool sbm_parse(const uint8_t* data, size_t n, Sbm* out);
// Bytes needed by sbm_encode for a w x h image.
size_t sbm_size(int w, int h);
// Encodes `rows` (stride = ceil(w/8)) into `out`. Returns bytes written, or 0 on oversize/zero dimensions or small cap.
size_t sbm_encode(const uint8_t* rows, int w, int h, uint8_t* out, size_t cap);
// Draws at (x, y); white bits paint white. Returns false when `s` is null.
bool sbm_draw(Target& t, int x, int y, const Sbm& s);
// Draws centred in the logical screen area below `top` (used by ui.picture). Returns false when `s` is null.
bool sbm_draw_centered(Target& t, const Sbm& s);

}  // namespace gfx
