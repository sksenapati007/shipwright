// test_gfx (Phase 2, task 2A): portrait (x,y) to native bit mapping at the 4 corners for both orientations, .sbm
// round-trip and rejection, QR drawing. Goldens: gfx_text_sizes.png, gfx_qr.png (byte-compared; a mismatch writes
// <name>.actual.png; UPDATE_GOLDEN=1 rewrites).
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "gfx/png_out.h"
#include "gfx/sbm.h"
#include "gfx/target.h"
#include "ui/chrome.h"
#include "ui/punct_fallback.h"

typedef std::vector<uint8_t> Bytes;
using gfx::Ink;
using board::UiOrientation;

static uint8_t g_fb[gfx::NATIVE_STRIDE * gfx::NATIVE_H];

void setUp() { memset(g_fb, 0xFF, sizeof g_fb); }
void tearDown() {}

static bool native_black(int nx, int ny) { return !((g_fb[ny * gfx::NATIVE_STRIDE + (nx >> 3)] >> (7 - (nx & 7))) & 1); }
static int black_count() {
  int n = 0;
  for (size_t i = 0; i < sizeof g_fb; i++) n += __builtin_popcount((uint8_t)~g_fb[i]);
  return n;
}

struct Corner { int x, y, nx, ny; };

static void check_corners(UiOrientation o, const Corner (&c)[4]) {
  for (int i = 0; i < 4; i++) {
    memset(g_fb, 0xFF, sizeof g_fb);
    gfx::Target t(g_fb, o);
    t.pixel(c[i].x, c[i].y, Ink::Black);
    TEST_ASSERT_EQUAL_INT(1, black_count());
    TEST_ASSERT_TRUE(native_black(c[i].nx, c[i].ny));
    int nx, ny;
    TEST_ASSERT_TRUE(gfx::to_native(c[i].x, c[i].y, o, &nx, &ny));
    TEST_ASSERT_EQUAL_INT(c[i].nx, nx);
    TEST_ASSERT_EQUAL_INT(c[i].ny, ny);
    // to_logical inverts it.
    static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
    gfx::to_logical(g_fb, logical, o);
    TEST_ASSERT_FALSE((logical[c[i].y * gfx::LOGICAL_STRIDE + (c[i].x >> 3)] >> (7 - (c[i].x & 7))) & 1);
  }
}

