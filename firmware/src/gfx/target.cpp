#include "ui/punct_fallback.h"
#include "gfx/target.h"

#include <string.h>

#include "gfx/fonts/JetBrains16Font.h"
#include "gfx/fonts/JetBrains20BoldFont.h"
#include "gfx/fonts/JetBrains20Font.h"

namespace gfx {
namespace ui = freeink::ui;

static ui::Orientation orientation(board::UiOrientation o) {
  return o == board::UiOrientation::Portrait ? ui::Orientation::Portrait : ui::Orientation::PortraitInverted;
}

Target::Target(uint8_t* fb, board::UiOrientation o) : Target(fb, orientation(o)) {}

Target::Target(uint8_t* fb, ui::Orientation o) : t_(fb, NATIVE_W, NATIVE_H, NATIVE_STRIDE, o) {
  w_ = is_landscape(o) ? NATIVE_W : NATIVE_H;
  h_ = is_landscape(o) ? NATIVE_H : NATIVE_W;
  t_.setFont(0, ui::kJetBrains20Font);
  t_.setFont(1, ui::kJetBrains16Font);
  t_.setFont(2, ui::kJetBrains20BoldFont);
  static ::ui::PunctFallback pfb;  // curly quotes, dashes, special spaces (ui/punct_fallback.h)
  static bool init = false;
  if (!init) {
    init = true;
    pfb.add(ui::kJetBrains20Font);
    pfb.add(ui::kJetBrains16Font);
  }
  t_.setGlyphFallback(&pfb);
}

void Target::clear() { t_.fill(ui::Rect{0, 0, (int16_t)w_, (int16_t)h_}, ui::Paint::solid(ui::Color::White)); }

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

void Target::pixel(int x, int y, Ink ink) {
  if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
  fill(x, y, 1, 1, ink);
}

void Target::blit(int x, int y, int w, int h, const uint8_t* rows, int stride, bool transparent) {
  if (!rows || w <= 0 || h <= 0 || stride < (w + 7) / 8) return;
  for (int j = 0; j < h; j++)
    for (int i = 0; i < w; i++) {
      const bool white = (rows[j * stride + (i >> 3)] >> (7 - (i & 7))) & 1;
      if (!white) pixel(x + i, y + j, Ink::Black);
      else if (!transparent) pixel(x + i, y + j, Ink::White);
    }
}

bool to_native(int x, int y, board::UiOrientation o, int* nx, int* ny) {
  if (x < 0 || y < 0 || x >= W || y >= H) return false;
  const bool portrait = o == board::UiOrientation::Portrait;
  *nx = portrait ? y : NATIVE_W - 1 - y;
  *ny = portrait ? NATIVE_H - 1 - x : x;
  return true;
}

void to_logical(const uint8_t* native, uint8_t* out) { to_logical(native, out, board::UI_ORIENTATION); }

void to_logical(const uint8_t* native, uint8_t* out, board::UiOrientation o) {
  memset(out, 0xFF, (size_t)LOGICAL_STRIDE * H);
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      int px, py;
      to_native(x, y, o, &px, &py);
      const bool white = (native[py * NATIVE_STRIDE + (px >> 3)] >> (7 - (px & 7))) & 1;
      if (!white) out[y * LOGICAL_STRIDE + (x >> 3)] &= (uint8_t)~(0x80 >> (x & 7));
    }
}

}  // namespace gfx
