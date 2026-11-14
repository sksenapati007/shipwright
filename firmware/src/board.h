// Xteink X4 Classic board facts: pins, deadlines, mounting knobs. Portable (no SDK includes).
// Pin values are the SDK's XTEINK_X4_CLASSIC profile (docs/xteink-x4c-support.md).
// S4: no Shipwright pin constant may be GPIO19 or GPIO20 (USB D-/D+); enforced below.
#pragma once
#include <stdint.h>

namespace board {

// ---- Display (SPI, write-only: no MISO) ----
constexpr int EPD_SCLK = 12;
constexpr int EPD_MOSI = 11;
constexpr int EPD_CS = 13;
constexpr int EPD_DC = 14;
constexpr int EPD_RST = 10;
constexpr int EPD_BUSY = 18;  // input, active high (the C3 draft's GPIO18 ban was a C3 fact)
constexpr int RAIL_PERIPH = 1;  // master peripheral/panel rail, HIGH = on

// ---- SD (native SDMMC, 1-bit) ----
constexpr int SD_CLK = 41;
constexpr int SD_CMD = 42;
constexpr int SD_DAT0 = 40;
constexpr int SD_PWR_EN = 6;  // active low

// ---- I2C (BM8563 RTC 0x51, CW2017 gauge 0x63, QMI8658 IMU 0x6B) ----
constexpr int I2C_SDA = 39;
constexpr int I2C_SCL = 38;

// ---- Battery ----
constexpr int BATT_CHG_STAT = 21;  // active high while charging

// ---- Keys (active low). GPIO0 and GPIO3 are strapping pins. ----
constexpr int KEY_PREV = 0;   // upper side key
constexpr int KEY_NEXT = 7;   // lower side key
constexpr int KEY_LEFT = 5;
constexpr int KEY_RIGHT = 2;
constexpr int KEY_OK = 8;
constexpr int KEY_BACK = 9;
constexpr int KEY_POWER = 3;

constexpr int kPins[] = {EPD_SCLK, EPD_MOSI, EPD_CS,   EPD_DC,    EPD_RST,  EPD_BUSY, RAIL_PERIPH,
                         SD_CLK,   SD_CMD,   SD_DAT0,  SD_PWR_EN, I2C_SDA,  I2C_SCL,  BATT_CHG_STAT,
                         KEY_PREV, KEY_NEXT, KEY_LEFT, KEY_RIGHT,  KEY_OK,   KEY_BACK, KEY_POWER};
constexpr int kPinCount = sizeof(kPins) / sizeof(kPins[0]);

constexpr bool pinsAvoidUsb() {
  for (int i = 0; i < kPinCount; i++)
    if (kPins[i] == 19 || kPins[i] == 20) return false;
  return true;
}
constexpr bool pinsUnique() {
  for (int i = 0; i < kPinCount; i++)
    for (int j = i + 1; j < kPinCount; j++)
      if (kPins[i] == kPins[j]) return false;
  return true;
}
static_assert(pinsAvoidUsb(), "S4: no Shipwright pin constant may be GPIO19 or GPIO20");
static_assert(pinsUnique(), "pin table has a duplicate");
static_assert(EPD_BUSY == 18, "X4 Classic EPD BUSY is GPIO18");

// ---- Panel ----
constexpr int PANEL_NATIVE_W = 800;
constexpr int PANEL_NATIVE_H = 480;
constexpr int FB_BYTES = PANEL_NATIVE_W / 8 * PANEL_NATIVE_H;
static_assert(FB_BYTES == 48000, "framebuffer is 48,000 bytes");

// ---- Display deadlines (plan 2.5, S6): one-shot esp_timer armed around each SDK display call ----
constexpr uint32_t DISPLAY_DEADLINE_DEEP_MS = 15000;
constexpr uint32_t DISPLAY_DEADLINE_MS = 8000;

// Controller deep sleep after this much idle time (0 disables). Needs on-device confirmation.
constexpr uint32_t PANEL_IDLE_SLEEP_MS = 10000;  // 10 s: a key press after a short pause does not wait for a panel re-init

// ---- UI mounting knob ----
enum class UiOrientation : uint8_t { Portrait, PortraitInverted };
constexpr UiOrientation UI_ORIENTATION = UiOrientation::Portrait;

// ---- Timing policy (plan 2.6) ----
constexpr uint32_t NO_SLEEP_AFTER_BOOT_MS = 30000;
constexpr uint32_t TASK_WDT_S = 30;
constexpr uint32_t KEY_SAMPLE_MS = 10;
constexpr uint32_t KEY_HELD_MS = 600;

}  // namespace board
