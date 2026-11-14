// test_deva (Phase 9, D1): Devanagari (Hindi) book text. Atom fold/unfold, shaping against HarfBuzz references, a Hindi
// fixture EPUB through the reader session (position preservation, goldens at two sizes), Latin untouched.
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <unity.h>

#include "hal/host/hooks.h"
#include <sys/stat.h>
#include <unistd.h>

#include <render/PageRenderer.h>

#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "reader/pager.h"
#include "reader/search.h"
#include "reader/select.h"
#include "reader/session.h"
#include "sys/settings.h"
#include "text/deva.h"
#include "text/deva_font.h"

using freeink::font::Arena;

void setUp() {}
void tearDown() {}

static std::vector<uint32_t> utf32(const char* s) {
  std::vector<uint32_t> v;
  const unsigned char* p = (const unsigned char*)s;
  while (*p) {
    uint32_t cp, n;
    if (*p >= 0xF0) { cp = *p & 7; n = 3; }
    else if (*p >= 0xE0) { cp = *p & 15; n = 2; }
    else if (*p >= 0xC0) { cp = *p & 31; n = 1; }
    else { cp = *p; n = 0; }
    p++;
    while (n--) cp = (cp << 6) | (*p++ & 63);
    v.push_back(cp);
  }
  return v;
}

// Folds a string left to right the way the layout does (ligature() while it returns non-zero).
static std::vector<uint32_t> fold_all(const std::vector<uint32_t>& in) {
  std::vector<uint32_t> out;
  size_t i = 0;
  while (i < in.size()) {
    uint32_t cp = in[i++];
    while (i < in.size()) {
      uint32_t a = deva::fold(cp, in[i]);
      if (!a) break;
      cp = a;
      i++;
    }
    out.push_back(cp);
  }
  return out;
}
static std::vector<uint32_t> unfold_all(const std::vector<uint32_t>& in) {
  std::vector<uint32_t> out;
  for (uint32_t cp : in) {
    uint32_t t[deva::MAX_UNFOLD];
    int n = deva::unfold(cp, t);
    if (n == 0) out.push_back(cp);
    for (int k = 0; k < n; k++) out.push_back(t[k]);
  }
  return out;
}

void test_reachable_atoms_round_trip() {
  // Breadth-first over everything fold() can build from raw starting letters; each reachable atom must unfold to
  // a sequence that folds back to exactly itself in one piece (so cached pages are decodable).
  std::vector<uint32_t> level, all;
  for (uint32_t cp = 0x900; cp <= 0x97F; cp++)
    if (deva::fold(cp, 0x94D) || deva::fold(cp, 0x902) || deva::fold(cp, 0x93F)) level.push_back(cp);
  std::vector<uint32_t> rights;
  for (uint32_t cp = 0x900; cp <= 0x97F; cp++) rights.push_back(cp);
  rights.push_back(0x200C);
  rights.push_back(0x200D);
  std::vector<bool> seen(deva::ATOM_COUNT, false);
  uint32_t reachable = 0, bad = 0;
  while (!level.empty()) {
    std::vector<uint32_t> next;
    for (uint32_t l : level)
      for (uint32_t r : rights) {
        uint32_t a = deva::fold(l, r);
        if (!a) continue;
        TEST_ASSERT_TRUE(deva::is_atom(a));
        if (seen[a - deva::ATOM_BASE]) continue;
        seen[a - deva::ATOM_BASE] = true;
        reachable++;
        next.push_back(a);
        uint32_t t[deva::MAX_UNFOLD];
        int n = deva::unfold(a, t);
        std::vector<uint32_t> f = fold_all(std::vector<uint32_t>(t, t + n));
        if (n <= 0 || f.size() != 1 || f[0] != a || deva::source_chars(a) != n) bad++;
      }
    level.swap(next);
  }
  TEST_ASSERT_EQUAL_UINT32(0, bad);
  TEST_ASSERT_TRUE(reachable > 100000);
  TEST_ASSERT_FALSE(deva::is_atom(deva::ATOM_BASE - 1));
  TEST_ASSERT_FALSE(deva::is_atom(deva::ATOM_BASE + deva::ATOM_COUNT));
  uint32_t tmp[deva::MAX_UNFOLD];
  TEST_ASSERT_EQUAL_INT(0, deva::unfold(0x915, tmp));  // a plain consonant is not an atom
}

