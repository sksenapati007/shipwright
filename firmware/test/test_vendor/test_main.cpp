// test_vendor (Phase 0, task 0.5): vendored libs and SDK libraries work in the native env.
// Lua runs, sha256("abc"), qrcodegen "hi", FreeInkUI draws a header into a 48,000-byte buffer,
// FreeInkBook opens the 2-chapter fixture EPUB and paginates chapter 1 with NotoSerif.
// Run from the firmware directory (pio test does): fixture and font paths are relative to it.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <unity.h>

#include <climits>  // before Lua headers: see src/vendor_link.cpp
extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "qrcodegen.h"
#include "sha256.h"
}

#include <FreeInkBook.h>
#include <FreeInkUI.h>
#include <FreeInkUIDisplayTarget.h>
#include <TtfFont.h>
#include <layout/ChapterLayout.h>

#include "vendor_link.h"
#include "gfx/fonts/NotoSans14Font.h"
#include "gfx/fonts/NotoSans20BoldFont.h"
#include "gfx/fonts/NotoSans20Font.h"
#include "gfx/fonts/NotoSansClock120Font.h"

#define EPUB_PATH "test/fixtures/two_chapter.epub"
#define SERIF_PATH "assets/fonts/NotoSerif/NotoSerif-Regular.ttf"

void setUp() {}
void tearDown() {}

static void test_lua_one_plus_one() {
  lua_State* L = luaL_newstate();
  TEST_ASSERT_NOT_NULL(L);
  luaL_openlibs(L);
  TEST_ASSERT_EQUAL_INT(0, luaL_dostring(L, "return 1+1"));
  TEST_ASSERT_EQUAL_INT(2, (int)lua_tointeger(L, -1));
  TEST_ASSERT_EQUAL_INT(0, luaL_dostring(L, "return _VERSION"));
  TEST_ASSERT_EQUAL_STRING("Lua 5.4", lua_tostring(L, -1));
  lua_close(L);
}

static void test_sha256_abc() {
  static const uint8_t want[32] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
                                   0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
                                   0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
  SHA256_CTX ctx;
  BYTE out[SHA256_BLOCK_SIZE];
  sha256_init(&ctx);
  sha256_update(&ctx, (const BYTE*)"abc", 3);
  sha256_final(&ctx, out);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, out, 32);
}

static void test_qrcodegen_hi() {
  uint8_t temp[qrcodegen_BUFFER_LEN_MAX];
  uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
  bool ok = qrcodegen_encodeText("hi", temp, qr, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN,
                                 qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true);
  TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_EQUAL_INT(21, qrcodegen_getSize(qr));  // version 1
  // Finder pattern: top-left 7x7 corner is dark, the ring inside it is light.
  TEST_ASSERT_TRUE(qrcodegen_getModule(qr, 0, 0));
  TEST_ASSERT_TRUE(qrcodegen_getModule(qr, 6, 6));
  TEST_ASSERT_FALSE(qrcodegen_getModule(qr, 1, 1));
  TEST_ASSERT_TRUE(qrcodegen_getModule(qr, 3, 3));
  int dark = 0;
  for (int y = 0; y < 21; y++)
    for (int x = 0; x < 21; x++) dark += qrcodegen_getModule(qr, x, y);
  TEST_ASSERT_TRUE(dark > 100 && dark < 341);
}

static void test_ui_header_into_48000_bytes() {
  using namespace freeink::ui;
  constexpr int16_t W = 800, H = 480, WB = W / 8;
  static uint8_t fb[WB * H];
  TEST_ASSERT_EQUAL_INT(48000, (int)sizeof(fb));
  memset(fb, 0xFF, sizeof(fb));
  DisplayTarget target(fb, W, H, WB, Orientation::LandscapeCounterClockwise);
  TEST_ASSERT_TRUE(target.ready());
  // Generated fonts bind to slots; the header must still render with the slot-0 font.
  target.setFont(0, kNotoSans20Font);
  target.setFont(1, kNotoSans14Font);
  target.setFont(2, kNotoSans20BoldFont);
  TEST_ASSERT_EQUAL_INT(kNotoSans20Font.yAdvance, target.lineHeight(0));
  TEST_ASSERT_EQUAL_INT(kNotoSans14Font.yAdvance, target.lineHeight(1));
  TEST_ASSERT_TRUE(kNotoSansClock120Font.yAdvance >= 120);

  DeviceContext device;
  device.width = W;
  device.height = H;
  device.orientation = Orientation::LandscapeCounterClockwise;
  InputSnapshot input;
  InteractionBuffer<8> interactions;
  Frame<8> frame(target, device, input, interactions);
  HeaderProps props;
  props.title = "Shipwright";
  props.borderEdges = EdgeBottom;
  header(frame, Rect{0, 0, W, 44}, props);

  size_t ink = 0;
  for (size_t i = 0; i < sizeof(fb); i++) ink += (fb[i] != 0xFF);
  TEST_ASSERT_TRUE(ink > 0);
  // Nothing outside the 44 px header band (rows 0..43) may be touched.
  for (int y = 44; y < H; y++)
    for (int x = 0; x < WB; x++) TEST_ASSERT_EQUAL_HEX8(0xFF, fb[y * WB + x]);
}

