// AES-256-GCM and base64 for Pages end-to-end encryption (Phase 8.5 task N4). Portable, no dependencies.
//
// ponytail: a small table-based AES (one 256-byte S-box, not constant time) and a bitwise GHASH, no hardware
// acceleration. A page is 4 KB at most, so speed does not matter, and one implementation runs identically on the host
// (where the shared vectors in docs/protocol/pages-vectors.json check it) and on the device. The attacker model is the
// ntfy relay reading ciphertext, not a local side-channel attacker with timing access to the device. Upgrade path:
// mbedtls_gcm_* on the device (same wire format, the vectors stay the check).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

namespace net {
namespace aesgcm {

constexpr size_t kKeyBytes = 32;
constexpr size_t kNonceBytes = 12;
constexpr size_t kTagBytes = 16;

// Encrypts n bytes of `pt` into `out` (n + 16 bytes: ciphertext, then the tag). `aad` may be empty. Always true for a
// 32-byte key and 12-byte nonce; the signature leaves room for a hardware backend that can fail.
bool seal(const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], const uint8_t* aad, size_t aad_n, const uint8_t* pt,
          size_t n, uint8_t* out);
// `in` is ciphertext + 16-byte tag (in_n >= 16). Writes in_n - 16 bytes to `out` and returns true only when the tag
// verifies (compared in constant time); on failure `out` is zeroed.
bool open(const uint8_t key[kKeyBytes], const uint8_t nonce[kNonceBytes], const uint8_t* aad, size_t aad_n, const uint8_t* in,
          size_t in_n, uint8_t* out);

// Base64 with padding (standard alphabet) for output. Decoding accepts both alphabets, padding optional, and refuses
// anything else (spaces, newlines, stray characters).
std::string b64_encode(const uint8_t* p, size_t n);
std::string b64url_encode(const uint8_t* p, size_t n);  // no padding
bool b64_decode(const char* s, size_t n, std::string& out);

}  // namespace aesgcm
}  // namespace net
