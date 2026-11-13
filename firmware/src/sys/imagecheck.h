// Image acceptance (plan 2.8), shared rules with the host installer: magic 0xE9, chip id 9 (ESP32-S3),
// valid XOR checksum, valid appended sha256, size within the bank, and (when required) exactly one
// "SHIPWRIGHT-BOARD-V1:x4c;" marker. Pure logic over a read callback; no HAL dependency in the core.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::ota {
struct Bank;
}

namespace sys::imagecheck {

enum class Result {
  Ok,
  ReadFailed,
  BadMagic,
  BadChipId,
  BadFormat,    // impossible segment count or length
  TooBig,       // image would not fit in the bank
  BadChecksum,
  BadHash,      // hash_appended is 0 or the sha256 differs
  NoMarker,
  MultipleMarkers,
};
const char* name(Result r);

struct Options {
  bool require_marker;  // true for a Shipwright image; false when judging the other firmware
};

// read(ctx, offset, buf, n) fills n bytes at offset; false on failure.
using ReadFn = bool (*)(void* ctx, uint32_t off, uint8_t* buf, size_t n);

Result check(ReadFn read, void* ctx, uint32_t max_size, const Options& opt, uint32_t* image_len = nullptr);
Result check_buffer(const uint8_t* img, size_t len, uint32_t max_size, const Options& opt);
Result check_bank(const hal::ota::Bank& bank, const Options& opt);

}  // namespace sys::imagecheck
