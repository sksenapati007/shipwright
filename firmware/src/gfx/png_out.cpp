#include "gfx/png_out.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace gfx {
namespace {

uint32_t crc_table[256];
bool crc_ready = false;
void crc_init() {
  if (crc_ready) return;
  for (uint32_t n = 0; n < 256; n++) {
    uint32_t c = n;
    for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    crc_table[n] = c;
  }
  crc_ready = true;
}
uint32_t crc_update(uint32_t c, const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
  return c;
}

struct Out {
  uint8_t* p;
  size_t cap, n;
  bool over;
  void put(const void* d, size_t len) {
    if (n + len > cap) {
      over = true;
      return;
    }
    memcpy(p + n, d, len);
    n += len;
  }
  void be32(uint32_t v) {
    uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    put(b, 4);
  }
};

// One chunk: length, type, data, crc(type + data).
void chunk(Out& o, const char* type, const uint8_t* data, size_t len) {
  o.be32((uint32_t)len);
  uint32_t c = crc_update(0xFFFFFFFFu, (const uint8_t*)type, 4);
  o.put(type, 4);
  if (len) {
    c = crc_update(c, data, len);
    o.put(data, len);
  }
  o.be32(c ^ 0xFFFFFFFFu);
}

}  // namespace

size_t png_size_bound(int w, int h, int stride) {
  (void)w;
  const size_t raw = (size_t)h * ((size_t)stride + 1);
  return raw + (raw / 65535 + 1) * 5 + 2 + 4 + 8 + 12 * 3 + 13 + 64;
}

size_t png_encode(const uint8_t* rows, int w, int h, int stride, uint8_t* out, size_t cap) {
  if (!rows || w <= 0 || h <= 0 || stride < (w + 7) / 8) return 0;
  crc_init();
  const size_t raw_len = (size_t)h * ((size_t)stride + 1);
  // zlib stream: header, stored blocks, adler32.
  const size_t blocks = (raw_len + 65534) / 65535;
  const size_t z_len = 2 + raw_len + blocks * 5 + 4;
  uint8_t* z = (uint8_t*)malloc(z_len);
  if (!z) return 0;
  size_t zi = 0;
  z[zi++] = 0x78;
  z[zi++] = 0x01;
  uint32_t a = 1, b = 0;
  size_t row = 0, in_row = 0;  // position within the virtual raw stream
  size_t done = 0;
  while (done < raw_len) {
    size_t n = raw_len - done > 65535 ? 65535 : raw_len - done;
    z[zi++] = (done + n == raw_len) ? 1 : 0;
    z[zi++] = (uint8_t)(n & 0xFF);
    z[zi++] = (uint8_t)(n >> 8);
    z[zi++] = (uint8_t)(~n & 0xFF);
    z[zi++] = (uint8_t)((~n >> 8) & 0xFF);
    for (size_t i = 0; i < n; i++) {
      uint8_t v = in_row == 0 ? 0 : rows[row * (size_t)stride + in_row - 1];  // filter type 0 per row
      z[zi++] = v;
      a = (a + v) % 65521;
      b = (b + a) % 65521;
      if (++in_row == (size_t)stride + 1) {
        in_row = 0;
        row++;
      }
    }
    done += n;
  }
  const uint32_t adler = (b << 16) | a;
  z[zi++] = (uint8_t)(adler >> 24);
  z[zi++] = (uint8_t)(adler >> 16);
  z[zi++] = (uint8_t)(adler >> 8);
  z[zi++] = (uint8_t)adler;

  Out o{out, cap, 0, false};
  static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  o.put(sig, 8);
  uint8_t ihdr[13] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
                      (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h,
                      1, 0, 0, 0, 0};  // depth 1, grayscale, deflate, no filter method variance, no interlace
  chunk(o, "IHDR", ihdr, sizeof ihdr);
  chunk(o, "IDAT", z, zi);
  chunk(o, "IEND", nullptr, 0);
  free(z);
  return o.over ? 0 : o.n;
}

bool png_write(const char* path, const uint8_t* rows, int w, int h, int stride) {
  const size_t cap = png_size_bound(w, h, stride);
  uint8_t* buf = (uint8_t*)malloc(cap);
  if (!buf) return false;
  const size_t n = png_encode(rows, w, h, stride, buf, cap);
  bool ok = false;
  if (n) {
    FILE* f = fopen(path, "wb");
    if (f) {
      ok = fwrite(buf, 1, n, f) == n;
      ok = (fclose(f) == 0) && ok;
    }
  }
  free(buf);
  return ok;
}

}  // namespace gfx