class FileSource : public freeink::book::BookSource {
 public:
  ~FileSource() override {
    if (f_) fclose(f_);
  }
  bool open(const char* p) {
    f_ = fopen(p, "rb");
    if (!f_) return false;
    fseek(f_, 0, SEEK_END);
    size_ = (uint64_t)ftell(f_);
    return true;
  }
  int32_t readAt(uint64_t off, void* dst, uint32_t len) override {
    if (fseek(f_, (long)off, SEEK_SET) != 0) return -1;
    return (int32_t)fread(dst, 1, len, f_);
  }
  uint64_t size() const override { return size_; }

 private:
  FILE* f_ = nullptr;
  uint64_t size_ = 0;
};

struct CountSink : freeink::book::PageSink {
  uint32_t pages = 0, runs = 0;
  std::string text;
  bool onPage(const freeink::book::Page& p) override {
    pages++;
    for (uint16_t i = 0; i < p.runCount; i++) {
      runs++;
      if (text.size() < 4000) text.append(p.runs[i].text, p.runs[i].len).push_back(' ');
    }
    return true;
  }
};

static void test_book_opens_and_paginates_with_serif() {
  using namespace freeink::book;
  using freeink::font::Arena;
  using freeink::font::TtfFont;

  FileSource src;
  TEST_ASSERT_TRUE_MESSAGE(src.open(EPUB_PATH), "run make_fixtures.py: fixture missing");
  static uint8_t bookBuf[64 * 1024];
  static std::vector<uint8_t> scratchBuf(256 * 1024);
  Arena bookArena(bookBuf, sizeof(bookBuf));
  Arena scratch(scratchBuf.data(), scratchBuf.size());
  Book book;
  TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)book.open(src, bookArena, scratch));
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)book.spineCount());
  TEST_ASSERT_EQUAL_STRING("Shipwright Fixture", book.metadata().title);
  TEST_ASSERT_TRUE(book.tocCount() >= 2);

  // NotoSerif Regular (assets/fonts) as the layout font.
  FILE* ff = fopen(SERIF_PATH, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(ff, "NotoSerif missing");
  std::vector<uint8_t> fontData(1024 * 1024);
  size_t n = fread(fontData.data(), 1, fontData.size(), ff);
  fclose(ff);
  TEST_ASSERT_TRUE(n > 100 * 1024 && n < fontData.size());
  static uint8_t glyphBuf[64 * 1024];
  Arena glyphArena(glyphBuf, sizeof(glyphBuf));
  TtfFont font;
  TEST_ASSERT_TRUE(font.init(fontData.data(), (uint32_t)n, glyphArena));
  TEST_ASSERT_TRUE(font.hasGlyph('A'));
  TEST_ASSERT_TRUE(font.advance('M', 20, 0) > font.advance('i', 20, 0));

  LayoutParams params;
  params.pageWidth = 800;
  params.pageHeight = 480;
  params.baseSizePx = 20;
  params.font = &font;
  CountSink sink;
  const ManifestItem* item = book.spineItem(0);
  TEST_ASSERT_NOT_NULL(item);
  const ZipEntry* entry = book.zip().find(item->href);
  TEST_ASSERT_NOT_NULL(entry);
  uint32_t pages = 0;
  TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok,
                        (int)ChapterLayout::layout(src, book.zip(), *entry, entry->name, params, scratch, sink,
                                                   &pages));
  TEST_ASSERT_TRUE_MESSAGE(pages >= 2, "chapter 1 should span several pages");
  TEST_ASSERT_EQUAL_UINT32(pages, sink.pages);
  TEST_ASSERT_NOT_NULL(strstr(sink.text.c_str(), "Chapter One"));
  TEST_ASSERT_NOT_NULL(strstr(sink.text.c_str(), "anchor"));
}

static void test_link_probe() {
  VendorLinkInfo v = vendor_link_probe();
  TEST_ASSERT_EQUAL_STRING("Lua 5.4.9", v.lua_version);
  TEST_ASSERT_EQUAL_HEX8(0xba, v.sha256_abc_0);
  TEST_ASSERT_EQUAL_INT(21, v.qr_hi_size);
  TEST_ASSERT_EQUAL_INT(5, v.sdk_refs);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_lua_one_plus_one);
  RUN_TEST(test_sha256_abc);
  RUN_TEST(test_qrcodegen_hi);
  RUN_TEST(test_ui_header_into_48000_bytes);
  RUN_TEST(test_book_opens_and_paginates_with_serif);
  RUN_TEST(test_link_probe);
  return UNITY_END();
}
