// A Devanagari face for the book renderer: draws the atoms of text/deva.h by shaping the syllable they stand for with
// HarfBuzz (HB_TINY build in lib/harfbuzz, one face, one font, one reused buffer, all allocated from PSRAM on first
// use), and rasterises the resulting glyphs with stb_truetype by glyph index (sub-pixel placed, max-blended into one
// bitmap per atom). Plain Devanagari codepoints that were not folded are drawn straight from the cmap.
//
// Sizing: the face measures sizePx like the Latin face next to it (same em in pixels, times DEVA_EM_BOOST), so a line
// of mixed Latin and Hindi keeps one scale. Caches follow TtfFont: direct-mapped tables in the caller's glyph arena,
// flushed wholesale when the arena fills.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <Font.h>
#include <FontArena.h>
#include <TtfFont.h>

namespace deva {

class Face : public freeink::font::RasterFont {
 public:
  Face() = default;
  Face(const Face&) = delete;
  Face& operator=(const Face&) = delete;
  ~Face() { reset(); }

  // `data` / `latin` are borrowed. `latin` is the reader face whose em the sizes follow (nullptr: own ascent+descent).
  bool init(const uint8_t* data, uint32_t len, freeink::font::Arena& arena, const uint8_t* latin, uint32_t latin_len);
  // Frees the HarfBuzz objects; the face is unusable until init() again. Call it before the glyph arena it was
  // initialised with is rewound.
  void reset();
  bool ready() const { return ready_; }

  bool hasGlyph(uint32_t cp) const override;
  int16_t advance(uint32_t cp, uint16_t sizePx, uint8_t styleFlags) override;
  int16_t lineHeight(uint16_t sizePx) override;
  int16_t ascent(uint16_t sizePx) override;
  uint32_t ligature(uint32_t left, uint32_t right, uint8_t styleFlags) override;
  const freeink::font::GlyphBitmap* rasterize(uint32_t cp, uint16_t sizePx) override;

  // Shaped glyphs of one atom or plain codepoint, in font units (tests compare these with HarfBuzz run elsewhere).
  struct Run {
    uint8_t n = 0;
    uint16_t gid[12] = {};
    int16_t x[12] = {}, y[12] = {};  // pen position + offset, y up
    int32_t adv = 0;
  };
  bool shape(uint32_t cp, Run* out);
  // Plain-Unicode syllable (at most 24 code points): the atoms cannot hold a mark after a three-consonant conjunct, so a caller that draws
  // lines itself (text/deva_line.h) shapes the whole syllable with its mark here instead of letting the mark stand alone (a dotted circle).
  bool shape_seq(const uint32_t* cps, int n, Run* out);
  const freeink::font::GlyphBitmap* rasterize_seq(const uint32_t* cps, int n, uint16_t sizePx);
  uint32_t units_per_em() const { return upem_; }
  uint32_t shapes_done() const { return shapes_; }  // HarfBuzz calls so far (cache effectiveness)

 private:
  struct Impl;  // stb font info + HarfBuzz handles
  struct ShapeSlot {
    uint32_t key = 0xFFFFFFFF;
    Run run;
  };
  struct GlyphSlot {
    uint64_t key = UINT64_MAX;
    freeink::font::GlyphBitmap glyph{};
  };
  float scale_for(uint16_t sizePx) const;
  const Run* cached(uint32_t cp);
  bool shape_uncached(uint32_t cp, Run* out);
  bool shape_run(const uint32_t* cps, int n, Run* out);
  const freeink::font::GlyphBitmap* raster_run(const Run& run, uint64_t key, GlyphSlot& slot, uint16_t sizePx);
  void flush_glyphs();

  bool ready_ = false;
  Impl* impl_ = nullptr;
  freeink::font::Arena* arena_ = nullptr;
  size_t base_ = 0;
  ShapeSlot* shapes_tab_ = nullptr;
  GlyphSlot* glyphs_ = nullptr;
  uint32_t upem_ = 1000;
  int asc_ = 0, desc_ = 0, gap_ = 0;
  float em_ratio_ = 1.f;  // pixel em per sizePx
  uint32_t shapes_ = 0;
  static constexpr uint32_t kShapeSlots = 256;
  static constexpr uint32_t kGlyphSlots = 128;
};

// Em of the Devanagari face relative to the Latin face's em: Devanagari at the same em looks small beside Latin.
constexpr float DEVA_EM_BOOST = 1.12f;

}  // namespace deva
