#include "net/aesgcm.h"

#include <string.h>

namespace net {
namespace aesgcm {

namespace {

const uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59,
    0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1,
    0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83,
    0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
    0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf, 0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c,
    0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73, 0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee,
    0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6,
    0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9,
    0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1,
    0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

constexpr int kRounds = 14;
struct Aes {
  uint8_t rk[(kRounds + 1) * 16];
};

uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

void expand(const uint8_t key[32], Aes& a) {
  memcpy(a.rk, key, 32);
  uint8_t rcon = 1;
  for (int i = 8; i < 4 * (kRounds + 1); i++) {
    uint8_t t[4];
    memcpy(t, a.rk + 4 * (i - 1), 4);
    if (i % 8 == 0) {
      const uint8_t t0 = t[0];
      t[0] = (uint8_t)(kSbox[t[1]] ^ rcon);
      t[1] = kSbox[t[2]];
      t[2] = kSbox[t[3]];
      t[3] = kSbox[t0];
      rcon = xtime(rcon);
    } else if (i % 8 == 4) {
      for (int k = 0; k < 4; k++) t[k] = kSbox[t[k]];
    }
    for (int k = 0; k < 4; k++) a.rk[4 * i + k] = (uint8_t)(a.rk[4 * (i - 8) + k] ^ t[k]);
  }
}

void encrypt_block(const Aes& a, const uint8_t in[16], uint8_t out[16]) {
  uint8_t s[16];
  for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ a.rk[i]);
  for (int r = 1; r <= kRounds; r++) {
    uint8_t t[16];
    for (int i = 0; i < 16; i++) t[i] = kSbox[s[i]];
    // ShiftRows (column-major state)
    uint8_t u[16];
    for (int c = 0; c < 4; c++)
      for (int row = 0; row < 4; row++) u[4 * c + row] = t[4 * ((c + row) & 3) + row];
    if (r < kRounds) {
      for (int c = 0; c < 4; c++) {
        const uint8_t* col = u + 4 * c;
        const uint8_t all = (uint8_t)(col[0] ^ col[1] ^ col[2] ^ col[3]);
        uint8_t n[4];
        for (int row = 0; row < 4; row++) n[row] = (uint8_t)(col[row] ^ all ^ xtime((uint8_t)(col[row] ^ col[(row + 1) & 3])));
        memcpy(s + 4 * c, n, 4);
      }
    } else {
      memcpy(s, u, 16);
    }
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(s[i] ^ a.rk[16 * r + i]);
  }
  memcpy(out, s, 16);
}

// GHASH multiply: x = x * h in GF(2^128), GCM bit order.
void gmul(uint8_t x[16], const uint8_t h[16]) {
  uint8_t z[16] = {0}, v[16];
  memcpy(v, h, 16);
  for (int i = 0; i < 128; i++) {
    if (x[i >> 3] & (0x80 >> (i & 7)))
      for (int k = 0; k < 16; k++) z[k] ^= v[k];
    const bool lsb = v[15] & 1;
    for (int k = 15; k > 0; k--) v[k] = (uint8_t)((v[k] >> 1) | (v[k - 1] << 7));
    v[0] >>= 1;
    if (lsb) v[0] ^= 0xE1;
  }
  memcpy(x, z, 16);
}

void ghash_update(uint8_t y[16], const uint8_t h[16], const uint8_t* d, size_t n) {
  while (n > 0) {
    const size_t m = n < 16 ? n : 16;
    for (size_t i = 0; i < m; i++) y[i] ^= d[i];
    gmul(y, h);
    d += m;
    n -= m;
  }
}

void inc32(uint8_t cb[16]) {
  for (int i = 15; i >= 12; i--)
    if (++cb[i]) break;
}

// CTR keystream from counter block `cb` (already incremented past J0), XORed over src into dst.
void ctr_xor(const Aes& a, uint8_t cb[16], const uint8_t* src, size_t n, uint8_t* dst) {
  uint8_t ks[16];
  for (size_t off = 0; off < n; off += 16) {
    encrypt_block(a, cb, ks);
    inc32(cb);
    const size_t m = n - off < 16 ? n - off : 16;
    for (size_t i = 0; i < m; i++) dst[off + i] = (uint8_t)(src[off + i] ^ ks[i]);
  }
}

void tag_of(const Aes& a, const uint8_t h[16], const uint8_t j0[16], const uint8_t* aad, size_t aad_n, const uint8_t* ct, size_t n,
            uint8_t tag[16]) {
  uint8_t y[16] = {0};
  ghash_update(y, h, aad, aad_n);
  ghash_update(y, h, ct, n);
  uint8_t len[16];
  const uint64_t abits = (uint64_t)aad_n * 8, cbits = (uint64_t)n * 8;
  for (int i = 0; i < 8; i++) {
    len[i] = (uint8_t)(abits >> (56 - 8 * i));
    len[8 + i] = (uint8_t)(cbits >> (56 - 8 * i));
  }
  ghash_update(y, h, len, 16);
  uint8_t ek[16];
  encrypt_block(a, j0, ek);
  for (int i = 0; i < 16; i++) tag[i] = (uint8_t)(y[i] ^ ek[i]);
}

void setup(const uint8_t key[32], const uint8_t nonce[12], Aes& a, uint8_t h[16], uint8_t j0[16]) {
  expand(key, a);
  const uint8_t zero[16] = {0};
  encrypt_block(a, zero, h);
  memcpy(j0, nonce, 12);
  j0[12] = j0[13] = j0[14] = 0;
  j0[15] = 1;
}

}  // namespace

bool seal(const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], const uint8_t* aad, size_t aad_n, const uint8_t* pt,
          size_t n, uint8_t* out) {
  Aes a;
  uint8_t h[16], j0[16], cb[16];
  setup(key, nonce, a, h, j0);
  memcpy(cb, j0, 16);
  inc32(cb);
  ctr_xor(a, cb, pt, n, out);
  tag_of(a, h, j0, aad, aad_n, out, n, out + n);
  memset(&a, 0, sizeof a);
  return true;
}

