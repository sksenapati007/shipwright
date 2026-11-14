// Device display HAL: thin wrapper over the SDK EInkDisplay (plan 2.5, S6).
// Init order follows CrossPoint setupDisplayAndFonts(): BoardConfig rail latch, applyXteinkDisplayController() once
// (VER probe, before SPI owns the pins), then EInkDisplay::begin(); a seamless re-begin adds skipInitialResync().
//
// Buffers: this file owns the two host-side buffers (my_fb = write buffer, my_prev = last displayed frame) in PSRAM.
// The SDK keeps its own pair and swaps them after every refresh, and its begin() wipes them to white, so the SDK pair is
// treated as scratch: before every SDK call the frame is copied in, and after a controller sleep both SDK buffers are
// re-seeded with the displayed frame so the next refresh still diffs correctly (OLD and NEW planes).
// ponytail: two extra 48,000 byte PSRAM copies and a memcpy per refresh (about 1 ms); alias the SDK buffers
// if PSRAM pressure ever matters (budget.h FRAMEBUFFERS).
#include <Arduino.h>
#include <BoardConfig.h>
#include <EInkDisplay.h>
#include <XteinkDetect.h>
#include <driver/gpio.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <string.h>

#include "board.h"
#include "hal/display.h"
#include "hal/display_seed.h"
#include "hal/power.h"

namespace {
constexpr uint32_t FAULT_MAGIC = 0xD15C0DEAu;

// Survives esp_restart(); garbage on cold boot, hence the magic plus its complement.
RTC_NOINIT_ATTR uint32_t g_fault_magic;
RTC_NOINIT_ATTR uint32_t g_fault_magic_inv;

bool g_captured = false;
bool g_fault_latched = false;

EInkDisplay g_sdk(board::EPD_SCLK, board::EPD_MOSI, board::EPD_CS, board::EPD_DC, board::EPD_RST, board::EPD_BUSY);
uint8_t* g_fb = nullptr;
uint8_t* g_prev = nullptr;
bool g_begun = false;
bool g_asleep = false;
bool g_probed = false;
uint8_t g_lut[112];
bool g_lut_set = false;
esp_timer_handle_t g_deadline = nullptr;

// Read-and-clear the previous boot's fault flag, once, before any display call.
void capture_fault() {
  if (g_captured) return;
  g_captured = true;
  g_fault_latched = (g_fault_magic == FAULT_MAGIC && g_fault_magic_inv == ~FAULT_MAGIC);
  g_fault_magic = 0;
  g_fault_magic_inv = 0;
}

// Deadline expiry: record the fault, stop the controller driving (RST low), restart. Runs in the esp_timer task.
void deadline_cb(void*) {
  g_fault_magic = FAULT_MAGIC;
  g_fault_magic_inv = ~FAULT_MAGIC;
  gpio_set_direction((gpio_num_t)board::EPD_RST, GPIO_MODE_OUTPUT);
  gpio_set_level((gpio_num_t)board::EPD_RST, 0);
  esp_restart();
}

void arm(uint32_t ms) {
  if (!g_deadline) {
    esp_timer_create_args_t a = {};
    a.callback = deadline_cb;
    a.name = "epd_deadline";
    if (esp_timer_create(&a, &g_deadline) != ESP_OK) g_deadline = nullptr;
  }
  if (g_deadline) esp_timer_start_once(g_deadline, (uint64_t)ms * 1000ull);
}
void disarm() {
  if (g_deadline) esp_timer_stop(g_deadline);
}

bool alloc_buffers() {
  if (g_fb && g_prev) return true;
  if (!g_fb) g_fb = (uint8_t*)hal::power::psram_alloc(board::FB_BYTES);
  if (!g_prev) g_prev = (uint8_t*)hal::power::psram_alloc(board::FB_BYTES);
  if (!g_fb || !g_prev) return false;
  memset(g_fb, 0xFF, board::FB_BYTES);
  memset(g_prev, 0xFF, board::FB_BYTES);
  return true;
}

bool sdk_begin(bool seamless) {
  BoardConfig::holdPowerRails();  // peripheral rail first, as CrossPoint setup() does
  if (!g_probed) {
    g_probed = true;
    freeink::applyXteinkDisplayController();  // UC81xx variant detection; must run before SPI claims the pins
  }
  g_sdk.begin();
  if (seamless) g_sdk.skipInitialResync();
  return g_sdk.framebufferReady();
}

// Put the displayed frame in both SDK buffers (begin() wiped them to white).
void reseed_sdk_buffers() {
  memcpy(g_sdk.getFrameBuffer(), g_prev, board::FB_BYTES);
  g_sdk.swapBuffers();
  memcpy(g_sdk.getFrameBuffer(), g_prev, board::FB_BYTES);
}

// Re-init after sleep(): seamless begin, then restore the differential baseline.
bool wake() {
  if (!g_asleep) return true;
  if (!sdk_begin(true)) return false;
  reseed_sdk_buffers();
  // UC8279: begin() marks the controller's OLD plane invalid, so the next Fast refresh became a full flash (about
  // 1.3 s) after every panel sleep (on-device session 1). Load the frame that is on the glass into the OLD plane, so
  // the next Fast refresh is a normal partial diff. This writes controller image RAM only (no LUT, no voltage).
  if (BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8279) g_sdk.cleanupGrayscaleBuffers(g_prev);
  if (g_lut_set) g_sdk.setCustomLUT(true, g_lut);  // a controller re-init drops the tuned LUT
  g_asleep = false;
  return true;
}

uint32_t deadline_for(hal::display::Mode m) {
  return m == hal::display::Mode::Deep ? board::DISPLAY_DEADLINE_DEEP_MS : board::DISPLAY_DEADLINE_MS;
}
}  // namespace

