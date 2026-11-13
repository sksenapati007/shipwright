// Display limits (plan 2.5, S6). Portable, no SDK includes. Every number here is a hard ceiling for lut_check.
//
// DATASHEET STATUS: the voltage ceilings are the stock values the SDK already drives this panel family with
// (FreeInkDisplay src/lut/Ssd1677Luts.h: VGH 0x17, VSH1 0x41, VSH2 0xA8, VSL 0x32, VCOM 0x30). The plan requires
// checking each limit against the SSD1677 datasheet and recording the page reference here; the datasheet was not
// available to the implementer, so no page reference exists yet and the stock values are used as the ceiling.
// If the datasheet is stricter, the stricter value wins.
//
// USER DECISION 2026-11-14: the stock values are accepted as the hard ceiling.
// The user's unit's controller is NOT known yet (X4 Classic ships SSD1677, UC8179 or UC8279 per unit; the FreeInk
// fallback for units without hw_calib, like this one, is UC8279). The reference below is the ORIGINAL X4 (C3) panel,
// used only as a sanity check for SSD1677 units:
// Good Display GDEQ0426T82 spec Rev 1.0 (2023-02-15), p.7 section 7.2 "Panel DC Characteristics":
// Vgh +20 V (19.5..20.5), Vgl -20 V, VSH +15 V, VSL -15 V, VCOM -2.0 V typ. Decoded with the SSD1680/SSD1681 register
// encodings (VGH 0x17 = 20 V, VSH1 0x41 = 15 V, VSL 0x32 = -15 V, VCOM 0x30 = -1.2 V), the stock values sit at the
// panel's rated voltages, never above. UNCONFIRMED: that SSD1677 uses the same register encodings (SSD1677 datasheet
// not obtained). Tuning may only change timing (TP/RP/frame rate), never exceed these voltages.
// Applies only if the Phase 1 probe reports an SSD1677; UC8179/UC8279 units get no tuning in v1 (S6).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace display::limits {

// Blob layout (SDK PaperMonoDriver WaveLut): [0..49] 5 entries x 10 groups of VS bytes (4 phases x 2 bits),
// [50..99] 10 groups x {TP_A, TP_B, TP_C, TP_D, RP}, [100..104] frame-rate nibbles, [105..109] VGH VSH1 VSH2 VSL VCOM,
// [110..111] reserved.
constexpr size_t BLOB_LEN = 112;
constexpr int ENTRIES = 5;
constexpr int GROUPS = 10;
constexpr int VS_BYTES_PER_ENTRY = 10;
constexpr int OFF_TP = 50;
constexpr int OFF_RATE = 100;
constexpr int OFF_VGH = 105, OFF_VSH1 = 106, OFF_VSH2 = 107, OFF_VSL = 108, OFF_VCOM = 109;

// Entry 0 is the unchanged-pixel row and entry 4 is VCOM: both must be all zero.
// ponytail: entry 0 = "unchanged", taken from the SDK tables (stock row 0 is all zero); entry 3 is a driven class.
// If the controller maps unchanged pixels to another entry on a given panel, extend the list.
constexpr int ENTRY_UNCHANGED = 0;
constexpr int ENTRY_VCOM = 4;

constexpr uint8_t VGH_MAX = 0x17;
constexpr uint8_t VSH1_MAX = 0x41;
constexpr uint8_t VSH2_MAX = 0xA8;
constexpr uint8_t VSL_MAX = 0x32;
constexpr uint8_t VCOM_EXACT = 0x30;

constexpr int FRAMES_MAX = 64;  // sum over groups of (TP_A+TP_B+TP_C+TP_D) * (RP+1)

// Frame-rate bytes the SDK tables use (grayscale 0x8F, Metalio fast 0x22, post-clean 0x88, Picco 0x18).
constexpr uint8_t kRateBytes[] = {0x22, 0x88, 0x8F, 0x18};

// Panel
constexpr int PANEL_W = 800;
constexpr int PANEL_H = 480;
constexpr int WINDOW_MAX_PERCENT = 40;  // windowed refresh only when the dirty box is under this share of the panel
constexpr int CLEAN_EVERY_MIN = 1, CLEAN_EVERY_MAX = 30, CLEAN_EVERY_DEFAULT = 8;
constexpr int FAULTS_UNRESPONSIVE = 3;  // consecutive latched faults at boot
// busy-time window around the expected value: [expected/3, expected*3]
constexpr uint32_t BUSY_LOW_DIV = 3, BUSY_HIGH_MUL = 3;

}  // namespace display::limits
