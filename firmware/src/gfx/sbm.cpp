#include "gfx/sbm.h"

#include <string.h>

namespace gfx {

size_t sbm_size(int w, int h) { return (size_t)SBM_HEADER + (size_t)((w + 7) / 8) * (size_t)h; }

bool sbm_parse(const uint8_t* d, size_t n, Sbm* out) {
  if (!d || !out || n < (size_t)SBM_HEADER || memcmp(d, "SBM1", 4) != 0) return false;
  const int w = d[4] | (d[5] << 8);
  const int h = d[6] | (d[7] << 8);
  if (w <= 0 || h <= 0 || w > SBM_MAX_W || h > SBM_MAX_H) return false;
  if (n < sbm_size(w, h)) return false;
  out->w = w;
  out->h = h;
  out->stride = (w + 7) / 8;
  out->rows = d + SBM_HEADER;
  return true;
}

size_t sbm_encode(const uint8_t* rows, int w, int h, uint8_t* out, size_t cap) {
  if (!rows || !out || w <= 0 || h <= 0 || w > SBM_MAX_W || h > SBM_MAX_H) return 0;
  const size_t n = sbm_size(w, h);
  if (cap < n) return 0;
  memcpy(out, "SBM1", 4);
  out[4] = (uint8_t)w;
  out[5] = (uint8_t)(w >> 8);
  out[6] = (uint8_t)h;
  out[7] = (uint8_t)(h >> 8);
  memcpy(out + SBM_HEADER, rows, n - SBM_HEADER);
  return n;
}

bool sbm_draw(Target& t, int x, int y, const Sbm& s) {
  if (!s.rows) return false;
  t.blit(x, y, s.w, s.h, s.rows, s.stride, false);
  return true;
}

bool sbm_draw_centered(Target& t, const Sbm& s) {
  return sbm_draw(t, (W - s.w) / 2, (H - s.h) / 2, s);
}

}  // namespace gfx