void test_corners_portrait() {
  const Corner c[4] = {{0, 0, 0, 479}, {479, 0, 0, 0}, {0, 799, 799, 479}, {479, 799, 799, 0}};
  check_corners(UiOrientation::Portrait, c);
}
void test_corners_portrait_inverted() {
  const Corner c[4] = {{0, 0, 799, 0}, {479, 0, 799, 479}, {0, 799, 0, 0}, {479, 799, 0, 479}};
  check_corners(UiOrientation::PortraitInverted, c);
}
void test_to_native_out_of_range() {
  int nx, ny;
  TEST_ASSERT_FALSE(gfx::to_native(-1, 0, UiOrientation::Portrait, &nx, &ny));
  TEST_ASSERT_FALSE(gfx::to_native(480, 0, UiOrientation::Portrait, &nx, &ny));
  TEST_ASSERT_FALSE(gfx::to_native(0, 800, UiOrientation::Portrait, &nx, &ny));
  gfx::Target t(g_fb, UiOrientation::Portrait);
  t.pixel(480, 5, Ink::Black);
  t.pixel(-3, 5, Ink::Black);
  TEST_ASSERT_EQUAL_INT(0, black_count());
}
void test_text_goes_through_sdk_in_both_orientations() {
  // The same text drawn in the two orientations is a 180 degree rotation of the native frame.
  static uint8_t a[sizeof g_fb], b[sizeof g_fb];
  memset(g_fb, 0xFF, sizeof g_fb);
  gfx::Target(g_fb, UiOrientation::Portrait).text(10, 10, "Shipwright", gfx::Font::Body);
  memcpy(a, g_fb, sizeof g_fb);
  memset(g_fb, 0xFF, sizeof g_fb);
  gfx::Target(g_fb, UiOrientation::PortraitInverted).text(10, 10, "Shipwright", gfx::Font::Body);
  memcpy(b, g_fb, sizeof g_fb);
  static uint8_t la[gfx::LOGICAL_STRIDE * gfx::H], lb[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(a, la, UiOrientation::Portrait);
  gfx::to_logical(b, lb, UiOrientation::PortraitInverted);
  TEST_ASSERT_TRUE(memcmp(la, lb, sizeof la) == 0);
  TEST_ASSERT_TRUE(memcmp(a, b, sizeof a) != 0);
}

// ---- sbm ----
static Bytes make_rows(int w, int h) {
  const int stride = (w + 7) / 8;
  Bytes r(stride * h, 0xFF);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      if (((x * 3 + y * 5) % 7) < 3) r[y * stride + (x >> 3)] &= (uint8_t)~(0x80 >> (x & 7));
  return r;
}

void test_sbm_round_trip() {
  const int w = 37, h = 11;  // width not a multiple of 8
  Bytes rows = make_rows(w, h);
  Bytes buf(gfx::sbm_size(w, h));
  TEST_ASSERT_EQUAL_UINT(buf.size(), gfx::sbm_encode(rows.data(), w, h, buf.data(), buf.size()));
  TEST_ASSERT_EQUAL_INT('S', buf[0]);
  TEST_ASSERT_EQUAL_INT('1', buf[3]);
  TEST_ASSERT_EQUAL_INT(37, buf[4]);  // u16 little endian
  TEST_ASSERT_EQUAL_INT(0, buf[5]);
  TEST_ASSERT_EQUAL_INT(11, buf[6]);
  gfx::Sbm s;
  TEST_ASSERT_TRUE(gfx::sbm_parse(buf.data(), buf.size(), &s));
  TEST_ASSERT_EQUAL_INT(w, s.w);
  TEST_ASSERT_EQUAL_INT(h, s.h);
  TEST_ASSERT_EQUAL_INT(5, s.stride);
  TEST_ASSERT_TRUE(memcmp(s.rows, rows.data(), rows.size()) == 0);
  // Extra trailing bytes are ignored.
  buf.push_back(0);
  TEST_ASSERT_TRUE(gfx::sbm_parse(buf.data(), buf.size(), &s));
  // Drawing reproduces the pixels at an offset.
  gfx::Target t(g_fb, UiOrientation::Portrait);
  TEST_ASSERT_TRUE(gfx::sbm_draw(t, 100, 200, s));
  int black = 0;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const bool want_black = !((rows[y * 5 + (x >> 3)] >> (7 - (x & 7))) & 1);
      int nx, ny;
      gfx::to_native(100 + x, 200 + y, UiOrientation::Portrait, &nx, &ny);
      TEST_ASSERT_EQUAL_INT(want_black, native_black(nx, ny));
      black += want_black;
    }
  TEST_ASSERT_EQUAL_INT(black, black_count());
}

void test_sbm_max_size_accepted() {
  Bytes rows(60 * 800, 0xFF);
  Bytes buf(gfx::sbm_size(480, 800));
  TEST_ASSERT_EQUAL_UINT(buf.size(), gfx::sbm_encode(rows.data(), 480, 800, buf.data(), buf.size()));
  gfx::Sbm s;
  TEST_ASSERT_TRUE(gfx::sbm_parse(buf.data(), buf.size(), &s));
}