void test_fold_known_syllables() {
  struct Case { const char* text; size_t atoms; };
  const Case cases[] = {
      {"क्ष", 1},            // क्ष
      {"त्र", 1},            // त्र
      {"ज्ञ", 1},            // ज्ञ
      {"श्र", 1},            // श्र
      {"र्क", 1},            // र्क (reph)
      {"कि", 1},                  // कि
      {"कें", 1},            // कें -> one atom: vowel then mark
      {"स्त्री", 1},  // स्त्री
      {"राष्ट्र", 2},  // राष्ट्र: रा | ष्ट्र
      {"क़", 1},                  // क़
      {"अं", 1},                  // अं
      {"क्‍ष", 2},      // ZWJ keeps the half form: क्+ZWJ | ष
      {"क्", 1},                  // क् (visible halant)
  };
  for (const Case& c : cases) {
    std::vector<uint32_t> in = utf32(c.text);
    std::vector<uint32_t> f = fold_all(in);
    char msg[64];
    snprintf(msg, sizeof msg, "atoms of %s", c.text);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(c.atoms, f.size(), msg);
    // The sequence is recoverable (precomposed nukta forms aside, none here).
    TEST_ASSERT_TRUE(unfold_all(f) == in);
  }
  // Latin and other scripts never fold.
  TEST_ASSERT_EQUAL_UINT32(0, deva::fold('f', 'i'));
  TEST_ASSERT_EQUAL_UINT32(0, deva::fold(0x915, 'a'));
  TEST_ASSERT_EQUAL_UINT32(0, deva::fold('a', 0x93F));
}

void test_unfoldable_tails_stay_plain() {
  // A vowel sign with nothing to attach to, a stress accent: left as plain codepoints, never an atom.
  TEST_ASSERT_EQUAL_UINT32(0, deva::fold(0x93F, 0x93F));
  std::vector<uint32_t> f = fold_all(utf32("क॑"));  // क + udatta
  TEST_ASSERT_EQUAL_UINT32(2, f.size());
  // Four consonants: folded as far as the structure allows, text still recoverable.
  std::vector<uint32_t> in = utf32("र्त्स्न्य");
  TEST_ASSERT_TRUE(unfold_all(fold_all(in)) == in);
}

// ---- shaping against HarfBuzz ----------------------------------------------------------------------------------------
struct Ref { const char* s; uint32_t hash; int32_t adv; };
static const Ref REFS[] = {
#include "ref_shapes.inc"
};

static uint32_t fnv(const std::vector<int32_t>& v) {
  uint32_t h = 0x811C9DC5u;
  for (int32_t x : v) {
    uint16_t u = (uint16_t)x;
    h = (h ^ (u & 255)) * 0x01000193u;
    h = (h ^ (u >> 8)) * 0x01000193u;
  }
  return h;
}

static uint8_t g_arena_buf[256 * 1024];
static Arena g_arena;
static deva::Face g_face;

static bool open_face() {
  reader::FontSet dv, lat;
  if (!reader::builtin_fonts_deva(&dv) || !reader::builtin_fonts(&lat)) return false;
  g_arena.init(g_arena_buf, sizeof g_arena_buf);
  return g_face.init(dv.regular, dv.regular_n, g_arena, lat.regular, lat.regular_n);
}

// Folds the string, shapes every piece, concatenates the pieces with a running pen.
static bool piecewise(const char* text, std::vector<int32_t>* flat, int32_t* adv, size_t* pieces) {
  std::vector<uint32_t> f = fold_all(utf32(text));
  int32_t pen = 0;
  flat->clear();
  for (uint32_t cp : f) {
    deva::Face::Run r;
    if (!g_face.shape(cp, &r)) return false;
    for (int i = 0; i < r.n; i++) {
      flat->push_back(r.gid[i]);
      flat->push_back(pen + r.x[i]);
      flat->push_back(r.y[i]);
    }
    pen += r.adv;
  }
  *adv = pen;
  *pieces = f.size();
  return true;
}

