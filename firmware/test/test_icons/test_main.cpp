// test_icons (Phase 4.5, task L2): lookup, exact pixels from the pixel-grid SVG source, 2x nearest-neighbour
// consistency, drawing, and the icons_sheet.png golden (every icon labelled at 24 and 48 px). Goldens are
// byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "gfx/icons.h"
#include "gfx/png_out.h"
#include "gfx/target.h"

typedef std::vector<uint8_t> Bytes;

static uint8_t g_fb[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
void setUp() { memset(g_fb, 0xFF, sizeof g_fb); }
void tearDown() {}

static bool ink(const uint8_t* bits, int stride, int x, int y) { return !((bits[y * stride + (x >> 3)] >> (7 - (x & 7))) & 1); }

void test_lookup() {
  TEST_ASSERT_NOT_NULL(gfx::icon("book"));
  TEST_ASSERT_EQUAL_STRING("book", gfx::icon("book")->name);
  TEST_ASSERT_NOT_NULL(gfx::icon("chevron-right"));
  TEST_ASSERT_NULL(gfx::icon("nope"));
  TEST_ASSERT_NULL(gfx::icon(""));
  TEST_ASSERT_NULL(gfx::icon(nullptr));
  TEST_ASSERT_NULL(gfx::icon("Book"));
  const char* required[] = {"book", "library", "gamepad", "globe", "calendar", "chat", "message", "inbox", "bell",
                            "github", "code", "chart", "clock", "cloud", "sun", "moon", "cloud-sun", "rain", "snow",
                            "fog", "thunder", "mail", "gmail", "folder", "drive", "wifi", "usb", "settings",
                            "download", "upload", "transfer", "anchor", "ship", "flag", "pin", "chevron-right",
                            "heart", "info", "battery", "timer", "focus", "add", "files", "stats"};
  for (const char* n : required) TEST_ASSERT_NOT_NULL_MESSAGE(gfx::icon(n), n);
  TEST_ASSERT_NULL(gfx::icon_at(-1));
  TEST_ASSERT_NULL(gfx::icon_at(gfx::icon_count()));
  for (int i = 0; i < gfx::icon_count(); i++)
    for (int j = i + 1; j < gfx::icon_count(); j++)
      TEST_ASSERT_TRUE(strcmp(gfx::icon_at(i)->name, gfx::icon_at(j)->name) != 0);
}

void test_exact_pixels_gamepad() {
  // gamepad.svg: M4 4h16v2H4z (top bar) ... M6 11h6v2H6z (d-pad bar). Pixel centres decide, so edges are exact.
  const gfx::Icon* g = gfx::icon("gamepad");
  const uint8_t* b = g->x1;
  for (int x = 4; x < 20; x++) {
    TEST_ASSERT_TRUE(ink(b, 3, x, 4));
    TEST_ASSERT_TRUE(ink(b, 3, x, 5));
  }
  TEST_ASSERT_FALSE(ink(b, 3, 3, 4));
  TEST_ASSERT_FALSE(ink(b, 3, 20, 4));
  TEST_ASSERT_FALSE(ink(b, 3, 10, 3));
  TEST_ASSERT_FALSE(ink(b, 3, 10, 6));
  TEST_ASSERT_TRUE(ink(b, 3, 6, 11));
  TEST_ASSERT_TRUE(ink(b, 3, 11, 12));
  TEST_ASSERT_FALSE(ink(b, 3, 12, 12));
  TEST_ASSERT_FALSE(ink(b, 3, 5, 12));
  TEST_ASSERT_FALSE(ink(b, 3, 12, 10));
  TEST_ASSERT_TRUE(ink(b, 3, 2, 10));   // left grip M2 6h2v12
  TEST_ASSERT_TRUE(ink(b, 3, 21, 17));  // right grip M20 6h2v12
  TEST_ASSERT_FALSE(ink(b, 3, 22, 10));
}

void test_x2_is_nearest_neighbour_and_every_icon_has_ink() {
  for (int i = 0; i < gfx::icon_count(); i++) {
    const gfx::Icon* ic = gfx::icon_at(i);
    int n1 = 0;
    for (int y = 0; y < 24; y++)
      for (int x = 0; x < 24; x++) {
        const bool a = ink(ic->x1, 3, x, y);
        n1 += a;
        for (int dy = 0; dy < 2; dy++)
          for (int dx = 0; dx < 2; dx++)
            TEST_ASSERT_EQUAL_INT_MESSAGE(a, ink(ic->x2, 6, 2 * x + dx, 2 * y + dy), ic->name);
      }
    TEST_ASSERT_TRUE_MESSAGE(n1 >= 20 && n1 <= 24 * 24 * 3 / 4, ic->name);
  }
}

void test_draw_transparent_and_scales() {
  gfx::Target t(g_fb);
  t.clear();
  t.fill(0, 0, 100, 100, gfx::Ink::Gray);
  TEST_ASSERT_TRUE(gfx::draw_icon(t, 10, 10, "gamepad", 1));
  TEST_ASSERT_TRUE(gfx::draw_icon(t, 100, 100, gfx::icon("gamepad"), 2));
  TEST_ASSERT_FALSE(gfx::draw_icon(t, 0, 0, "missing", 1));
  TEST_ASSERT_FALSE(gfx::draw_icon(t, 0, 0, (const gfx::Icon*)nullptr, 1));
  TEST_ASSERT_FALSE(gfx::draw_icon(t, 0, 0, "gamepad", 3));
  // Background kept (gray dither around the ink), and the ink landed where the bits say.
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(g_fb, logical);
  const uint8_t* b = gfx::icon("gamepad")->x1;
  for (int y = 0; y < 24; y++)
    for (int x = 0; x < 24; x++)
      if (ink(b, 3, x, y)) TEST_ASSERT_TRUE(ink(logical, gfx::LOGICAL_STRIDE, 10 + x, 10 + y));
  TEST_ASSERT_TRUE(ink(logical, gfx::LOGICAL_STRIDE, 100 + 2 * 6, 100 + 2 * 11));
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
static bool write_file(const std::string& p, const Bytes& d) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return false;
  bool ok = fwrite(d.data(), 1, d.size(), f) == d.size();
  fclose(f);
  return ok;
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

void test_golden_sheet() {
  gfx::Target t(g_fb);
  t.clear();
  const int cols = 5, cw = gfx::W / cols, ch = 72;  // 46 icons: 10 rows must fit the 800 px frame
  TEST_ASSERT_TRUE(((gfx::icon_count() + cols - 1) / cols) * ch <= gfx::H);
  for (int i = 0; i < gfx::icon_count(); i++) {
    const gfx::Icon* ic = gfx::icon_at(i);
    const int x = (i % cols) * cw + 8, y = (i / cols) * ch + 4;
    gfx::draw_icon(t, x, y + 12, ic, 1);
    gfx::draw_icon(t, x + 34, y, ic, 2);
    char label[24];  // the mono label font is wide: cut a name that would run into the next column
    snprintf(label, sizeof label, "%s", ic->name);
    for (size_t n = strlen(label); n > 3 && t.text_width(label, gfx::Font::Small) > cw - 12; n--) {
      label[n - 1] = 0;
      label[n - 2] = '.';
      label[n - 3] = '.';
    }
    t.text(x, y + 54, label, gfx::Font::Small);
  }
  check_golden("icons_sheet");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_lookup);
  RUN_TEST(test_exact_pixels_gamepad);
  RUN_TEST(test_x2_is_nearest_neighbour_and_every_icon_has_ink);
  RUN_TEST(test_draw_transparent_and_scales);
  RUN_TEST(test_golden_sheet);
  return UNITY_END();
}