void test_sbm_rejections() {
  Bytes rows = make_rows(16, 4);
  Bytes good(gfx::sbm_size(16, 4));
  gfx::sbm_encode(rows.data(), 16, 4, good.data(), good.size());
  gfx::Sbm s;
  // Oversize on encode.
  Bytes big(gfx::sbm_size(481, 10) + 10);
  Bytes brows(61 * 10, 0xFF);
  TEST_ASSERT_EQUAL_UINT(0, gfx::sbm_encode(brows.data(), 481, 10, big.data(), big.size()));
  TEST_ASSERT_EQUAL_UINT(0, gfx::sbm_encode(brows.data(), 8, 801, big.data(), big.size()));
  TEST_ASSERT_EQUAL_UINT(0, gfx::sbm_encode(rows.data(), 0, 4, big.data(), big.size()));
  TEST_ASSERT_EQUAL_UINT(0, gfx::sbm_encode(rows.data(), 16, 4, big.data(), 10));  // cap too small
  // Oversize header on parse (payload present, so only the dimension check can refuse).
  Bytes o = good;
  o[4] = 0xE1;  // 481
  o[5] = 0x01;
  o.resize(gfx::sbm_size(481, 4));
  TEST_ASSERT_FALSE(gfx::sbm_parse(o.data(), o.size(), &s));
  o = good;
  o[6] = 0x21;  // 801
  o[7] = 0x03;
  o.resize(gfx::sbm_size(16, 801));
  TEST_ASSERT_FALSE(gfx::sbm_parse(o.data(), o.size(), &s));
  // Huge u16 dimensions must not overflow the length check.
  o = good;
  o[4] = o[5] = o[6] = o[7] = 0xFF;
  TEST_ASSERT_FALSE(gfx::sbm_parse(o.data(), o.size(), &s));
  // Zero dimensions, bad magic, short buffers.
  o = good;
  o[4] = o[5] = 0;
  TEST_ASSERT_FALSE(gfx::sbm_parse(o.data(), o.size(), &s));
  o = good;
  o[3] = '2';
  TEST_ASSERT_FALSE(gfx::sbm_parse(o.data(), o.size(), &s));
  TEST_ASSERT_FALSE(gfx::sbm_parse(good.data(), good.size() - 1, &s));
  TEST_ASSERT_FALSE(gfx::sbm_parse(good.data(), 7, &s));
  TEST_ASSERT_FALSE(gfx::sbm_parse(nullptr, 0, &s));
}

