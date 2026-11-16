// test_pager (Phase 3, task 3B): pager view renders a laid-out page plus the progress footer. Fixtures are built in
// memory (stored-ZIP EPUB with a PNG, plain text) so the test needs no files beyond the embedded NotoSerif TTFs.
// Goldens: page_{justified,ragged,image,txt}.png at the default text size, and _s0/_s2/_s3 for the other three sizes
// (byte-compared; mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites).
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "gfx/png_out.h"
#include "gfx/target.h"
#include "reader/pager.h"
#include "ui/chrome.h"

using namespace freeink::book;
using freeink::font::TtfFont;
typedef std::vector<uint8_t> Bytes;

static uint8_t g_fb[gfx::NATIVE_STRIDE * gfx::NATIVE_H];

void setUp() {}
void tearDown() {}

// ---------- file helpers ----------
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

// ---------- in-memory book source ----------
class MemSource : public BookSource {
 public:
  explicit MemSource(const Bytes& b) : b_(b) {}
  int32_t readAt(uint64_t off, void* dst, uint32_t len) override {
    if (off >= b_.size()) return 0;
    size_t n = b_.size() - (size_t)off;
    if (n > len) n = len;
    memcpy(dst, b_.data() + off, n);
    return (int32_t)n;
  }
  uint64_t size() const override { return b_.size(); }

 private:
  const Bytes& b_;
};

// ---------- stored-ZIP builder ----------
static uint32_t crc32(const uint8_t* d, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}
static void put16(Bytes& b, uint32_t v) { b.push_back(v & 255); b.push_back((v >> 8) & 255); }
static void put32(Bytes& b, uint32_t v) { put16(b, v & 0xFFFF); put16(b, v >> 16); }

struct ZipFile { std::string name; Bytes data; };
static Bytes make_zip(const std::vector<ZipFile>& files) {
  Bytes out, cd;
  for (const ZipFile& f : files) {
    const uint32_t off = (uint32_t)out.size();
    const uint32_t crc = crc32(f.data.data(), f.data.size());
    put32(out, 0x04034b50); put16(out, 20); put16(out, 0); put16(out, 0); put16(out, 0); put16(out, 0x21);
    put32(out, crc); put32(out, (uint32_t)f.data.size()); put32(out, (uint32_t)f.data.size());
    put16(out, (uint32_t)f.name.size()); put16(out, 0);
    out.insert(out.end(), f.name.begin(), f.name.end());
    out.insert(out.end(), f.data.begin(), f.data.end());
    put32(cd, 0x02014b50); put16(cd, 20); put16(cd, 20); put16(cd, 0); put16(cd, 0); put16(cd, 0); put16(cd, 0x21);
    put32(cd, crc); put32(cd, (uint32_t)f.data.size()); put32(cd, (uint32_t)f.data.size());
    put16(cd, (uint32_t)f.name.size()); put16(cd, 0); put16(cd, 0); put16(cd, 0); put16(cd, 0); put32(cd, 0);
    put32(cd, off);
    cd.insert(cd.end(), f.name.begin(), f.name.end());
  }
  const uint32_t cd_off = (uint32_t)out.size();
  out.insert(out.end(), cd.begin(), cd.end());
  put32(out, 0x06054b50); put16(out, 0); put16(out, 0); put16(out, (uint32_t)files.size());
  put16(out, (uint32_t)files.size()); put32(out, (uint32_t)cd.size()); put32(out, cd_off); put16(out, 0);
  return out;
}
static Bytes B(const std::string& s) { return Bytes(s.begin(), s.end()); }

// A 200x120 1-bit test picture: black frame, diagonal cross and a checker block.
static Bytes make_png() {
  const int w = 200, h = 120, stride = (w + 7) / 8;
  Bytes rows((size_t)stride * h, 0xFF);
  auto black = [&](int x, int y) { rows[(size_t)y * stride + (x >> 3)] &= (uint8_t)~(0x80 >> (x & 7)); };
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const bool edge = x < 3 || y < 3 || x >= w - 3 || y >= h - 3;
      const bool diag = abs(x * h / w - y) < 2 || abs((w - 1 - x) * h / w - y) < 2;
      const bool chk = x >= 70 && x < 130 && y >= 40 && y < 80 && (((x / 6) + (y / 6)) & 1);
      if (edge || diag || chk) black(x, y);
    }
  Bytes png(gfx::png_size_bound(w, h, stride));
  png.resize(gfx::png_encode(rows.data(), w, h, stride, png.data(), png.size()));
  return png;
}

