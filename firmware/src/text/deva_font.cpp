#include <climits>
#include <math.h>
#include <new>
#include <stdlib.h>
#include <string.h>

#include "text/deva_font.h"

#include "hal/power.h"
#include "text/deva.h"

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../../vendor/freeink-sdk/libs/font/FreeInkFont/third_party/stb/stb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <hb.h>

// HarfBuzz allocates through these (lib/harfbuzz is built with HB_CUSTOM_MALLOC): PSRAM, each block carries a header with
// its size and where it came from. HarfBuzz also keeps a few process-wide singletons (default font funcs, ...) that are
// created on first use and never freed; warm_hb() creates them once from the C heap (a few hundred bytes) so they are
// neither counted against the reader's PSRAM nor lost when a host test rewinds the PSRAM model.
namespace {
constexpr size_t HB_HDR = 16;
bool g_persist = false;
void* sw_alloc(size_t n) {
  if (n == 0) n = 1;
  uint8_t* p = (uint8_t*)(g_persist ? malloc(n + HB_HDR) : hal::power::psram_alloc(n + HB_HDR));
  if (!p) return nullptr;
  uint64_t hdr[2] = {(uint64_t)n, g_persist ? 1u : 0u};
  memcpy(p, hdr, sizeof hdr);
  return p + HB_HDR;
}
void sw_free(void* q) {
  if (!q) return;
  uint8_t* p = (uint8_t*)q - HB_HDR;
  uint64_t hdr[2];
  memcpy(hdr, p, sizeof hdr);
  if (hdr[1]) free(p);
  else hal::power::psram_free_block(p);
}
}  // namespace
extern "C" {
void* hb_malloc_impl(size_t n) { return sw_alloc(n); }
void* hb_calloc_impl(size_t a, size_t b) {
  if (b != 0 && a > (size_t)-1 / b) return nullptr;
  void* p = sw_alloc(a * b);
  if (p) memset(p, 0, a * b);
  return p;
}
void* hb_realloc_impl(void* q, size_t n) {
  if (!q) return sw_alloc(n);
  if (n == 0) {
    sw_free(q);
    return nullptr;
  }
  uint64_t hdr[2];
  memcpy(hdr, (uint8_t*)q - HB_HDR, sizeof hdr);
  void* np = sw_alloc(n);
  if (!np) return nullptr;
  memcpy(np, q, hdr[0] < n ? (size_t)hdr[0] : n);
  sw_free(q);
  return np;
}
void hb_free_impl(void* q) { sw_free(q); }
}

