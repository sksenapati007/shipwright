// test_chrome (Phase 4.5, task L1): chrome bars, clock formatting, slot mapping, big digits. Goldens in
// test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "gfx/digits.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "ui/chrome.h"

static uint8_t g_fb[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
void setUp() { memset(g_fb, 0xFF, sizeof g_fb); }
void tearDown() {}

typedef std::vector<uint8_t> Bytes;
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
static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(g_fb, logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  const size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = std::string("test/golden/") + name + ".png";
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

static bool black(int x, int y) {  // logical pixel
  int nx, ny;
  TEST_ASSERT_TRUE(gfx::to_native(x, y, board::UI_ORIENTATION, &nx, &ny));
  return !((g_fb[ny * gfx::NATIVE_STRIDE + nx / 8] >> (7 - nx % 8)) & 1);
}
static int black_count(int x0, int y0, int w, int h) {
  int n = 0;
  for (int y = y0; y < y0 + h; y++)
    for (int x = x0; x < x0 + w; x++) n += black(x, y);
  return n;
}

void test_format_clock() {
  char b[16];
  ui::chrome::format_clock(b, sizeof b, 10, 42, false);
  TEST_ASSERT_EQUAL_STRING("10:42a", b);
  ui::chrome::format_clock(b, sizeof b, 0, 5, false);
  TEST_ASSERT_EQUAL_STRING("12:05a", b);
  ui::chrome::format_clock(b, sizeof b, 12, 0, false);
  TEST_ASSERT_EQUAL_STRING("12:00p", b);
  ui::chrome::format_clock(b, sizeof b, 21, 7, false);
  TEST_ASSERT_EQUAL_STRING("9:07p", b);
  ui::chrome::format_clock(b, sizeof b, 9, 7, true);
  TEST_ASSERT_EQUAL_STRING("09:07", b);
  ui::chrome::format_clock(b, sizeof b, 22, 42, true);
  TEST_ASSERT_EQUAL_STRING("22:42", b);
  TEST_ASSERT_EQUAL(0, ui::chrome::format_clock(b, 4, 1, 1, false));
}

void test_slot_mapping() {
  TEST_ASSERT_EQUAL((int)input::Key::Back, (int)ui::chrome::slot_key(0));
  TEST_ASSERT_EQUAL((int)input::Key::Ok, (int)ui::chrome::slot_key(1));
  TEST_ASSERT_EQUAL((int)input::Key::Left, (int)ui::chrome::slot_key(2));
  TEST_ASSERT_EQUAL((int)input::Key::Right, (int)ui::chrome::slot_key(3));
  TEST_ASSERT_EQUAL((int)input::Key::None, (int)ui::chrome::slot_key(4));
  for (int i = 0; i < 3; i++) TEST_ASSERT_TRUE(ui::chrome::slot_center_x(i) < ui::chrome::slot_center_x(i + 1));
}

void test_content_rect() {
  ui::chrome::Rect r = ui::chrome::Painter::content_rect();
  TEST_ASSERT_EQUAL(0, r.x);
  TEST_ASSERT_EQUAL(ui::chrome::TOP_H, r.y);
  TEST_ASSERT_EQUAL(gfx::W, r.w);
  TEST_ASSERT_EQUAL(gfx::H - ui::chrome::TOP_H - ui::chrome::HINT_H, r.h);
  ui::chrome::Rect s = ui::chrome::Painter::content_rect(true);
  TEST_ASSERT_EQUAL(r.h - ui::chrome::STATUS_LINE_H, s.h);
}

void test_wifi_off_draws_nothing_and_bars_grow() {
  ui::chrome::Painter p(g_fb);
  TEST_ASSERT_EQUAL(0, p.wifi_icon(10, 10, -1));
  TEST_ASSERT_EQUAL(0, black_count(0, 0, 100, 40));
  p.wifi_icon(10, 10, 0);
  const int b0 = black_count(0, 0, 100, 40);
  memset(g_fb, 0xFF, sizeof g_fb);
  p.wifi_icon(10, 10, 4);
  const int b4 = black_count(0, 0, 100, 40);
  TEST_ASSERT_TRUE(b0 > 0);
  TEST_ASSERT_TRUE(b4 > b0 * 3);
}

void test_battery_fill_scales() {
  ui::chrome::Painter p(g_fb);
  p.battery_icon(10, 10, 0, false);
  const int b0 = black_count(0, 0, 60, 40);
  memset(g_fb, 0xFF, sizeof g_fb);
  p.battery_icon(10, 10, 100, false);
  const int b100 = black_count(0, 0, 60, 40);
  TEST_ASSERT_TRUE(b100 > b0 + 100);
}

void test_fit_truncates() {
  ui::chrome::Painter p(g_fb);
  char o[64];
  p.fit("Short", ui::chrome::Font::BodyBold, 300, o, sizeof o);
  TEST_ASSERT_EQUAL_STRING("Short", o);
  p.fit("A very long screen title that cannot fit", ui::chrome::Font::BodyBold, 150, o, sizeof o);
  TEST_ASSERT_TRUE(strlen(o) < 40);
  TEST_ASSERT_TRUE(p.text_width(o, ui::chrome::Font::BodyBold) <= 150);
  TEST_ASSERT_EQUAL_STRING("...", o + strlen(o) - 3);
}

void test_digits_metrics() {
  TEST_ASSERT_EQUAL(0, gfx::digits::width("", 4));
  TEST_ASSERT_EQUAL(5 * 3, gfx::digits::width("8", 3));
  TEST_ASSERT_EQUAL((5 + 1 + 5) * 3, gfx::digits::width("88", 3));
  TEST_ASSERT_EQUAL(gfx::digits::width("1:5", 2), gfx::digits::width("1x:q5", 2));  // unknown chars skipped
  TEST_ASSERT_EQUAL(gfx::digits::width("68^", 5), gfx::digits::width("68\xC2\xB0", 5));
  TEST_ASSERT_EQUAL(119, gfx::digits::height(17));
}

void test_digits_draw_reports_width_and_inks() {
  gfx::Target t(g_fb);
  const int w = gfx::digits::draw(t, 10, 10, 4, "10:42ap/-");
  TEST_ASSERT_EQUAL(gfx::digits::width("10:42ap/-", 4), w);
  TEST_ASSERT_TRUE(black_count(10, 10, w, 28) > 200);
  TEST_ASSERT_EQUAL(0, black_count(0, 0, 10, 100));  // nothing left of x
}

void test_golden_chrome_bars() {
  ui::chrome::Painter p(g_fb);
  p.target().clear();
  ui::chrome::TopBar bar;
  bar.title = "Weather";
  bar.wifi_bars = 3;
  bar.battery_pct = 60;
  bar.hour = 10;
  bar.minute = 42;
  p.top_bar(bar);
  const char* hints[4] = {"menu", "refresh", "", "place"};
  p.hint_bar(hints);
  p.status_line("6-DAY  cached");
  // Content sample so the rect is visible in the golden.
  const ui::chrome::Rect r = ui::chrome::Painter::content_rect(true);
  p.text(ui::chrome::MARGIN, r.y + 12, "Portland, ME", ui::chrome::Font::Large);
  p.text(ui::chrome::MARGIN, r.y + 60, "Tonight - Ptly Cldy", ui::chrome::Font::Body);
  check_golden("chrome_bars");
}

void test_golden_digits() {
  gfx::Target t(g_fb);
  t.clear();
  gfx::digits::draw(t, 20, 20, 17, "10:42");  // clock, 119 px tall
  gfx::digits::draw(t, 20, 160, 14, "68^");    // weather
  gfx::digits::draw(t, 20, 280, 6, "0123456789");
  gfx::digits::draw(t, 20, 340, 6, "78/60 -5 a p");
  gfx::digits::draw(t, 20, 400, 3, "0123456789:/-ap\xC2\xB0");
  check_golden("digits");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_format_clock);
  RUN_TEST(test_slot_mapping);
  RUN_TEST(test_content_rect);
  RUN_TEST(test_wifi_off_draws_nothing_and_bars_grow);
  RUN_TEST(test_battery_fill_scales);
  RUN_TEST(test_fit_truncates);
  RUN_TEST(test_digits_metrics);
  RUN_TEST(test_digits_draw_reports_width_and_inks);
  RUN_TEST(test_golden_chrome_bars);
  RUN_TEST(test_golden_digits);
  return UNITY_END();
}