bool open(const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], const uint8_t* aad, size_t aad_n, const uint8_t* in,
          size_t in_n, uint8_t* out) {
  if (in_n < kTagBytes) return false;
  const size_t n = in_n - kTagBytes;
  Aes a;
  uint8_t h[16], j0[16], cb[16], tag[16];
  setup(key, nonce, a, h, j0);
  tag_of(a, h, j0, aad, aad_n, in, n, tag);
  uint8_t diff = 0;
  for (int i = 0; i < 16; i++) diff |= (uint8_t)(tag[i] ^ in[n + i]);
  bool ok = diff == 0;
  if (ok) {
    memcpy(cb, j0, 16);
    inc32(cb);
    ctr_xor(a, cb, in, n, out);
  } else if (n) {
    memset(out, 0, n);
  }
  memset(&a, 0, sizeof a);
  return ok;
}

// ---------------------------------------------------------------- base64
namespace {
std::string enc(const uint8_t* p, size_t n, const char* tbl, bool pad) {
  std::string o;
  o.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) {
    const uint32_t v = ((uint32_t)p[i] << 16) | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
    o += tbl[(v >> 18) & 63];
    o += tbl[(v >> 12) & 63];
    if (i + 1 < n) o += tbl[(v >> 6) & 63];
    else if (pad) o += '=';
    if (i + 2 < n) o += tbl[v & 63];
    else if (pad) o += '=';
  }
  return o;
}
int val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}
}  // namespace

std::string b64_encode(const uint8_t* p, size_t n) {
  return enc(p, n, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", true);
}
std::string b64url_encode(const uint8_t* p, size_t n) {
  return enc(p, n, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_", false);
}
bool b64_decode(const char* s, size_t n, std::string& out) {
  out.clear();
  const size_t total = n;
  while (n > 0 && s[n - 1] == '=') n--;  // padding is optional; at most two characters of it are legal
  if (total - n > 2 || n % 4 == 1) return false;
  uint32_t acc = 0;
  int bits = 0;
  for (size_t i = 0; i < n; i++) {
    const int v = val(s[i]);
    if (v < 0) return false;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += (char)((acc >> bits) & 0xFF);
    }
  }
  return true;
}

}  // namespace aesgcm
}  // namespace net
