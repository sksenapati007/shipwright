// S6: validation of SSD1677 LUT blobs before hal::display::apply_tuning(). Pure logic.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "hal/display.h"

namespace display {

enum class LutVerdict : uint8_t {
  Ok,
  WrongController,  // UC8179 / UC8279 / Unknown: no tuning in v1
  NullOrLength,     // not exactly 112 bytes
  VghOver,
  Vsh1Over,
  Vsh2Over,
  VslOver,
  VcomNotStock,
  UnchangedRowNonZero,
  VcomRowNonZero,
  TooManyFrames,
  BadFrameRate,
};
const char* lut_verdict_name(LutVerdict v);

LutVerdict lut_check(hal::display::Ctl ctl, const uint8_t* blob, size_t n);

// Total frames: sum over groups of (TP_A+TP_B+TP_C+TP_D) * (RP+1). blob must hold at least 100 bytes.
int lut_total_frames(const uint8_t* blob);

// The SDK's stock SSD1677 grayscale table (voltage tail 0x17 0x41 0xA8 0x32 0x30), the reference that must pass.
const uint8_t* lut_stock();

struct FastParams {
  uint8_t frames;      // drive frames for the changed-pixel rows, 1..64
  uint8_t frame_rate;  // one of limits::kRateBytes
};
// Builds a differential fast blob (white drive on entry 1, black drive on entry 2, stock voltage tail).
// Returns false for frames == 0 or > 64; the result must still pass lut_check.
bool lut_build_fast(const FastParams& p, uint8_t out[112]);

}  // namespace display