void test_shapes_match_harfbuzz() {
  hal::host::reset_all();
  TEST_ASSERT_TRUE(open_face());
  const size_t n = sizeof REFS / sizeof REFS[0];
  TEST_ASSERT_TRUE(n > 3000);
  size_t bad = 0;
  std::string first;
  for (size_t k = 0; k < n; k++) {
    std::vector<int32_t> flat;
    int32_t adv = 0;
    size_t pieces = 0;
    bool ok = piecewise(REFS[k].s, &flat, &adv, &pieces);
    if (!ok || fnv(flat) != REFS[k].hash || adv != REFS[k].adv) {
      if (bad++ < 12) {
        std::string m = std::string(REFS[k].s) + " (" + std::to_string(pieces) + " pieces) ";
        first += m;
      }
    }
  }
  if (bad) printf("shape mismatches: %zu of %zu, first: %s\n", bad, n, first.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)bad);
  g_face.reset();
}

void test_small_glyph_cache_flushes_without_losing_glyphs() {
  hal::host::reset_all();
  TEST_ASSERT_TRUE(open_face());
  reader::FontSet dv, lat;
  TEST_ASSERT_TRUE(reader::builtin_fonts_deva(&dv) && reader::builtin_fonts(&lat));
  static uint8_t small_buf[30 * 1024];  // tables take ~24 KB: a few KB of bitmaps, so the cache flushes all the time
  Arena small;
  small.init(small_buf, sizeof small_buf);
  deva::Face tiny;
  TEST_ASSERT_TRUE(tiny.init(dv.regular, dv.regular_n, small, lat.regular, lat.regular_n));
  std::vector<uint32_t> atoms;
  for (size_t k = 0; k < sizeof REFS / sizeof REFS[0] && atoms.size() < 600; k += 3)
    for (uint32_t cp : fold_all(utf32(REFS[k].s)))
      if (deva::is_atom(cp)) atoms.push_back(cp);
  TEST_ASSERT_TRUE(atoms.size() > 300);
  size_t compared = 0;
  for (uint16_t size : {19, 26}) {
    for (uint32_t cp : atoms) {
      const freeink::font::GlyphBitmap* a = g_face.rasterize(cp, size);
      TEST_ASSERT_NOT_NULL(a);
      std::vector<uint8_t> want(a->pixels, a->pixels + (size_t)a->width * a->height);
      const freeink::font::GlyphBitmap* b = tiny.rasterize(cp, size);
      TEST_ASSERT_NOT_NULL(b);
      TEST_ASSERT_EQUAL_INT(a->width, b->width);
      TEST_ASSERT_EQUAL_INT(a->height, b->height);
      TEST_ASSERT_EQUAL_INT(a->xoff, b->xoff);
      TEST_ASSERT_EQUAL_INT(a->yoff, b->yoff);
      TEST_ASSERT_EQUAL_INT(a->advance, b->advance);
      TEST_ASSERT_TRUE(want.empty() || memcmp(want.data(), b->pixels, want.size()) == 0);
      compared++;
    }
  }
  TEST_ASSERT_TRUE(compared > 600);
  tiny.reset();
  g_face.reset();
}

// ---- the Hindi fixture book through the reader session ---------------------------------------------------------------
typedef std::vector<uint8_t> Bytes;
static std::string g_tmp;
static reader::Session g_s;
static uint8_t g_fb[gfx::NATIVE_STRIDE * gfx::NATIVE_H];