static const char* SENTENCES[] = {
    "The ship rode low in the water as the tide turned against her, and the crew went quiet.",
    "Nobody aboard had expected the harbour to be so empty at that hour of the morning.",
    "A thin rope of smoke rose from the chandler's chimney, the only sign of life on the quay.",
    "She had been built to carry timber, not secrets, but the cargo below said otherwise.",
    "By noon the wind had swung round to the north and the long, grey swell began to build.",
    "The captain consulted his charts twice, then folded them away and said nothing at all.",
};
static std::string paragraph(int i, int n) {
  std::string s;
  for (int k = 0; k < n; k++) {
    s += SENTENCES[(i + k) % 6];
    s += ' ';
  }
  return s;
}
static std::string chapter_xhtml(bool with_image) {
  std::string x =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?><html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>c</title>"
      "</head><body><h1>The Long Swell</h1>";
  for (int i = 0; i < 14; i++) {
    if (with_image && i == 1) x += "<p><img src=\"pic.png\" alt=\"chart\"/></p>";
    x += "<p>";
    if (i == 2) x += "<em>Italic opening words</em> and <strong>bold ones</strong> before the plain text. ";
    x += paragraph(i, 3 + (i % 3)) + "</p>";
  }
  return x + "</body></html>";
}
static Bytes make_epub(bool with_image) {
  std::string opf =
      "<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"u\">"
      "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:identifier id=\"u\">x</dc:identifier>"
      "<dc:title>Pager Fixture</dc:title><dc:language>en</dc:language></metadata><manifest>"
      "<item id=\"c1\" href=\"c1.xhtml\" media-type=\"application/xhtml+xml\"/>"
      "<item id=\"pic\" href=\"pic.png\" media-type=\"image/png\"/></manifest><spine><itemref idref=\"c1\"/></spine>"
      "</package>";
  std::string cont =
      "<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
      "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles>"
      "</container>";
  std::vector<ZipFile> f = {{"mimetype", B("application/epub+zip")},
                            {"META-INF/container.xml", B(cont)},
                            {"OEBPS/content.opf", B(opf)},
                            {"OEBPS/c1.xhtml", B(chapter_xhtml(with_image))},
                            {"OEBPS/pic.png", make_png()}};
  return make_zip(f);
}
static std::string g_txt_override;  // when set, make_txt() returns this instead of the generated chapters
static Bytes make_txt() {
  if (!g_txt_override.empty()) return B(g_txt_override);
  std::string s;
  for (int i = 0; i < 20; i++) s += paragraph(i, 3 + (i % 4)) + "\n\n";
  return B(s);
}

// ---------- fonts ----------
struct Fonts {
  Bytes data[3];
  std::vector<uint8_t> glyph[3];
  freeink::font::Arena arena[3];
  TtfFont ttf[3];
  FontChain chain;
  void load(bool mono = false) {
    const char* serif[3] = {"assets/fonts/subset/NotoSerif-Regular.ttf", "assets/fonts/subset/NotoSerif-Bold.ttf",
                            "assets/fonts/subset/NotoSerif-Italic.ttf"};
    const char* jb[3] = {"assets/fonts/subset/JetBrainsMono-Medium.ttf",
                         "assets/fonts/subset/JetBrainsMono-Bold.ttf",
                         "assets/fonts/subset/JetBrainsMono-Medium.ttf"};  // no mono italic: Medium stands in
    const char** paths = mono ? jb : serif;
    const uint8_t flags[3] = {StyleNone, StyleBold, StyleItalic};
    for (int i = 0; i < 3; i++) {
      TEST_ASSERT_TRUE_MESSAGE(read_file(paths[i], data[i]), "reader font missing");
      glyph[i].resize(128 * 1024);
      arena[i].init(glyph[i].data(), glyph[i].size());
      TEST_ASSERT_TRUE(ttf[i].init(data[i].data(), (uint32_t)data[i].size(), arena[i]));
      TEST_ASSERT_TRUE(chain.add(&ttf[i], flags[i]));
    }
  }
};
static Fonts* g_fonts;      // the face under test (serif or mono)
static Fonts g_serif, g_mono;

// ---------- page production ----------
struct Pick : PageSink {
  uint32_t want_page = 0, seen = 0;
  bool want_image = false;
  uint32_t image_page = 0xFFFFFFFFu;
  int max_baseline = 0, max_img_bottom = 0;
  // render target
  const reader::Source* src = nullptr;
  const reader::Footer* footer = nullptr;
  bool rendered = false;
  reader::Orient orient = reader::Orient::Portrait;
  reader::Result result;
  bool onPage(const Page& p) override {
    for (uint16_t i = 0; i < p.runCount; i++)
      if (p.runs[i].baselineY > max_baseline) max_baseline = p.runs[i].baselineY;
    for (uint16_t i = 0; i < p.imageCount; i++)
      if (p.images[i].y + (int)p.images[i].height > max_img_bottom) max_img_bottom = p.images[i].y + p.images[i].height;
    if (p.imageCount > 0 && image_page == 0xFFFFFFFFu) image_page = seen;
    const bool target = want_image ? (p.imageCount > 0) : (seen == want_page);
    seen++;
    if (target && !rendered) {
      result = reader::render(g_fb, p, g_fonts->chain, *src, footer, orient);
      rendered = true;
    }
    return true;
  }
};

