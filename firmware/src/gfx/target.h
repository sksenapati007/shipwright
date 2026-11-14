// Drawing target over the native 800x480 framebuffer (plan 2.4, 2.6). Thin wrapper on the SDK's DisplayTarget so
// screens draw in the logical (portrait) space and never think about the panel's native orientation.
// Portable: no Arduino or HAL includes. Fonts: JetBrains Mono Medium 20 / 16 and Bold 20 (src/gfx/fonts, committed).
#pragma once
#include <stdint.h>

#include <FreeInkUIDisplayTarget.h>

#include "board.h"
#include "budget.h"

namespace gfx {

constexpr int NATIVE_W = board::PANEL_NATIVE_W;
constexpr int NATIVE_H = board::PANEL_NATIVE_H;
constexpr int NATIVE_STRIDE = NATIVE_W / 8;
constexpr int W = NATIVE_H;  // logical portrait width
constexpr int H = NATIVE_W;  // logical portrait height
constexpr int LOGICAL_STRIDE = W / 8;
static_assert(NATIVE_STRIDE * NATIVE_H == 48000 && LOGICAL_STRIDE * H == 48000, "48,000 byte frames");

enum class Font : uint8_t { Body = 0, Small = 1, Bold = 2 };
enum class Ink : uint8_t { Black, White, Gray };

class Target {
 public:
  explicit Target(uint8_t* native_fb) : Target(native_fb, board::UI_ORIENTATION) {}
  Target(uint8_t* native_fb, board::UiOrientation o);
  // Any SDK orientation, including the two landscape ones (reader landscape: logical 800 x 480). Landscape
  // CounterClockwise = native; LandscapeClockwise = 180 degrees.
  Target(uint8_t* native_fb, freeink::ui::Orientation o);
  int width() const { return w_; }    // logical size (480 x 800 portrait, 800 x 480 landscape)
  int height() const { return h_; }
  void clear();  // all white
  // Text with its top-left at (x, y). Returns the advance width.
  int text(int x, int y, const char* s, Font f = Font::Small, Ink ink = Ink::Black);
  int text_width(const char* s, Font f = Font::Small) const;
  int line_h(Font f = Font::Small) const;
  void fill(int x, int y, int w, int h, Ink ink);
  void frame(int x, int y, int w, int h, int thickness = 2);
  void hline(int x, int y, int w, int thickness = 1);
  // One logical pixel (out of range is ignored).
  void pixel(int x, int y, Ink ink);
  // Packed 1-bit rows (MSB first, `stride` bytes per row). Bit set = white (the frame convention); only black bits are
  // drawn when `transparent`, otherwise white bits are painted white too. ponytail: per-pixel fills, a few ms for
  // ship art; add a byte-wise native blit if a profile shows it.
  void blit(int x, int y, int w, int h, const uint8_t* rows, int stride, bool transparent = false);

 private:
  freeink::ui::DisplayTarget t_;
  int w_ = W, h_ = H;
};

// Logical size for an SDK orientation.
constexpr bool is_landscape(freeink::ui::Orientation o) {
  return o == freeink::ui::Orientation::LandscapeClockwise || o == freeink::ui::Orientation::LandscapeCounterClockwise;
}

// Logical (portrait) pixel to native framebuffer pixel for one mounting orientation. False when outside W x H.
// Same transform as the SDK DisplayTarget (Portrait = 90 deg CW).
bool to_native(int x, int y, board::UiOrientation o, int* nx, int* ny);

// Rotates a native frame into the logical (portrait) bitmap, LOGICAL_STRIDE bytes per row, 1 = white.
// `out` must hold LOGICAL_STRIDE * H bytes. Used for PNG output (simulator, tests).
void to_logical(const uint8_t* native, uint8_t* out);
void to_logical(const uint8_t* native, uint8_t* out, board::UiOrientation o);

// ---- QR (gfx/qr.cpp, nayuki qrcodegen) ----
constexpr int QR_MAX_TEXT = (int)budget::QR_TEXT_MAX;  // bytes (ship API limit, plan 3.1)
constexpr int QR_QUIET = 4;       // quiet-zone modules each side
// Draws a QR code for `text` (ECC low) with its top-left at (x, y), scaled to the largest integer module size that
// fits a `box` x `box` square (quiet zone included, white background painted). Returns the drawn size in pixels
// (<= box), or 0 when the text is empty or longer than QR_MAX_TEXT, or the code does not fit even at 1 px per module.
int qr_draw(Target& t, int x, int y, int box, const char* text);

}  // namespace gfx
