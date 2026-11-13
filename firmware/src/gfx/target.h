// Drawing target over the native 800x480 framebuffer (plan 2.4, 2.6). Thin wrapper on the SDK's DisplayTarget so
// screens draw in the logical (portrait) space and never think about the panel's native orientation.
// Portable: no Arduino or HAL includes. Fonts: Noto Sans 20 / 14 / 20 bold (src/gfx/fonts, committed).
#pragma once
#include <stdint.h>

#include <FreeInkUIDisplayTarget.h>

#include "board.h"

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
  explicit Target(uint8_t* native_fb);
  void clear();  // all white
  // Text with its top-left at (x, y). Returns the advance width.
  int text(int x, int y, const char* s, Font f = Font::Small, Ink ink = Ink::Black);
  int text_width(const char* s, Font f = Font::Small) const;
  int line_h(Font f = Font::Small) const;
  void fill(int x, int y, int w, int h, Ink ink);
  void frame(int x, int y, int w, int h, int thickness = 2);
  void hline(int x, int y, int w, int thickness = 1);

 private:
  freeink::ui::DisplayTarget t_;
};

// Rotates a native frame into the logical (portrait) bitmap, LOGICAL_STRIDE bytes per row, 1 = white.
// `out` must hold LOGICAL_STRIDE * H bytes. Used for PNG output (simulator, tests).
void to_logical(const uint8_t* native, uint8_t* out);

}  // namespace gfx