namespace hal::display {

bool begin(bool seamless) {
  capture_fault();
  if (!alloc_buffers()) return false;
  if (!sdk_begin(seamless)) return false;
  g_begun = true;
  g_asleep = false;
  // A seamless begin keeps the screen content: carry the host-held frame into the SDK buffers.
  if (seamless) reseed_sdk_buffers();
  return true;
}

// Phase 9.5 C1: the frame on the glass (written into fb() by the caller) becomes the differential baseline after a
// deep-sleep boot. Mirrors wake(): host prev buffer, both SDK buffers, UC8279 OLD plane; plus the seamless-begin flag.
bool seed_baseline() {
  if (!g_begun || !g_fb || !g_prev) return false;
  memcpy(g_prev, g_fb, board::FB_BYTES);
  g_sdk.skipInitialResync();  // begin(false) asked for a full clear on the next refresh; the glass content is known now
  reseed_sdk_buffers();
  if (BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8279) g_sdk.cleanupGrayscaleBuffers(g_prev);
  if (g_lut_set) g_sdk.setCustomLUT(true, g_lut);
  return true;
}

Info info() {
  Info i = {Ctl::Unknown, 0, false};
  switch (BoardConfig::ACTIVE.displayController) {
    case BoardConfig::DisplayController::SSD1677: i.ctl = Ctl::SSD1677; break;
    case BoardConfig::DisplayController::UC8179: i.ctl = Ctl::UC8179; break;
    case BoardConfig::DisplayController::UC8279: i.ctl = Ctl::UC8279; break;
    default: break;
  }
  const auto& d = freeink::getXteinkDisplayProbeDiag();
  i.probe_ok = d.valid;
  i.ver_id = d.ver[2];  // LUT_VER byte, the stock panel table key
  return i;
}

uint8_t* fb() { return g_fb; }
const uint8_t* prev() { return g_prev; }

bool show(Mode m, uint32_t* busy_ms) {
  if (busy_ms) *busy_ms = 0;
  if (!g_begun || !wake()) return false;
  EInkDisplay::RefreshMode rm = EInkDisplay::FAST_REFRESH;
  switch (m) {
    case Mode::Deep: rm = EInkDisplay::FULL_REFRESH; break;
    case Mode::Clean: rm = EInkDisplay::HALF_REFRESH; break;
    default: rm = EInkDisplay::FAST_REFRESH; break;  // FastSafe and Fast (a whole-panel Fast is FastSafe)
  }
  memcpy(g_sdk.getFrameBuffer(), g_fb, board::FB_BYTES);
  const int64_t t0 = esp_timer_get_time();
  arm(deadline_for(m));
  g_sdk.displayBuffer(rm);  // SDK swaps its pair afterwards
  disarm();
  if (busy_ms) *busy_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
  if (!g_sdk.displayCommitted()) return false;
  memcpy(g_prev, g_fb, board::FB_BYTES);
  return true;
}

bool show_window(int x, int y, int w, int h, uint32_t* busy_ms) {
  if (busy_ms) *busy_ms = 0;
  if (!g_begun || w <= 0 || h <= 0 || x < 0 || y < 0 || (x & 7) || (w & 7) || x + w > board::PANEL_NATIVE_W ||
      y + h > board::PANEL_NATIVE_H)
    return false;
  if (!wake()) return false;
  memcpy(g_sdk.getFrameBuffer(), g_fb, board::FB_BYTES);
  const int64_t t0 = esp_timer_get_time();
  arm(board::DISPLAY_DEADLINE_MS);
  g_sdk.displayWindow((uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h);
  disarm();
  if (busy_ms) *busy_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
  if (!g_sdk.displayCommitted()) return false;
  // displayWindow() does not swap; do it here so the SDK's previous-frame buffer matches the displayed frame,
  // as it does after displayBuffer().
  g_sdk.swapBuffers();
  const int rb = board::PANEL_NATIVE_W / 8;
  for (int row = y; row < y + h; row++) memcpy(g_prev + row * rb + x / 8, g_fb + row * rb + x / 8, (size_t)(w / 8));
  return true;
}

void sleep() {
  if (!g_begun || g_asleep) return;
  arm(board::DISPLAY_DEADLINE_MS);
  g_sdk.deepSleep();  // controller deep sleep; the next show() re-inits seamlessly
  disarm();
  g_asleep = true;
}

bool apply_tuning(const uint8_t* blob, size_t n) {
  // S6: SSD1677 only, exactly 112 bytes. The caller has already passed display::lut_check; this is the backstop.
  if (!g_begun) return false;
  if (!blob && n == 0) {  // runtime tuning-off (busy-window path): fall back to the SDK's stock waveforms
    g_lut_set = false;
    g_sdk.setCustomLUT(false, g_lut);
    return true;
  }
  if (!blob || n != 112) return false;
  if (info().ctl != Ctl::SSD1677) return false;
  memcpy(g_lut, blob, sizeof g_lut);
  g_lut_set = true;
  g_sdk.setCustomLUT(true, g_lut);
  return true;
}

bool fault_latched() {
  capture_fault();
  return g_fault_latched;
}

}  // namespace hal::display