// ---- goldens ----
static void write_file(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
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
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(g_fb, logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_file(path, now);
    return;
  }
  Bytes want;
  if (!read_file(path, want)) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

void test_golden_text_sizes() {
  gfx::Target t(g_fb);
  t.clear();
  int y = 20;
  t.text(20, y, "Small 14: Shipwright OS", gfx::Font::Small);
  y += t.line_h(gfx::Font::Small) + 8;
  t.text(20, y, "Body 20: Shipwright OS", gfx::Font::Body);
  y += t.line_h(gfx::Font::Body) + 8;
  t.text(20, y, "Bold 20: Shipwright OS", gfx::Font::Bold);
  y += t.line_h(gfx::Font::Bold) + 16;
  t.text(20, y, "Gray ink", gfx::Font::Body, Ink::Gray);
  y += t.line_h(gfx::Font::Body) + 8;
  t.fill(20, y, 200, 40, Ink::Black);
  t.text(30, y + 8, "White on black", gfx::Font::Bold, Ink::White);
  y += 60;
  t.frame(20, y, 200, 40, 2);
  t.hline(20, y + 60, 440, 1);
  t.text(20, y + 70, "Zażółć gęślą jaźń", gfx::Font::Body);
  TEST_ASSERT_TRUE(t.text_width("Bold 20: Shipwright OS", gfx::Font::Bold) > t.text_width("Small 14: Shipwright OS", gfx::Font::Small) / 2);
  check_golden("gfx_text_sizes");
}

void test_qr_draw_and_limits() {
  gfx::Target t(g_fb);
  t.clear();
  const int px = gfx::qr_draw(t, 40, 100, 400, "https://shipwright.example/pair?code=ABC123");
  TEST_ASSERT_TRUE(px > 0 && px <= 400);
  TEST_ASSERT_TRUE(black_count() > 500);
  t.text(40, 60, "Scan to pair", gfx::Font::Bold);
  const int small = gfx::qr_draw(t, 40, 560, 160, "hi");
  TEST_ASSERT_TRUE(small > 0 && small <= 160);
  check_golden("gfx_qr");
}

void test_qr_limits() {
  gfx::Target t(g_fb);
  std::string max(300, 'a');
  TEST_ASSERT_TRUE(gfx::qr_draw(t, 0, 0, 480, max.c_str()) > 0);
  std::string over(301, 'a');
  TEST_ASSERT_EQUAL_INT(0, gfx::qr_draw(t, 0, 0, 480, over.c_str()));
  TEST_ASSERT_EQUAL_INT(0, gfx::qr_draw(t, 0, 0, 480, ""));
  TEST_ASSERT_EQUAL_INT(0, gfx::qr_draw(t, 0, 0, 480, nullptr));
  TEST_ASSERT_EQUAL_INT(0, gfx::qr_draw(t, 0, 0, 20, "hi"));  // box smaller than 29 modules at 1 px
}

// Typographic punctuation (curly quotes, dashes, ellipsis, special spaces) draws exactly like its ASCII stand-in:
// the UI fonts stop at U+017F, and without the fallback the SDK drew a missing-glyph box (owner report, session 1).
static void draw_pair(bool chrome, int f, const char* typo, const char* ascii, uint8_t* a, uint8_t* b) {
  for (int k = 0; k < 2; k++) {
    memset(g_fb, 0xFF, sizeof g_fb);
    if (chrome) {
      ui::chrome::Painter p(g_fb);
      p.text(10, 40, k ? ascii : typo, (ui::chrome::Font)f);
    } else {
      gfx::Target t(g_fb);
      t.text(10, 40, k ? ascii : typo, (gfx::Font)f);
    }
    memcpy(k ? b : a, g_fb, sizeof g_fb);
  }
}
void test_typographic_punctuation_draws_as_ascii() {
  static uint8_t a[sizeof g_fb], b[sizeof g_fb];
  const char* typo = "It’s “new” — India’s ‘best’…";  // UTF-8 source: curly quotes, em dash, ellipsis
  const char* ascii = "It's \"new\" - India's 'best'...";
  // Regular slots are pixel-exact. A bold slot gets the stand-in from its regular twin (the SDK passes only the line
  // height, which bold and regular share), so for bold only the absence of the missing-glyph box is checked below.
  for (int f : {0, 1}) {  // gfx::Font::Body, Small
    draw_pair(false, f, typo, ascii, a, b);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(b, a, sizeof g_fb, "gfx::Target: typographic text == ASCII text");
  }
  for (int f : {0, 2, 4}) {  // chrome Small, Body, Large
    draw_pair(true, f, typo, ascii, a, b);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(b, a, sizeof g_fb, "chrome::Painter: typographic text == ASCII text");
  }
  for (int f : {1, 3, 5}) {  // chrome bold slots: same ink count within a few pixels, i.e. no box
    draw_pair(true, f, typo, ascii, a, b);
    int ia = 0, ib = 0;
    for (size_t i = 0; i < sizeof g_fb; i++) {
      ia += __builtin_popcount((uint8_t)~a[i]);
      ib += __builtin_popcount((uint8_t)~b[i]);
    }
    TEST_ASSERT_INT_WITHIN_MESSAGE(40, ib, ia, "bold: no missing-glyph boxes");
  }
  // Widths agree too (layout and centring use them).
  gfx::Target t(g_fb);
  TEST_ASSERT_EQUAL(t.text_width(ascii), t.text_width(typo));
  TEST_ASSERT_EQUAL_STRING("EUR", ui::punct_standin(0x20AC));
  TEST_ASSERT_NULL(ui::punct_standin(0x4E2D));  // a CJK letter has no stand-in: the box stays
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_corners_portrait);
  RUN_TEST(test_corners_portrait_inverted);
  RUN_TEST(test_to_native_out_of_range);
  RUN_TEST(test_text_goes_through_sdk_in_both_orientations);
  RUN_TEST(test_sbm_round_trip);
  RUN_TEST(test_sbm_max_size_accepted);
  RUN_TEST(test_sbm_rejections);
  RUN_TEST(test_golden_text_sizes);
  RUN_TEST(test_qr_draw_and_limits);
  RUN_TEST(test_qr_limits);
  RUN_TEST(test_typographic_punctuation_draws_as_ascii);
  return UNITY_END();
}