static std::vector<uint8_t> g_book_mem(128 * 1024), g_scratch_mem(512 * 1024);

struct Case {
  bool txt = false, image = false, justify = false;
  int size = reader::DEFAULT_TEXT_SIZE;
  uint32_t page = 1;
  bool mono = false, roomy = false;
  reader::Orient orient = reader::Orient::Portrait;
};

// Lays out the chapter and renders the chosen page into g_fb. Returns the pick for inspection.
static Pick produce(const Case& c, const reader::Footer* footer, Bytes* keep) {
  Bytes& file = *keep;
  file = c.txt ? make_txt() : make_epub(c.image);
  MemSource src(file);
  freeink::font::Arena book(g_book_mem.data(), g_book_mem.size());
  freeink::font::Arena scratch(g_scratch_mem.data(), g_scratch_mem.size());
  LayoutParams lp;
  reader::apply_geometry(lp, c.orient);
  lp.baseSizePx = reader::TEXT_SIZES_PX[c.size];
  lp.lineSpacingPct = c.roomy ? reader::SPACING_ROOMY_PCT : reader::SPACING_NORMAL_PCT;
  g_fonts = c.mono ? &g_mono : &g_serif;
  lp.font = &g_fonts->chain;
  lp.defaultAlign = c.justify ? TextAlign::Justify : TextAlign::Left;
  static Book bk;
  reader::Source rs;
  Pick pick;
  pick.want_page = c.page;
  pick.want_image = c.image;
  pick.footer = footer;
  pick.orient = c.orient;
  if (c.txt) {
    pick.src = &rs;  // no zip: TXT has no images
    TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)ChapterLayout::layoutPlainText(src, lp, scratch, pick));
  } else {
    TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)bk.open(src, book, scratch));
    rs.source = &src;
    rs.zip = &bk.zip();
    rs.scratch = &scratch;
    pick.src = &rs;
    const ManifestItem* item = bk.spineItem(0);
    TEST_ASSERT_NOT_NULL(item);
    const ZipEntry* e = bk.zip().find(item->href);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok,
                          (int)ChapterLayout::layout(src, bk.zip(), *e, e->name, lp, scratch, pick));
  }
  TEST_ASSERT_TRUE_MESSAGE(pick.rendered, "target page was not produced");
  return pick;
}

static int ink_in(int x0, int y0, int x1, int y1) {  // logical rect, black pixel count
  int n = 0;
  for (int y = y0; y < y1; y++)
    for (int x = x0; x < x1; x++) {
      int nx, ny;
      gfx::to_native(x, y, board::UI_ORIENTATION, &nx, &ny);
      n += !((g_fb[ny * gfx::NATIVE_STRIDE + (nx >> 3)] >> (7 - (nx & 7))) & 1);
    }
  return n;
}

static const char* size_suffix(int s) {
  static const char* sfx[reader::NUM_TEXT_SIZES] = {"_s0", "", "_s2", "_s3", "_s4"};  // one entry per text size
  return sfx[s];
}

static const char* const BOOK_TITLE = "The Long Swell";

static reader::Footer sample_footer(const char* title, int page, int pages) {
  reader::Footer f;
  f.top.title = title;
  f.top.wifi_bars = 3;
  f.top.battery_pct = 80;
  f.top.hour = 10;
  f.top.minute = 42;
  f.page = page;
  f.pages = pages;
  return f;
}

static void golden_case(const std::string& name, const Case& c, const char* title) {
  reader::Footer f = sample_footer(title, (int)c.page + 1, 12);
  Bytes keep;
  Pick p = produce(c, &f, &keep);
  TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)p.result.images);
  TEST_ASSERT_EQUAL_UINT32(0, p.result.missing_glyphs);
  TEST_ASSERT_TRUE(ink_in(0, reader::BODY_TOP, reader::PAGE_W, reader::BODY_BOTTOM) > 800);
  TEST_ASSERT_TRUE(ink_in(0, 0, reader::PAGE_W, reader::BODY_TOP) > 100);                      // top bar present
  TEST_ASSERT_TRUE(ink_in(0, reader::BODY_BOTTOM, reader::PAGE_W, reader::PAGE_H) > 100);      // hint bar present
  check_golden(name);
}

static void golden_set(const char* base, Case c, const char* title) {
  for (int s = 0; s < reader::NUM_TEXT_SIZES; s++) {
    c.size = s;
    golden_case(std::string(base) + size_suffix(s), c, title);
  }
}