static bool read_file(const std::string& p, Bytes& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[4096];
  size_t n;
  out.clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
  fclose(f);
  return true;
}
static void write_file(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void check_golden(const std::string& name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(g_fb, logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = "test/golden/" + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_file(path, now);
    return;
  }
  Bytes want;
  if (!read_file(path, want)) {
    write_file("test/golden/" + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_file("test/golden/" + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

static void open_card_book() {
  hal::host::reset_all();
  sys::settings::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/deva_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  mkdir((g_tmp + "/books").c_str(), 0755);
  Bytes epub;
  TEST_ASSERT_TRUE(read_file("test/test_deva/hindi.epub", epub));
  write_file(g_tmp + "/books/hindi.epub", epub);
  hal::host::fs_set_root(g_tmp.c_str());
  hal::fs::mount();
  hal::fs::mkdirs("/data");
  sys::settings::save();
  TEST_ASSERT_TRUE(hal::fs::mount());
  TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)g_s.open("/books/hindi.epub"));
}
static void close_card_book() {
  g_s.close();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

static uint32_t render_page(reader::PagePos at, int* atoms_out = nullptr) {
  freeink::book::Page pg;
  TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)g_s.page(at, &pg));
  int atoms = 0;
  for (uint16_t r = 0; r < pg.runCount; r++) {
    uint32_t i = 0;
    const char* t = pg.runs[r].text;
    while (i < pg.runs[r].len) {
      uint32_t cp = (unsigned char)t[i];
      uint32_t n = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
      cp = n == 3 ? (cp & 7) : n == 2 ? (cp & 15) : n == 1 ? (cp & 31) : cp;
      i++;
      while (n-- && i < pg.runs[r].len) cp = (cp << 6) | ((unsigned char)t[i++] & 63);
      if (deva::is_atom(cp)) atoms++;
    }
  }
  if (atoms_out) *atoms_out = atoms;
  reader::Source src;
  src.source = &g_s.source();
  src.zip = g_s.zip();
  src.scratch = &g_s.scratch();
  reader::Result res = reader::render(g_fb, pg, g_s.fonts(), src, nullptr);
  return res.missing_glyphs;
}

void test_hindi_pages_render_with_goldens_at_two_sizes() {
  open_card_book();
  const int sizes[2] = {1, 3};
  for (int k = 0; k < 2; k++) {
    g_s.set_layout(sizes[k], k == 1);  // size 1 ragged, size 3 justified
    for (uint16_t spine = 0; spine < 2; spine++) {
      int atoms = 0;
      uint32_t missing = render_page(reader::PagePos{spine, 0}, &atoms);
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, missing, "every glyph of the Hindi page is drawable");
      TEST_ASSERT_TRUE_MESSAGE(atoms > 20, "syllables were folded into atoms");
      char name[40];
      snprintf(name, sizeof name, "deva_c%u_s%d", (unsigned)spine, sizes[k]);
      check_golden(name);
    }
  }
  close_card_book();
}

void test_position_survives_size_change() {
  open_card_book();
  g_s.set_layout(1, false);
  reader::Err e;
  const uint32_t pages = g_s.chapter_pages(2, &e);
  TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)e);
  TEST_ASSERT_TRUE(pages >= 4);
  for (uint32_t p = 0; p < pages; p++) {
    reader::Position pos;
    TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)g_s.position_of(reader::PagePos{2, p}, &pos));
    g_s.set_layout(3, false);
    reader::PagePos np;
    TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)g_s.locate(pos, &np));
    reader::Position back, nx;
    TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)g_s.position_of(np, &back));
    TEST_ASSERT_TRUE_MESSAGE(back.ch <= pos.ch, "relocated page starts at or before the position");
    if (np.page + 1 < g_s.chapter_pages(2)) {
      TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)g_s.position_of(reader::PagePos{2, np.page + 1}, &nx));
      TEST_ASSERT_TRUE_MESSAGE(nx.ch > pos.ch, "and the next page starts after it");
    }
    g_s.set_layout(1, false);
  }
  close_card_book();
}

void test_pages_hold_no_stray_codepoints_and_free_everything() {
  open_card_book();
  const uint32_t free_open = hal::power::psram_free();
  g_s.set_layout(2, false);
  for (uint16_t spine = 0; spine < 3; spine++) {
    reader::Err e;
    uint32_t n = g_s.chapter_pages(spine, &e);
    TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)e);
    for (uint32_t p = 0; p < n; p++) TEST_ASSERT_EQUAL_UINT32(0, render_page(reader::PagePos{spine, p}));
  }
  TEST_ASSERT_TRUE(hal::power::psram_free() < free_open);  // HarfBuzz objects live in PSRAM while the book is open
  const uint32_t hb_bytes = free_open - hal::power::psram_free();
  if (getenv("DEVA_DEBUG")) printf("HarfBuzz PSRAM while reading Hindi: %u bytes\n", (unsigned)hb_bytes);
  TEST_ASSERT_TRUE_MESSAGE(hb_bytes <= 192 * 1024, "HarfBuzz stays within 192 KB of PSRAM (two faces)");
  g_s.close();
  TEST_ASSERT_EQUAL_UINT32(8u * 1024 * 1024, hal::power::psram_free());  // and all of it is given back
  close_card_book();
}