namespace deva {

struct Face::Impl {
  stbtt_fontinfo info;
  const uint8_t* data = nullptr;
  uint32_t len = 0;
  hb_blob_t* blob = nullptr;
  hb_face_t* face = nullptr;
  hb_font_t* font = nullptr;
  hb_buffer_t* buf = nullptr;
};

namespace {
// Runs one shape on a throw-away face so HarfBuzz's lazily created singletons exist before the first real use.
void warm_hb(const uint8_t* data, uint32_t len) {
  static bool done = false;
  if (done) return;
  done = true;
  g_persist = true;
  hb_blob_t* blob = hb_blob_create((const char*)data, len, HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  hb_face_t* face = hb_face_create(blob, 0);
  hb_font_t* font = hb_font_create(face);
  hb_buffer_t* buf = hb_buffer_create();
  const uint32_t cps[3] = {0x915, 0x94D, 0x937};
  hb_buffer_add_utf32(buf, cps, 3, 0, 3);
  hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
  hb_buffer_set_script(buf, HB_SCRIPT_DEVANAGARI);
  hb_shape(font, buf, nullptr, 0);
  hb_buffer_destroy(buf);
  hb_font_destroy(font);
  hb_face_destroy(face);
  hb_blob_destroy(blob);
  g_persist = false;
}

// head.unitsPerEm via stb's table finder (1000 when absent).
uint32_t head_upem(const uint8_t* data, int fontstart) {
  stbtt_uint32 head = stbtt__find_table((stbtt_uint8*)data, (stbtt_uint32)fontstart, "head");
  return head ? (uint32_t)ttUSHORT((stbtt_uint8*)data + head + 18) : 1000u;
}
}  // namespace

bool Face::init(const uint8_t* data, uint32_t len, freeink::font::Arena& arena, const uint8_t* latin, uint32_t latin_len) {
  reset();
  if (!data || len < 12) return false;
  // The handle block lives in the caller's glyph arena (no PSRAM is touched until a syllable is first shaped).
  void* mem = arena.alloc(sizeof(Impl), alignof(Impl));
  if (!mem) return false;
  impl_ = new (mem) Impl();
  impl_->data = data;
  impl_->len = len;
  const int off = stbtt_GetFontOffsetForIndex(data, 0);
  if (off < 0 || !stbtt_InitFont(&impl_->info, data, off)) {
    reset();
    return false;
  }
  upem_ = head_upem(data, off);
  stbtt_GetFontVMetrics(&impl_->info, &asc_, &desc_, &gap_);
  em_ratio_ = 1.f;
  if (latin && latin_len >= 12) {
    stbtt_fontinfo li;
    const int lo = stbtt_GetFontOffsetForIndex(latin, 0);
    if (lo >= 0 && stbtt_InitFont(&li, latin, lo)) {
      int a = 0, d = 0, g = 0;
      stbtt_GetFontVMetrics(&li, &a, &d, &g);
      const uint32_t lu = head_upem(latin, lo);
      if (a - d > 0) em_ratio_ = (float)lu / (float)(a - d);
    }
  }
  arena_ = &arena;
  shapes_tab_ = arena.allocArray<ShapeSlot>(kShapeSlots);
  glyphs_ = arena.allocArray<GlyphSlot>(kGlyphSlots);
  if (!shapes_tab_ || !glyphs_) {
    reset();
    return false;
  }
  for (uint32_t i = 0; i < kShapeSlots; i++) shapes_tab_[i] = ShapeSlot();
  for (uint32_t i = 0; i < kGlyphSlots; i++) glyphs_[i] = GlyphSlot();
  base_ = arena.mark();
  ready_ = true;
  return true;
}

void Face::reset() {
  ready_ = false;
  if (impl_) {
    if (impl_->buf) hb_buffer_destroy(impl_->buf);
    if (impl_->font) hb_font_destroy(impl_->font);
    if (impl_->face) hb_face_destroy(impl_->face);
    if (impl_->blob) hb_blob_destroy(impl_->blob);
    impl_->~Impl();  // the block itself belongs to the arena
    impl_ = nullptr;
  }
  shapes_tab_ = nullptr;
  glyphs_ = nullptr;
  arena_ = nullptr;
  shapes_ = 0;
}

float Face::scale_for(uint16_t sizePx) const { return (float)sizePx * em_ratio_ * DEVA_EM_BOOST / (float)upem_; }

int16_t Face::lineHeight(uint16_t sizePx) {
  if (!ready_) return (int16_t)sizePx;
  return (int16_t)((asc_ - desc_ + gap_) * scale_for(sizePx) + 0.5f);
}
int16_t Face::ascent(uint16_t sizePx) {
  if (!ready_) return (int16_t)sizePx;
  return (int16_t)(asc_ * scale_for(sizePx) + 0.5f);
}

uint32_t Face::ligature(uint32_t left, uint32_t right, uint8_t) { return ready_ ? fold(left, right) : 0; }

bool Face::hasGlyph(uint32_t cp) const {
  if (!ready_) return false;
  if (is_atom(cp)) return true;
  if (!is_deva(cp)) return false;
  return stbtt_FindGlyphIndex(&impl_->info, (int)cp) != 0;
}

bool Face::shape_uncached(uint32_t cp, Run* out) {
  *out = Run();
  uint32_t cps[MAX_UNFOLD];
  int n = unfold(cp, cps);
  if (n <= 0) {  // a plain codepoint is shaped alone too: the font composes some of them (EE, UU, vocalic R) in GSUB
    if (!is_deva(cp) || stbtt_FindGlyphIndex(&impl_->info, (int)cp) == 0) return false;
    cps[0] = cp;
    n = 1;
  }
  return shape_run(cps, n, out);
}

bool Face::shape_run(const uint32_t* cps, int n, Run* out) {
  *out = Run();
  if (!ready_ || n <= 0 || n > 24) return false;
  Impl& m = *impl_;
  if (!m.blob) {
    warm_hb(m.data, m.len);
    m.blob = hb_blob_create((const char*)m.data, m.len, HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    m.face = hb_face_create(m.blob, 0);
    m.font = hb_font_create(m.face);
    m.buf = hb_buffer_create();
    if (!m.blob || !m.face || !m.font || !m.buf) return false;
    hb_font_set_scale(m.font, (int)upem_, (int)upem_);
  }
  hb_buffer_clear_contents(m.buf);
  hb_buffer_add_utf32(m.buf, cps, (unsigned)n, 0, n);
  hb_buffer_set_direction(m.buf, HB_DIRECTION_LTR);
  hb_buffer_set_script(m.buf, HB_SCRIPT_DEVANAGARI);
  // No language: hb_language_from_string() keeps a process-wide table in the allocator and the font's locl rules for
  // Marathi differ only in a few letter shapes; Hindi is the default of every Noto Devanagari face.
  hb_shape(m.font, m.buf, nullptr, 0);
  shapes_++;
  unsigned cnt = 0;
  const hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(m.buf, &cnt);
  const hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(m.buf, nullptr);
  int32_t pen = 0;
  for (unsigned i = 0; i < cnt; i++) {
    if (out->n < 12 && gi[i].codepoint != 0) {  // glyph 0 is .notdef: nothing to draw
      out->gid[out->n] = (uint16_t)gi[i].codepoint;
      out->x[out->n] = (int16_t)(pen + gp[i].x_offset);
      out->y[out->n] = (int16_t)gp[i].y_offset;
      out->n++;
    }
    pen += gp[i].x_advance;
  }
  out->adv = pen;
  return out->n > 0;
}

const Face::Run* Face::cached(uint32_t cp) {
  if (!ready_) return nullptr;
  ShapeSlot& s = shapes_tab_[(cp * 2654435761u >> 8) % kShapeSlots];
  if (s.key == cp) return &s.run;
  if (!shape_uncached(cp, &s.run)) {
    s.key = 0xFFFFFFFF;
    return nullptr;
  }
  s.key = cp;
  return &s.run;
}

bool Face::shape(uint32_t cp, Run* out) {
  const Run* r = cached(cp);
  if (!r) return false;
  *out = *r;
  return true;
}

int16_t Face::advance(uint32_t cp, uint16_t sizePx, uint8_t) {
  const Run* r = cached(cp);
  return r ? (int16_t)(r->adv * scale_for(sizePx) + 0.5f) : 0;
}

void Face::flush_glyphs() {
  arena_->release(base_);
  for (uint32_t i = 0; i < kGlyphSlots; i++) glyphs_[i] = GlyphSlot();
}

const freeink::font::GlyphBitmap* Face::rasterize(uint32_t cp, uint16_t sizePx) {
  if (!ready_) return nullptr;
  const uint64_t key = ((uint64_t)cp << 16) | sizePx;
  GlyphSlot& slot = glyphs_[(cp * 31u + sizePx) % kGlyphSlots];
  if (slot.key == key) return &slot.glyph;
  const Run* rp = cached(cp);
  if (!rp) return nullptr;
  const Run run = *rp;  // the shape cache may be overwritten by nothing below, but keep the glyph list on the stack
  return raster_run(run, key, slot, sizePx);
}

// A syllable given as plain Unicode (an atom's text plus marks the atoms cannot hold, e.g. a conjunct followed by anusvara). The shape is
// not cached (callers keep the Run); the bitmap is, under a key made from the code points.
bool Face::shape_seq(const uint32_t* cps, int n, Run* out) { return shape_run(cps, n, out); }

const freeink::font::GlyphBitmap* Face::rasterize_seq(const uint32_t* cps, int n, uint16_t sizePx) {
  if (!ready_ || n <= 0) return nullptr;
  uint32_t h = 2166136261u;
  for (int i = 0; i < n; i++) h = (h ^ cps[i]) * 16777619u;
  const uint64_t key = (1ull << 63) | ((uint64_t)h << 16) | sizePx;
  GlyphSlot& slot = glyphs_[(h * 31u + sizePx) % kGlyphSlots];
  if (slot.key == key) return &slot.glyph;
  Run run;
  if (!shape_run(cps, n, &run)) return nullptr;
  return raster_run(run, key, slot, sizePx);
}

const freeink::font::GlyphBitmap* Face::raster_run(const Run& run, uint64_t key, GlyphSlot& slot, uint16_t sizePx) {
  const float s = scale_for(sizePx);
  struct Box { int x0, y0, x1, y1, ix, iy; float fx, fy; };
  Box box[12];
  int ux0 = INT_MAX, uy0 = INT_MAX, ux1 = INT_MIN, uy1 = INT_MIN;
  for (int i = 0; i < run.n; i++) {
    const float gx = run.x[i] * s, gy = -run.y[i] * s;
    Box& b = box[i];
    b.ix = (int)floorf(gx);
    b.iy = (int)floorf(gy);
    b.fx = gx - (float)b.ix;
    b.fy = gy - (float)b.iy;
    stbtt_GetGlyphBitmapBoxSubpixel(&impl_->info, run.gid[i], s, s, b.fx, b.fy, &b.x0, &b.y0, &b.x1, &b.y1);
    b.x0 += b.ix; b.x1 += b.ix; b.y0 += b.iy; b.y1 += b.iy;
    if (b.x1 <= b.x0 || b.y1 <= b.y0) continue;
    if (b.x0 < ux0) ux0 = b.x0;
    if (b.y0 < uy0) uy0 = b.y0;
    if (b.x1 > ux1) ux1 = b.x1;
    if (b.y1 > uy1) uy1 = b.y1;
  }
  const int w = ux1 > ux0 ? ux1 - ux0 : 0, h = uy1 > uy0 ? uy1 - uy0 : 0;
  uint8_t* px = nullptr;
  if (w > 0 && h > 0) {
    // One block: the atom bitmap, then scratch for the largest single glyph. Nothing is allocated after it, so a full
    // arena can never drop a glyph half way through; on failure the cache is flushed and the block requested again.
    const size_t need = (size_t)w * h;
    size_t tmpmax = 0;
    for (int i = 0; i < run.n; i++) {
      const size_t t = (size_t)(box[i].x1 - box[i].x0 > 0 ? box[i].x1 - box[i].x0 : 0) *
                       (size_t)(box[i].y1 - box[i].y0 > 0 ? box[i].y1 - box[i].y0 : 0);
      if (t > tmpmax) tmpmax = t;
    }
    for (int attempt = 0; attempt < 2 && !px; attempt++) {
      px = (uint8_t*)arena_->alloc(need + tmpmax, 1);
      if (!px) flush_glyphs();
    }
    if (!px) return nullptr;
    uint8_t* tmp = px + need;
    memset(px, 0, need);
    for (int i = 0; i < run.n; i++) {
      const Box& b = box[i];
      const int gw = b.x1 - b.x0, gh = b.y1 - b.y0;
      if (gw <= 0 || gh <= 0) continue;
      memset(tmp, 0, (size_t)gw * gh);
      stbtt_MakeGlyphBitmapSubpixel(&impl_->info, tmp, gw, gh, gw, s, s, b.fx, b.fy, run.gid[i]);
      for (int yy = 0; yy < gh; yy++) {
        uint8_t* d = px + (size_t)(b.y0 - uy0 + yy) * w + (b.x0 - ux0);
        const uint8_t* sp = tmp + (size_t)yy * gw;
        for (int xx = 0; xx < gw; xx++)
          if (sp[xx] > d[xx]) d[xx] = sp[xx];
      }
    }
    arena_->release(arena_->mark() - tmpmax);  // the scratch tail goes back, the bitmap stays
  }
  slot.key = key;
  slot.glyph.pixels = px;
  slot.glyph.width = (uint16_t)w;
  slot.glyph.height = (uint16_t)h;
  slot.glyph.xoff = (int16_t)(w ? ux0 : 0);
  slot.glyph.yoff = (int16_t)(h ? uy0 : 0);
  slot.glyph.advance = (int16_t)(run.adv * s + 0.5f);
  return &slot.glyph;
}

}  // namespace deva