void test_golden_justified() { Case c; c.justify = true; golden_set("page_justified", c, BOOK_TITLE); }
void test_golden_ragged() { Case c; golden_set("page_ragged", c, BOOK_TITLE); }
void test_golden_image() { Case c; c.image = true; c.justify = true; golden_set("page_image", c, BOOK_TITLE); }
void test_golden_txt() { Case c; c.txt = true; c.justify = true; golden_set("page_txt", c, BOOK_TITLE); }

// Reference look: JetBrains Mono, roomy lines (default size plus every size), and the two mixed combinations.
void test_golden_mono_roomy() { Case c; c.mono = true; c.roomy = true; golden_set("page_mono_roomy", c, BOOK_TITLE); }
void test_golden_mono_normal() { Case c; c.mono = true; c.txt = true; golden_case("page_mono_normal", c, BOOK_TITLE); }
void test_golden_serif_roomy() { Case c; c.roomy = true; c.justify = true; golden_case("page_serif_roomy", c, BOOK_TITLE); }
void test_golden_mono_roomy_image() { Case c; c.mono = true; c.roomy = true; c.image = true; golden_case("page_mono_roomy_image", c, BOOK_TITLE); }

// ---------- landscape (R5) ----------
// Logical pixel (x, y) of the 800 x 480 landscape page in the native frame.
static bool land_black(reader::Orient o, int x, int y) {
  const int nx = o == reader::Orient::Landscape ? x : gfx::NATIVE_W - 1 - x;
  const int ny = o == reader::Orient::Landscape ? y : gfx::NATIVE_H - 1 - y;
  return !((g_fb[ny * gfx::NATIVE_STRIDE + (nx >> 3)] >> (7 - (nx & 7))) & 1);
}
static int land_ink(reader::Orient o, int x0, int y0, int x1, int y1) {
  int n = 0;
  for (int y = y0; y < y1; y++)
    for (int x = x0; x < x1; x++) n += land_black(o, x, y);
  return n;
}
static void check_golden_landscape(const std::string& name, reader::Orient o) {
  static uint8_t logical[(gfx::NATIVE_W / 8) * gfx::NATIVE_H];
  memset(logical, 0xFF, sizeof logical);
  for (int y = 0; y < gfx::NATIVE_H; y++)
    for (int x = 0; x < gfx::NATIVE_W; x++)
      if (land_black(o, x, y)) logical[y * (gfx::NATIVE_W / 8) + (x >> 3)] &= (uint8_t)~(0x80 >> (x & 7));
  const int stride = gfx::NATIVE_W / 8;
  Bytes now(gfx::png_size_bound(gfx::NATIVE_W, gfx::NATIVE_H, stride));
  size_t n = gfx::png_encode(logical, gfx::NATIVE_W, gfx::NATIVE_H, stride, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = "test/golden/" + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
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

void test_geometry_table() {
  using namespace reader;
  const Geometry& p = geometry(Orient::Portrait);
  TEST_ASSERT_EQUAL_INT(480, p.page_w);
  TEST_ASSERT_EQUAL_INT(800, p.page_h);
  TEST_ASSERT_EQUAL_INT(BODY_TOP, p.body_top());
  TEST_ASSERT_EQUAL_INT(BODY_BOTTOM, p.body_bottom());
  TEST_ASSERT_EQUAL_INT(MARGIN_X, p.margin_x);
  for (Orient o : {Orient::Landscape, Orient::LandscapeFlip}) {
    const Geometry& g = geometry(o);
    TEST_ASSERT_EQUAL_INT(800, g.page_w);
    TEST_ASSERT_EQUAL_INT(480, g.page_h);
    TEST_ASSERT_EQUAL_INT(480 - TOP_H - HINT_H, g.body_h());
    LayoutParams lp;
    apply_geometry(lp, o);
    TEST_ASSERT_EQUAL_INT(800, lp.pageWidth);
    TEST_ASSERT_EQUAL_INT(480, lp.pageHeight);
    TEST_ASSERT_EQUAL_INT(g.margin_x, lp.marginLeft);
    TEST_ASSERT_EQUAL_INT(g.body_top() + g.margin_top, lp.marginTop);
    TEST_ASSERT_EQUAL_INT(g.hint_h + g.margin_bottom, lp.marginBottom);
  }
  TEST_ASSERT_EQUAL_INT((int)Orient::Portrait, (int)orient_from_setting(""));
  TEST_ASSERT_EQUAL_INT((int)Orient::Portrait, (int)orient_from_setting("sideways"));
  TEST_ASSERT_EQUAL_INT((int)Orient::Landscape, (int)orient_from_setting("Landscape"));
  TEST_ASSERT_EQUAL_INT((int)Orient::LandscapeFlip, (int)orient_from_setting("landscape-flip"));
}

static void landscape_case(const std::string& name, Case c) {
  using reader::Orient;
  const reader::Geometry& g = reader::geometry(c.orient);
  reader::Footer f = sample_footer(BOOK_TITLE, (int)c.page + 1, 12);
  Bytes keep;
  Pick p = produce(c, &f, &keep);
  TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)p.result.images);
  TEST_ASSERT_EQUAL_UINT32(0, p.result.missing_glyphs);
  // No text below the body or past the margins; bars present at the full 800 px width.
  TEST_ASSERT_TRUE(p.max_baseline <= g.body_bottom());
  TEST_ASSERT_TRUE(land_ink(c.orient, 0, g.body_top(), g.page_w, g.body_bottom()) > 800);
  TEST_ASSERT_TRUE(land_ink(c.orient, 0, 0, g.page_w, g.top_h) > 100);
  TEST_ASSERT_TRUE(land_ink(c.orient, 0, g.page_h - g.hint_h, g.page_w, g.page_h) > 100);
  // The top bar's clock sits at the right edge and the hint bar spans all four slots of the 800 px width.
  TEST_ASSERT_TRUE(land_ink(c.orient, g.page_w - 120, 0, g.page_w, g.top_h - 1) > 20);
  for (int slot = 0; slot < 4; slot++)
    TEST_ASSERT_TRUE(land_ink(c.orient, slot * 200, g.page_h - g.hint_h + 2, slot * 200 + 200, g.page_h) > 10);
  // Side margins are clear (the bars' hairlines excepted).
  TEST_ASSERT_EQUAL_INT(0, land_ink(c.orient, 0, g.body_top() + 1, g.margin_x - 4, g.body_bottom()));
  TEST_ASSERT_EQUAL_INT(0, land_ink(c.orient, g.page_w - g.margin_x + 4, g.body_top() + 1, g.page_w, g.body_bottom()));
  check_golden_landscape(name, c.orient);
}
void test_golden_landscape() {
  Case c; c.justify = true; c.orient = reader::Orient::Landscape;
  landscape_case("page_landscape", c);
}
void test_golden_landscape_image() {
  Case c; c.justify = true; c.image = true; c.orient = reader::Orient::Landscape;
  landscape_case("page_landscape_image", c);
}
void test_golden_landscape_flip() {
  Case c; c.justify = true; c.orient = reader::Orient::LandscapeFlip;
  landscape_case("page_landscape_flip", c);
}
// The flipped frame is the plain landscape frame turned 180 degrees, bit for bit.
void test_landscape_flip_is_rotated_landscape() {
  Case c; c.justify = true; c.txt = true;
  static uint8_t a[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
  c.orient = reader::Orient::Landscape;
  Bytes k1;
  produce(c, nullptr, &k1);
  memcpy(a, g_fb, sizeof a);
  c.orient = reader::Orient::LandscapeFlip;
  Bytes k2;
  produce(c, nullptr, &k2);
  for (int y = 0; y < gfx::NATIVE_H; y++)
    for (int x = 0; x < gfx::NATIVE_W; x++) {
      const bool wa = (a[y * gfx::NATIVE_STRIDE + (x >> 3)] >> (7 - (x & 7))) & 1;
      const int fx = gfx::NATIVE_W - 1 - x, fy = gfx::NATIVE_H - 1 - y;
      const bool wb = (g_fb[fy * gfx::NATIVE_STRIDE + (fx >> 3)] >> (7 - (fx & 7))) & 1;
      if (wa != wb) TEST_FAIL_MESSAGE("flip differs from the 180 degree turn of landscape");
    }
}
// Portrait is unchanged by the orientation parameter (default argument = the old behaviour).
void test_portrait_default_matches_explicit() {
  Case c; c.txt = true; c.justify = true;
  static uint8_t a[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
  Bytes k1, k2;
  produce(c, nullptr, &k1);
  memcpy(a, g_fb, sizeof a);
  c.orient = reader::Orient::Portrait;
  produce(c, nullptr, &k2);
  TEST_ASSERT_EQUAL_MEMORY(a, g_fb, sizeof a);
}

// Latin text must never fall back to .notdef: precomposed accents, NFD (base + combining mark, as macOS writes file
// names and many TXT files), Latin Extended Additional (Vietnamese), modifier letters, curly quotes, guillemets, euro.
void test_latin_text_has_no_missing_glyphs() {
  g_txt_override =
      "The quick brown fox: \xC3\xA9\xC3\xA8\xC3\xAA\xC3\xAB \xC3\xA0\xC3\xA2 \xC3\xBC\xC3\xB6\xC3\xA4 \xC3\xB1 \xC3\xA7 "
      "\xC5\x81\xC3\xB3" "d\xC5\xBA Dvo\xC5\x99\xC3\xA1k \xE2\x80\x9Cquoted\xE2\x80\x9D \xE2\x80\x98it\xE2\x80\x99s\xE2\x80\x99 "
      "\xC2\xAB""guillemets\xC2\xBB \xE2\x80\x94 \xE2\x82\xAC 5 \xE2\x84\xA2\n\n"
      "NFD: e\xCC\x81 a\xCC\x80 o\xCC\x88 n\xCC\x83 c\xCC\xA7 u\xCC\x8A z\xCC\x8C\n\n"
      "Extended: \xE1\xBA\xA1 \xE1\xBB\x87 \xE1\xBB\xB3 \xE1\xBA\x81 \xE1\xBA\x9E \xCB\x86 \xCB\x9C \xCB\x87 \xCA\xBC\n";
  for (int mono = 0; mono < 2; mono++) {
    Case c;
    c.txt = true;
    c.page = 0;
    c.mono = mono;
    Bytes keep;
    Pick p = produce(c, nullptr, &keep);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, p.result.missing_glyphs, mono ? "mono face" : "serif face");
  }
  g_txt_override.clear();
}

// Serif punctuation must survive the text threshold at every reader size: a comma has ink below the baseline (the
// period's lowest row) and its bitmap differs from the period's.
static void ink_bbox(int* top, int* bottom, int* count) {
  *top = 1 << 20;
  *bottom = -1;
  *count = 0;
  for (int y = reader::BODY_TOP; y < reader::BODY_BOTTOM; y++)
    for (int x = 0; x < reader::PAGE_W; x++) {
      int nx, ny;
      gfx::to_native(x, y, board::UI_ORIENTATION, &nx, &ny);
      if (!((g_fb[ny * gfx::NATIVE_STRIDE + (nx >> 3)] >> (7 - (nx & 7))) & 1)) {
        if (y < *top) *top = y;
        if (y > *bottom) *bottom = y;
        (*count)++;
      }
    }
}
void test_serif_comma_differs_from_period_at_every_size() {
  for (int mono = 0; mono < 2; mono++)
    for (int s = 0; s < reader::NUM_TEXT_SIZES; s++) {
      int t[2], b[2], n[2];
      for (int k = 0; k < 2; k++) {
        g_txt_override = k ? ".........." : ",,,,,,,,,,";
        Case c;
        c.txt = true;
        c.page = 0;
        c.size = s;
        c.mono = mono;
        Bytes keep;
        produce(c, nullptr, &keep);
        ink_bbox(&t[k], &b[k], &n[k]);
        TEST_ASSERT_TRUE_MESSAGE(n[k] > 0, "punctuation drew nothing");
      }
      g_txt_override.clear();
      char m[96];
      snprintf(m, sizeof m, "%s size %d: comma must reach below the period", mono ? "mono" : "serif", reader::TEXT_SIZES_PX[s]);
      TEST_ASSERT_TRUE_MESSAGE(b[0] > b[1], m);
      snprintf(m, sizeof m, "%s size %d: comma must differ from the period", mono ? "mono" : "serif", reader::TEXT_SIZES_PX[s]);
      TEST_ASSERT_TRUE_MESSAGE(n[0] != n[1] || t[0] != t[1], m);
    }
}

void test_text_stays_between_bars_in_every_combination() {
  for (int mono = 0; mono < 2; mono++)
    for (int roomy = 0; roomy < 2; roomy++)
      for (int s = 0; s < reader::NUM_TEXT_SIZES; s++) {
        Case c; c.size = s; c.image = true; c.justify = true; c.mono = mono; c.roomy = roomy;
        Bytes keep;
        Pick p = produce(c, nullptr, &keep);
        TEST_ASSERT_TRUE(p.max_baseline > reader::BODY_TOP && p.max_baseline < reader::BODY_BOTTOM);
        TEST_ASSERT_TRUE(p.max_img_bottom <= reader::BODY_BOTTOM);
        // Without chrome both bands are blank.
        TEST_ASSERT_EQUAL_INT(0, ink_in(0, 0, reader::PAGE_W, reader::BODY_TOP));
        TEST_ASSERT_EQUAL_INT(0, ink_in(0, reader::BODY_BOTTOM, reader::PAGE_W, reader::PAGE_H));
      }
}

void test_roomy_spacing_means_fewer_lines_per_page() {
  // Same text, same size: roomy puts fewer text lines on page 0 than normal, in both faces.
  for (int mono = 0; mono < 2; mono++) {
    int lines[2];
    for (int roomy = 0; roomy < 2; roomy++) {
      Case c; c.txt = true; c.page = 0; c.mono = mono; c.roomy = roomy;
      Bytes keep;
      Pick p = produce(c, nullptr, &keep);
      (void)p;
      int rows = 0;
      bool in = false;
      for (int y = reader::BODY_TOP; y < reader::BODY_BOTTOM; y++) {
        const bool ink = ink_in(0, y, reader::PAGE_W, y + 1) > 0;
        if (ink && !in) rows++;
        in = ink;
      }
      lines[roomy] = rows;
    }
    TEST_ASSERT_TRUE_MESSAGE(lines[1] < lines[0], "roomy must fit fewer lines");
  }
}

void test_justify_changes_right_edge() {
  Case c; c.page = 1;
  Bytes keep;
  produce(c, nullptr, &keep);
  const int ragged = ink_in(reader::PAGE_W - reader::MARGIN_X - 4, reader::BODY_TOP, reader::PAGE_W - reader::MARGIN_X, reader::BODY_BOTTOM);
  c.justify = true;
  produce(c, nullptr, &keep);
  const int just = ink_in(reader::PAGE_W - reader::MARGIN_X - 4, reader::BODY_TOP, reader::PAGE_W - reader::MARGIN_X, reader::BODY_BOTTOM);
  TEST_ASSERT_TRUE_MESSAGE(just > ragged * 2, "justified text should reach the right margin on most lines");
}

void test_image_page_has_picture_ink() {
  Case c; c.image = true;
  Bytes keep;
  Pick p = produce(c, nullptr, &keep);
  TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)p.result.images);
  TEST_ASSERT_TRUE(p.max_img_bottom > 0);
  // The picture has a heavy black frame, so its band carries a lot of ink.
  TEST_ASSERT_TRUE(ink_in(reader::MARGIN_X, reader::BODY_TOP, reader::PAGE_W - reader::MARGIN_X, reader::BODY_BOTTOM) > 3000);
}

