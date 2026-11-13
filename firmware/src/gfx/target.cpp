#include "gfx/target.h"

#include <string.h>

#include "gfx/fonts/NotoSans14Font.h"
#include "gfx/fonts/NotoSans20BoldFont.h"
#include "gfx/fonts/NotoSans20Font.h"

namespace gfx {
namespace ui = freeink::ui;

static ui::Orientation orientation() {
  return board::UI_ORIENTATION == board::UiOrientation::Portrait ? ui::Orientation::Portrait
                                                                 : ui::Orientation::PortraitInverted;
}

Target::Target(uint8_t* fb) : t_(fb, NATIVE_W, NATIVE_H, NATIVE_STRIDE, orientation()) {
  t_.setFont(0, ui::kNotoSans20Font);
  t_.setFont(1, ui::kNotoSans14Font);
  t_.setFont(2, ui::kNotoSans20BoldFont);
}

void Target::clear() { t_.fill(ui::Rect{0, 0, W, H}, ui::Paint::solid(ui::Color::White)); }

static ui::Color color_of(Ink i) {
  switch (i) {
    case Ink::White: return ui::Color::White;
    case Ink::Gray: return ui::Color::LightGray;
    default: return ui::Color::Black;
  }
}

int Target::line_h(Font f) const { return t_.lineHeight((ui::FontId)f); }

int Target::text_width(const char* s, Font f) const {
  return t_.measureText((ui::FontId)f, s, ui::TextStyle{}).width;
}

int Target::text(int x, int y, const char* s, Font f, Ink ink) {
  ui::TextStyle st;
  st.font = (ui::FontId)f;
  st.color = color_of(ink);
  int w = text_width(s, f);
  t_.text(ui::Rect{(int16_t)x, (int16_t)y, (int16_t)(w + 2), (int16_t)line_h(f)}, s, st);
  return w;
}

void Target::fill(int x, int y, int w, int h, Ink ink) {
  t_.fill(ui::Rect{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h}, ui::Paint::solid(color_of(ink)));
}

void Target::frame(int x, int y, int w, int h, int th) {
  fill(x, y, w, th, Ink::Black);
  fill(x, y + h - th, w, th, Ink::Black);
  fill(x, y, th, h, Ink::Black);
  fill(x + w - th, y, th, h, Ink::Black);
}

void Target::hline(int x, int y, int w, int th) { fill(x, y, w, th, Ink::Black); }

void to_logical(const uint8_t* native, uint8_t* out) {
  memset(out, 0xFF, (size_t)LOGICAL_STRIDE * H);
  const bool portrait = board::UI_ORIENTATION == board::UiOrientation::Portrait;
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      // Same transforms as the SDK's DisplayTarget::plot (Portrait = 90 deg CW).
      const int px = portrait ? y : NATIVE_W - 1 - y;
      const int py = portrait ? NATIVE_H - 1 - x : x;
      const bool white = (native[py * NATIVE_STRIDE + (px >> 3)] >> (7 - (px & 7))) & 1;
      if (!white) out[y * LOGICAL_STRIDE + (x >> 3)] &= (uint8_t)~(0x80 >> (x & 7));
    }
}

}  // namespace gfx
