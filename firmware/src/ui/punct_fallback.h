// Glyph fallback for typographic punctuation the bitmap UI fonts do not contain (they cover U+0020..U+017F).
// News headlines, GitHub titles and web text use curly quotes, dashes, special spaces and a few symbols; without this
// the SDK draws a missing-glyph box for each (owner report, session 1). The stand-in is drawn from the same bitmap
// font as the text around it: ' " - . and short ASCII sequences such as "EUR" or "->".
//
// Register on a DisplayTarget with target.setGlyphFallback(&fb) after its fonts are set, and add every font the target
// uses with add(): the SDK asks with the slot's line height (BitmapFont::yAdvance), so the first added font with that
// line height draws the stand-in (a bold slot may get its regular twin: same metrics, a punctuation mark only).
#pragma once
#include <FreeInkUIDisplayTarget.h>
#include <FreeInkUIFont.h>
#include <stdint.h>

namespace ui {

// The ASCII (or Latin-1) stand-in for a codepoint, "" for zero-width characters, nullptr when there is none.
const char* punct_standin(uint32_t cp);

class PunctFallback final : public freeink::ui::RuntimeGlyphSource {
 public:
  static constexpr int kMaxFonts = 8;
  void add(const freeink::ui::BitmapFont& f);
  bool glyph(uint32_t codepoint, uint16_t pixelSize, Glyph* out) override;
  int16_t advance(uint32_t codepoint, uint16_t pixelSize) override;

 private:
  const freeink::ui::BitmapFont* font_for(uint16_t pixel_size) const;
  const freeink::ui::BitmapFont* fonts_[kMaxFonts] = {};
  int n_ = 0;
};

}  // namespace ui