void test_missing_image_source_draws_outline_not_crash() {
  // A page with an image but no source: placeholder frame, status reported.
  struct S : PageSink {
    reader::Result r;
    bool done = false;
    bool onPage(const Page& p) override {
      if (p.imageCount > 0 && !done) {
        reader::Source none;
        r = reader::render(g_fb, p, g_serif.chain, none, nullptr);
        done = true;
      }
      return true;
    }
  } sink;
  Bytes file = make_epub(true);
  MemSource src(file);
  freeink::font::Arena book(g_book_mem.data(), g_book_mem.size());
  freeink::font::Arena scratch(g_scratch_mem.data(), g_scratch_mem.size());
  Book bk;
  TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)bk.open(src, book, scratch));
  LayoutParams lp;
  reader::apply_geometry(lp);
  lp.font = &g_serif.chain;
  const ZipEntry* e = bk.zip().find(bk.spineItem(0)->href);
  ChapterLayout::layout(src, bk.zip(), *e, e->name, lp, scratch, sink);
  TEST_ASSERT_TRUE(sink.done);
  TEST_ASSERT_EQUAL_INT((int)BookStatus::NotFound, (int)sink.r.images);
  TEST_ASSERT_TRUE(ink_in(0, reader::BODY_TOP, reader::PAGE_W, reader::BODY_BOTTOM) > 200);
}