void test_selection_counts_source_characters_and_stores_unicode() {
  open_card_book();
  g_s.set_layout(3, false);  // large: the paragraphs below wrap onto two or three lines
  const char* para[2] = {
      "श्रीगुरु चरन सरोज रज निज मनु मुकुरु सुधारि। बरनउँ रघुबर बिमल जसु जो दायकु फल चारि॥",
      "बुद्धिहीन तनु जानिके सुमिरौं पवन कुमार। बल बुद्धि बिद्या देहु मोहिं हरहु कलेस बिकार॥"};
  freeink::book::Page pg;
  TEST_ASSERT_EQUAL_INT((int)reader::Err::Ok, (int)g_s.page(reader::PagePos{0, 0}, &pg));
  reader::select::Selector sel;
  TEST_ASSERT_TRUE(sel.begin(pg, g_s.fonts(), 0));
  for (int k = 0; k < 2; k++) {
    const std::vector<uint32_t> src = utf32(para[k]);
    // The paragraph's first and last words: [cs, ce) over the paragraph is exactly its source length, however many
    // syllables were folded into atoms and however it wrapped.
    std::string first = para[k], last = para[k];
    first = first.substr(0, first.find(' '));
    last = last.substr(last.rfind(' ') + 1);
    int fi = -1, li = -1;
    for (int i = 0; i < sel.count(); i++) {
      if (fi < 0 && first == sel.word_text(i)) fi = i;
      if (fi >= 0 && last == sel.word_text(i)) { li = i; break; }
    }
    TEST_ASSERT_TRUE_MESSAGE(fi >= 0 && li > fi, "stored words are real Unicode (found by their source spelling)");
    TEST_ASSERT_EQUAL_UINT32((uint32_t)src.size(), sel.word(li)->ce - sel.word(fi)->cs);
  }
  for (int i = 0; i < sel.count(); i++)
    for (const char* t = sel.word_text(i); *t; t++) TEST_ASSERT_TRUE_MESSAGE((unsigned char)*t < 0xF1, "no atoms in stored words");
  sel.end();
  close_card_book();
}

void test_search_finds_latin_and_hindi_text() {
  open_card_book();
  g_s.set_layout(1, false);
  {
    reader::search::Search sr;  // Latin: accent and case folding as everywhere else
    TEST_ASSERT_TRUE(sr.begin(&g_s, "TULSIDAS (16th"));
    while (sr.step()) {}
    TEST_ASSERT_EQUAL_INT(1, sr.count());
    TEST_ASSERT_EQUAL_UINT16(0, sr.hit(0)->spine);
    TEST_ASSERT_NOT_NULL(strstr(sr.hit(0)->snippet, "Tulsidas"));
  }
  {
    reader::search::Search sr;  // Hindi: the haystack is the page text with atoms unfolded to Unicode
    TEST_ASSERT_TRUE(sr.begin(&g_s, "ज्ञान गुन"));
    while (sr.step()) {}
    TEST_ASSERT_TRUE(sr.count() >= 2);  // chapter 1 once, chapter 2 six times
    TEST_ASSERT_EQUAL_UINT16(1, sr.hit(0)->spine);
    TEST_ASSERT_NOT_NULL(strstr(sr.hit(0)->snippet, "ज्ञान गुन"));
  }
  close_card_book();
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_reachable_atoms_round_trip);
  RUN_TEST(test_fold_known_syllables);
  RUN_TEST(test_unfoldable_tails_stay_plain);
  RUN_TEST(test_shapes_match_harfbuzz);
  RUN_TEST(test_small_glyph_cache_flushes_without_losing_glyphs);
  RUN_TEST(test_hindi_pages_render_with_goldens_at_two_sizes);
  RUN_TEST(test_position_survives_size_change);
  RUN_TEST(test_selection_counts_source_characters_and_stores_unicode);
  RUN_TEST(test_search_finds_latin_and_hindi_text);
  RUN_TEST(test_pages_hold_no_stray_codepoints_and_free_everything);
  return UNITY_END();
}
