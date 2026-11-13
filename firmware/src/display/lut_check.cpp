#include "display/lut_check.h"

#include <string.h>

#include "display/limits.h"

namespace display {
namespace L = limits;

// Copy of the stock SSD1677 grayscale table (FreeInkDisplay lut_grayscale), used as the accepted reference.
static const uint8_t kStock[L::BLOB_LEN] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x54, 0x54,
    0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xAA, 0xA0, 0xA8, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA2, 0x22, 0x20, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x00, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x8F, 0x8F, 0x8F, 0x8F, 0x8F, 0x17, 0x41, 0xA8,
    0x32, 0x30, 0x00, 0x00};
static_assert(sizeof(kStock) == L::BLOB_LEN, "stock blob is 112 bytes");

const uint8_t* lut_stock() { return kStock; }

const char* lut_verdict_name(LutVerdict v) {
  switch (v) {
    case LutVerdict::Ok: return "ok";
    case LutVerdict::WrongController: return "controller does not accept tuning";
    case LutVerdict::NullOrLength: return "blob length is not 112";
    case LutVerdict::VghOver: return "VGH over limit";
    case LutVerdict::Vsh1Over: return "VSH1 over limit";
    case LutVerdict::Vsh2Over: return "VSH2 over limit";
    case LutVerdict::VslOver: return "VSL over limit";
    case LutVerdict::VcomNotStock: return "VCOM is not the stock value";
    case LutVerdict::UnchangedRowNonZero: return "unchanged-pixel row is not zero";
    case LutVerdict::VcomRowNonZero: return "VCOM row is not zero";
    case LutVerdict::TooManyFrames: return "more than 64 frames";
    case LutVerdict::BadFrameRate: return "frame-rate byte not in the SDK set";
  }
  return "?";
}

int lut_total_frames(const uint8_t* blob) {
  int total = 0;
  for (int g = 0; g < L::GROUPS; g++) {
    const uint8_t* tp = blob + L::OFF_TP + g * 5;
    total += (tp[0] + tp[1] + tp[2] + tp[3]) * (tp[4] + 1);
  }
  return total;
}

LutVerdict lut_check(hal::display::Ctl ctl, const uint8_t* blob, size_t n) {
  if (ctl != hal::display::Ctl::SSD1677) return LutVerdict::WrongController;  // S6: UC parts take no blob in v1
  if (blob == nullptr || n != L::BLOB_LEN) return LutVerdict::NullOrLength;
  if (blob[L::OFF_VGH] > L::VGH_MAX) return LutVerdict::VghOver;
  if (blob[L::OFF_VSH1] > L::VSH1_MAX) return LutVerdict::Vsh1Over;
  if (blob[L::OFF_VSH2] > L::VSH2_MAX) return LutVerdict::Vsh2Over;
  if (blob[L::OFF_VSL] > L::VSL_MAX) return LutVerdict::VslOver;
  if (blob[L::OFF_VCOM] != L::VCOM_EXACT) return LutVerdict::VcomNotStock;
  for (int i = 0; i < L::VS_BYTES_PER_ENTRY; i++) {
    if (blob[L::ENTRY_UNCHANGED * L::VS_BYTES_PER_ENTRY + i] != 0) return LutVerdict::UnchangedRowNonZero;
    if (blob[L::ENTRY_VCOM * L::VS_BYTES_PER_ENTRY + i] != 0) return LutVerdict::VcomRowNonZero;
  }
  if (lut_total_frames(blob) > L::FRAMES_MAX) return LutVerdict::TooManyFrames;
  for (int i = 0; i < 5; i++) {
    bool found = false;
    for (uint8_t r : L::kRateBytes)
      if (blob[L::OFF_RATE + i] == r) found = true;
    if (!found) return LutVerdict::BadFrameRate;
  }
  return LutVerdict::Ok;
}

bool lut_build_fast(const FastParams& p, uint8_t out[112]) {
  if (p.frames == 0 || p.frames > L::FRAMES_MAX) return false;
  memset(out, 0, L::BLOB_LEN);
  // VS levels: 01 = VSH1 (toward black), 10 = VSL (toward white). Phase A is the top bit pair of group 0.
  out[1 * L::VS_BYTES_PER_ENTRY + 0] = 0x80;  // entry 1: changed to white
  out[2 * L::VS_BYTES_PER_ENTRY + 0] = 0x40;  // entry 2: changed to black
  out[L::OFF_TP + 0] = p.frames;              // group 0, phase A length
  for (int i = 0; i < 5; i++) out[L::OFF_RATE + i] = p.frame_rate;
  out[L::OFF_VGH] = 0x17;
  out[L::OFF_VSH1] = 0x41;
  out[L::OFF_VSH2] = 0xA8;
  out[L::OFF_VSL] = 0x32;
  out[L::OFF_VCOM] = 0x30;
  return true;
}

}  // namespace display