void test_scratch_mark_restored_after_images() {
  Bytes file = make_epub(true);
  MemSource src(file);
  freeink::font::Arena book(g_book_mem.data(), g_book_mem.size());
  freeink::font::Arena scratch(g_scratch_mem.data(), g_scratch_mem.size());
  Book bk;
  TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)bk.open(src, book, scratch));
  const size_t before = scratch.mark();
  struct S : PageSink {
    reader::Source rs;
    bool done = false;
    bool onPage(const Page& p) override {
      if (p.imageCount > 0 && !done) {
        reader::render(g_fb, p, g_serif.chain, rs, nullptr);
        done = true;
      }
      return true;
    }
  } sink;
  sink.rs.source = &src;
  sink.rs.zip = &bk.zip();
  sink.rs.scratch = &scratch;
  LayoutParams lp;
  reader::apply_geometry(lp);
  lp.font = &g_serif.chain;
  const ZipEntry* e = bk.zip().find(bk.spineItem(0)->href);
  // Layout manages its own scratch; render must leave the arena as it found it.
  TEST_ASSERT_EQUAL_INT((int)BookStatus::Ok, (int)ChapterLayout::layout(src, bk.zip(), *e, e->name, lp, scratch, sink));
  TEST_ASSERT_TRUE(sink.done);
  TEST_ASSERT_EQUAL_UINT32((uint32_t)before, (uint32_t)scratch.mark());
}

