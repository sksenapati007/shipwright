#include "sys/imagecheck.h"

#include <string.h>

#include "hal/ota.h"

extern "C" {
#include "sha256.h"
}

namespace sys::imagecheck {
namespace {
constexpr uint8_t kMagic = 0xE9;
constexpr uint16_t kChipIdS3 = 9;
constexpr size_t kHeader = 24;
constexpr int kMaxSegments = 16;
constexpr size_t kChunk = 1024;

// The needle is assembled at run time so this file does not itself add a second marker to the image.
// ponytail: relies on the compiler not folding the pieces into one literal, check the built image has exactly one marker.
struct Needle {
  char b[32];
  size_t n;
};
Needle make_needle() {
  static const char a[] = "SHIPWRIGHT-";
  static const char b[] = "BOARD-V1:";
  static const char c[] = "x4c";
  static const char d[] = ";";
  Needle nd;
  size_t o = 0;
  memcpy(nd.b + o, a, sizeof a - 1), o += sizeof a - 1;
  memcpy(nd.b + o, b, sizeof b - 1), o += sizeof b - 1;
  memcpy(nd.b + o, c, sizeof c - 1), o += sizeof c - 1;
  memcpy(nd.b + o, d, sizeof d - 1), o += sizeof d - 1;
  nd.n = o;
  return nd;
}

struct BankCtx {
  const hal::ota::Bank* bank;
};
bool bank_read(void* ctx, uint32_t off, uint8_t* p, size_t n) {
  return hal::ota::read(*static_cast<BankCtx*>(ctx)->bank, off, p, n);
}
struct BufCtx {
  const uint8_t* p;
  size_t len;
};
bool buf_read(void* ctx, uint32_t off, uint8_t* p, size_t n) {
  auto* c = static_cast<BufCtx*>(ctx);
  if ((uint64_t)off + n > c->len) return false;
  memcpy(p, c->p + off, n);
  return true;
}
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
}  // namespace

const char* name(Result r) {
  switch (r) {
    case Result::Ok: return "ok";
    case Result::ReadFailed: return "read failed";
    case Result::BadMagic: return "bad magic";
    case Result::BadChipId: return "wrong chip id";
    case Result::BadFormat: return "bad image format";
    case Result::TooBig: return "too big";
    case Result::BadChecksum: return "bad checksum";
    case Result::BadHash: return "bad hash";
    case Result::NoMarker: return "no board marker";
    case Result::MultipleMarkers: return "multiple board markers";
  }
  return "?";
}

Result check(ReadFn read, void* ctx, uint32_t max_size, const Options& opt, uint32_t* image_len) {
  uint8_t hdr[kHeader];
  if (!read(ctx, 0, hdr, kHeader)) return Result::ReadFailed;
  if (hdr[0] != kMagic) return Result::BadMagic;
  uint16_t chip = (uint16_t)(hdr[12] | hdr[13] << 8);
  if (chip != kChipIdS3) return Result::BadChipId;
  int segs = hdr[1];
  bool hash_appended = hdr[23] == 1;
  if (segs < 1 || segs > kMaxSegments) return Result::BadFormat;

  SHA256_CTX sha;
  sha256_init(&sha);
  sha256_update(&sha, hdr, kHeader);

  Needle nd = make_needle();
  size_t markers = 0;
  // Marker scan: carry the last nd.n-1 bytes across chunk boundaries.
  uint8_t win[kChunk + 32];
  size_t carry = 0;
  auto scan = [&](const uint8_t* p, size_t n) {
    // headers are scanned as part of the flat stream too
    memcpy(win + carry, p, n);
    size_t total = carry + n;
    for (size_t i = 0; i + nd.n <= total; i++)
      if (win[i] == (uint8_t)nd.b[0] && memcmp(win + i, nd.b, nd.n) == 0) markers++;
    // keep only bytes that could start a match not yet fully seen
    carry = total >= nd.n - 1 ? nd.n - 1 : total;
    memmove(win, win + total - carry, carry);
  };
  scan(hdr, kHeader);

  uint8_t xsum = 0xEF;
  uint32_t pos = kHeader;
  uint8_t buf[kChunk];
  for (int s = 0; s < segs; s++) {
    uint8_t sh[8];
    if ((uint64_t)pos + 8 > max_size) return Result::TooBig;
    if (!read(ctx, pos, sh, 8)) return Result::ReadFailed;
    sha256_update(&sha, sh, 8);
    scan(sh, 8);
    uint32_t len = le32(sh + 4);
    pos += 8;
    if (len > max_size || (uint64_t)pos + len > max_size) return Result::TooBig;
    for (uint32_t done = 0; done < len;) {
      size_t n = len - done < kChunk ? len - done : kChunk;
      if (!read(ctx, pos + done, buf, n)) return Result::ReadFailed;
      for (size_t i = 0; i < n; i++) xsum ^= buf[i];
      sha256_update(&sha, buf, n);
      scan(buf, n);
      done += (uint32_t)n;
    }
    pos += len;
  }
  // Pad to 15 mod 16, then the checksum byte.
  uint32_t pad = (15 - (pos & 15)) & 15;
  if ((uint64_t)pos + pad + 1 > max_size) return Result::TooBig;
  if (pad) {
    if (!read(ctx, pos, buf, pad)) return Result::ReadFailed;
    sha256_update(&sha, buf, pad);
    scan(buf, pad);
  }
  pos += pad;
  uint8_t cs;
  if (!read(ctx, pos, &cs, 1)) return Result::ReadFailed;
  sha256_update(&sha, &cs, 1);
  pos += 1;
  if (cs != xsum) return Result::BadChecksum;
  uint32_t total = pos;
  if (hash_appended) {
    uint8_t want[32], got[32];
    if ((uint64_t)pos + 32 > max_size) return Result::TooBig;
    if (!read(ctx, pos, want, 32)) return Result::ReadFailed;
    sha256_final(&sha, got);
    if (memcmp(want, got, 32) != 0) return Result::BadHash;
    total += 32;
  } else {
    return Result::BadHash;  // the plan requires the appended sha256
  }
  if (image_len) *image_len = total;
  if (opt.require_marker) {
    if (markers == 0) return Result::NoMarker;
    if (markers > 1) return Result::MultipleMarkers;
  }
  return Result::Ok;
}

Result check_buffer(const uint8_t* img, size_t len, uint32_t max_size, const Options& opt) {
  BufCtx c{img, len};
  return check(buf_read, &c, max_size, opt);
}

Result check_bank(const hal::ota::Bank& bank, const Options& opt) {
  BankCtx c{&bank};
  return check(bank_read, &c, bank.size, opt);
}

}  // namespace sys::imagecheck