void test_footer_text_and_truncation() {
  char b[8];
  reader::percent_text(0, b, sizeof b); TEST_ASSERT_EQUAL_STRING("0%", b);
  reader::percent_text(375, b, sizeof b); TEST_ASSERT_EQUAL_STRING("37%", b);
  reader::percent_text(1000, b, sizeof b); TEST_ASSERT_EQUAL_STRING("100%", b);
  reader::percent_text(5000, b, sizeof b); TEST_ASSERT_EQUAL_STRING("100%", b);
  reader::percent_text(-4, b, sizeof b); TEST_ASSERT_EQUAL_STRING("0%", b);

  // A very long (multi-byte) title is cut to fit: nothing is drawn outside the two bars, and the text area stays blank.
  std::string title;
  for (int i = 0; i < 40; i++) title += "Zażółć gęślą ";
  memset(g_fb, 0xFF, sizeof g_fb);
  reader::Footer f = sample_footer(title.c_str(), 3, 9);
  reader::draw_chrome(g_fb, f);
  TEST_ASSERT_EQUAL_INT(0, ink_in(0, reader::BODY_TOP, reader::PAGE_W, reader::BODY_BOTTOM));
  TEST_ASSERT_TRUE(ink_in(0, 0, reader::PAGE_W, reader::BODY_TOP) > 100);
  TEST_ASSERT_TRUE(ink_in(0, reader::BODY_BOTTOM, reader::PAGE_W, reader::PAGE_H) > 100);
  // The counter lives in the Ok slot ("3 / 9"), "shelf" in the Back slot: both slot columns carry ink, and no counter
  // means the Ok column holds only the hairline.
  const int ok_x = ui::chrome::slot_center_x(1) - 50, back_x = ui::chrome::slot_center_x(0) - 50;
  const int y0 = reader::BODY_BOTTOM + 2;
  TEST_ASSERT_TRUE(ink_in(ok_x, y0, ok_x + 100, reader::PAGE_H) > 30);
  TEST_ASSERT_TRUE(ink_in(back_x, y0, back_x + 100, reader::PAGE_H) > 30);
  memset(g_fb, 0xFF, sizeof g_fb);
  reader::Footer e = sample_footer("", 0, 0);
  reader::draw_chrome(g_fb, e);
  TEST_ASSERT_EQUAL_INT(0, ink_in(ok_x, y0, ok_x + 100, reader::PAGE_H));
  TEST_ASSERT_TRUE(ink_in(back_x, y0, back_x + 100, reader::PAGE_H) > 30);
}

void test_geometry() {
  LayoutParams lp;
  lp.baseSizePx = 33;
  reader::apply_geometry(lp);
  TEST_ASSERT_EQUAL_INT(480, lp.pageWidth);
  TEST_ASSERT_EQUAL_INT(800, lp.pageHeight);
  TEST_ASSERT_EQUAL_INT(reader::TOP_H + reader::MARGIN_TOP, lp.marginTop);
  TEST_ASSERT_EQUAL_INT(reader::HINT_H + reader::MARGIN_BOTTOM, lp.marginBottom);
  TEST_ASSERT_EQUAL_INT(800 - reader::TOP_H - reader::HINT_H, reader::BODY_H);
  TEST_ASSERT_EQUAL_INT(33, lp.baseSizePx);
  TEST_ASSERT_EQUAL_INT(5, reader::NUM_TEXT_SIZES);
  TEST_ASSERT_EQUAL_INT(42, reader::TEXT_SIZES_PX[4]);  // Huge (owner, session 1)
}

int main(int, char**) {
  g_serif.load(false);
  g_mono.load(true);
  g_fonts = &g_serif;
  UNITY_BEGIN();
  RUN_TEST(test_geometry);
  RUN_TEST(test_geometry_table);
  RUN_TEST(test_golden_landscape);
  RUN_TEST(test_golden_landscape_image);
  RUN_TEST(test_golden_landscape_flip);
  RUN_TEST(test_landscape_flip_is_rotated_landscape);
  RUN_TEST(test_portrait_default_matches_explicit);
  RUN_TEST(test_latin_text_has_no_missing_glyphs);
  RUN_TEST(test_footer_text_and_truncation);
  RUN_TEST(test_serif_comma_differs_from_period_at_every_size);
  RUN_TEST(test_text_stays_between_bars_in_every_combination);
  RUN_TEST(test_roomy_spacing_means_fewer_lines_per_page);
  RUN_TEST(test_justify_changes_right_edge);
  RUN_TEST(test_image_page_has_picture_ink);
  RUN_TEST(test_missing_image_source_draws_outline_not_crash);
  RUN_TEST(test_scratch_mark_restored_after_images);
  RUN_TEST(test_golden_justified);
  RUN_TEST(test_golden_ragged);
  RUN_TEST(test_golden_image);
  RUN_TEST(test_golden_txt);
  RUN_TEST(test_golden_mono_roomy);
  RUN_TEST(test_golden_mono_normal);
  RUN_TEST(test_golden_serif_roomy);
  RUN_TEST(test_golden_mono_roomy_image);
  return UNITY_END();
}
