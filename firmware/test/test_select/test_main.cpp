// test_select (Phase 7.5, task R2): word selection on a laid-out page (reader/select). Pages come from the real layout
// (plain-text chapter, serif face, justified and ragged) so box geometry is checked against what is actually drawn.
// Goldens: select_cursor.png, select_range.png.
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
#include "hal/host/hooks.h"
#include "reader/pager.h"
#include "reader/select.h"
#include "ui/chrome.h"

using namespace freeink::book;
using freeink::font::TtfFont;
namespace sel = reader::select;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static uint8_t g_fb[gfx::NATIVE_STRIDE * gfx::NATIVE_H];

void setUp() { hal::host::reset_all(); }
void tearDown() {}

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

struct Fonts {
  Bytes data[3];
  std::vector<uint8_t> glyph[3];
  freeink::font::Arena arena[3];
  TtfFont ttf[3];
  FontChain chain;
  bool loaded = false;
  void load() {
    if (loaded) return;
    loaded = true;
    const char* serif[3] = {"assets/fonts/subset/NotoSerif-Regular.ttf", "assets/fonts/subset/NotoSerif-Bold.ttf",
                            "assets/fonts/subset/NotoSerif-Italic.ttf"};
    const uint8_t flags[3] = {StyleNone, StyleBold, StyleItalic};
    for (int i = 0; i < 3; i++) {
      TEST_ASSERT_TRUE_MESSAGE(read_file(serif[i], data[i]), "reader font missing");
      glyph[i].resize(128 * 1024);
      arena[i].init(glyph[i].data(), glyph[i].size());
      TEST_ASSERT_TRUE(ttf[i].init(data[i].data(), (uint32_t)data[i].size(), arena[i]));
      TEST_ASSERT_TRUE(chain.add(&ttf[i], flags[i]));
    }
  }
};
static Fonts g_fonts;

static const char* SENTENCES[] = {
    "The ship rode low in the water as the tide turned against her, and the crew went quiet.",
    "Nobody aboard had expected the harbour to be so empty at that hour of the morning.",
    "A thin rope of smoke rose from the chandler's chimney, the only sign of life on the quay.",
    "She had been built to carry timber, not secrets, but the cargo below said otherwise.",
};
static std::string chapter_text() {
  std::string s;
  for (int p = 0; p < 12; p++) {
    for (int k = 0; k < 3 + (p % 3); k++) s += std::string(SENTENCES[(p + k) % 4]) + ' ';
    s += "\n\n";
  }
  return s;
}

// Lays the plain-text chapter out and hands page 0 to a callback while its text is alive.
struct Grab : PageSink {
  sel::Selector* s;
  bool render = false;
  uint32_t char_start = 0;
  bool done = false;
  bool onPage(const Page& p) override {
    if (done) return false;
    done = true;
    char_start = p.charStart;
    TEST_ASSERT_TRUE(s->begin(p, g_fonts.chain, 3));
    if (render) {
      reader::Source rs;
      reader::Footer f;
      f.top.title = "The Long Swell";
      f.top.wifi_bars = 3;
      f.top.battery_pct = 80;
      f.top.hour = 10;
      f.top.minute = 42;
      f.page = 1;
      f.pages = 12;
      reader::render(g_fb, p, g_fonts.chain, rs, &f);
    }
    return false;
  }
};
static std::vector<uint8_t> g_scratch_mem(512 * 1024);
static std::string g_text;
static uint32_t layout_page0(sel::Selector& s, bool justify, bool render = false) {
  g_text = chapter_text();
  Bytes file(g_text.begin(), g_text.end());
  MemSource src(file);
  freeink::font::Arena scratch(g_scratch_mem.data(), g_scratch_mem.size());
  LayoutParams lp;
  reader::apply_geometry(lp);
  lp.baseSizePx = reader::TEXT_SIZES_PX[reader::DEFAULT_TEXT_SIZE];
  lp.font = &g_fonts.chain;
  lp.defaultAlign = justify ? TextAlign::Justify : TextAlign::Left;
  Grab g;
  g.s = &s;
  g.render = render;
  ChapterLayout::layoutPlainText(src, lp, scratch, g);
  TEST_ASSERT_TRUE(g.done);
  return g.char_start;
}

// A hand-built single-line page for text-trimming cases.
static void synthetic(sel::Selector& s, const char* text) {
  static PageTextRun run;
  run.text = text;
  run.len = (uint16_t)strlen(text);
  run.x = 24;
  run.baselineY = 100;
  run.sizePx = 19;
  run.styleFlags = 0;
  Page p{};
  p.runs = &run;
  p.runCount = 1;
  p.charStart = 10;
  TEST_ASSERT_TRUE(s.begin(p, g_fonts.chain, 0));
}

// ---------------------------------------------------------------- tests
void test_words_of_a_justified_page() {
  g_fonts.load();
  sel::Selector s;
  const uint32_t cs0 = layout_page0(s, true);
  TEST_ASSERT_TRUE(s.active());
  TEST_ASSERT_TRUE(s.count() > 100);
  TEST_ASSERT_EQUAL_STRING("The", s.word_text(0));
  TEST_ASSERT_EQUAL_STRING("ship", s.word_text(1));
  TEST_ASSERT_EQUAL_STRING("The", s.current_word());
  TEST_ASSERT_EQUAL_UINT32(cs0, s.word(0)->cs);
  int prev_line = 0;
  for (int i = 0; i < s.count(); i++) {
    const sel::Word* w = s.word(i);
    TEST_ASSERT_TRUE(w->w > 0 && w->h > 8);
    TEST_ASSERT_TRUE(w->x >= reader::MARGIN_X - 4 && w->x + w->w <= gfx::W - reader::MARGIN_X + 4);
    TEST_ASSERT_TRUE(w->y >= reader::BODY_TOP && w->y + w->h <= reader::BODY_BOTTOM + 8);
    TEST_ASSERT_TRUE(w->ce > w->cs);
    if (i > 0) {
      const sel::Word* p = s.word(i - 1);
      TEST_ASSERT_TRUE_MESSAGE(w->cs >= p->ce, "char ranges overlap");
      TEST_ASSERT_TRUE(w->line == p->line || w->line == p->line + 1);
      if (w->line == p->line) TEST_ASSERT_TRUE_MESSAGE(w->x >= p->x + p->w, "boxes overlap on a line");
      prev_line = w->line;
    }
  }
  TEST_ASSERT_TRUE(prev_line >= 15);
}

void test_char_ranges_address_the_chapter_text() {
  g_fonts.load();
  sel::Selector s;
  layout_page0(s, false);  // ragged: one run per line, spaces kept inside it
  // Inside the first paragraph the derived offsets are exact: the chapter text at [cs, ce) is the word.
  int checked = 0;
  for (int i = 0; i < s.count(); i++) {
    const sel::Word* w = s.word(i);
    if (w->cs >= g_text.find("\n\n")) break;  // paragraph breaks are the documented off-by-a-few case
    const std::string want = g_text.substr(w->cs, w->ce - w->cs);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(s.word_text(i), want.c_str(), "chapter text at the word's range");
    checked++;
  }
  TEST_ASSERT_TRUE(checked > 40);
}

void test_box_is_where_the_word_is_drawn() {
  g_fonts.load();
  sel::Selector s;
  layout_page0(s, true, true);
  static uint8_t before[sizeof g_fb];
  memcpy(before, g_fb, sizeof g_fb);
  // Pick a word in the middle of the page.
  const int idx = s.count() / 2;
  for (int i = 0; i < idx; i++) s.move(sel::Dir::Right);
  const sel::Word w = *s.word(idx);
  s.draw(g_fb);
  // Exactly the box (one pixel wider each side) is inverted, nothing else.
  int flipped = 0, flipped_outside = 0, ink_in_box = 0;
  for (int y = 0; y < gfx::H; y++)
    for (int x = 0; x < gfx::W; x++) {
      int nx, ny;
      gfx::to_native(x, y, board::UI_ORIENTATION, &nx, &ny);
      const uint8_t m = (uint8_t)(0x80u >> (nx & 7));
      const bool a = before[ny * gfx::NATIVE_STRIDE + (nx >> 3)] & m, b = g_fb[ny * gfx::NATIVE_STRIDE + (nx >> 3)] & m;
      const bool inside = x >= w.x - 1 && x < w.x + w.w + 1 && y >= w.y && y < w.y + w.h;
      if (a != b) {
        flipped++;
        if (!inside) flipped_outside++;
      }
      if (inside && !a) ink_in_box++;
    }
  TEST_ASSERT_EQUAL(0, flipped_outside);
  TEST_ASSERT_EQUAL((w.w + 2) * w.h, flipped);
  TEST_ASSERT_TRUE_MESSAGE(ink_in_box > 20, "the word's glyphs are inside the box");
  // 1-bit: the frame holds only 0/1 pixels by construction; a second draw undoes the first (XOR).
  s.draw(g_fb);
  TEST_ASSERT_EQUAL_INT(0, memcmp(before, g_fb, sizeof g_fb));
}

void test_word_and_line_navigation() {
  g_fonts.load();
  sel::Selector s;
  layout_page0(s, true);
  TEST_ASSERT_FALSE(s.move(sel::Dir::Left));  // first word
  TEST_ASSERT_FALSE(s.move(sel::Dir::Up));    // first line
  TEST_ASSERT_TRUE(s.move(sel::Dir::Right));
  TEST_ASSERT_EQUAL(1, s.cursor());
  TEST_ASSERT_EQUAL_STRING("ship", s.current_word());
  TEST_ASSERT_TRUE(s.move(sel::Dir::Left));
  TEST_ASSERT_EQUAL(0, s.cursor());
  // Move to the end of the first line, then Down: the nearest word on line 1 by x.
  while (s.word(s.cursor() + 1) && s.word(s.cursor() + 1)->line == 0) s.move(sel::Dir::Right);
  const sel::Word last = *s.word(s.cursor());
  TEST_ASSERT_TRUE(s.move(sel::Dir::Down));
  const sel::Word below = *s.word(s.cursor());
  TEST_ASSERT_EQUAL(1, below.line);
  int best = INT_MAX;
  for (int i = 0; i < s.count(); i++)
    if (s.word(i)->line == 1) {
      const int dx = abs(2 * s.word(i)->x + s.word(i)->w - (2 * last.x + last.w));
      if (dx < best) best = dx;
    }
  TEST_ASSERT_EQUAL(best, abs(2 * below.x + below.w - (2 * last.x + last.w)));
  TEST_ASSERT_TRUE(s.move(sel::Dir::Up));
  TEST_ASSERT_EQUAL(0, s.word(s.cursor())->line);
  // To the very end: Right stops, Down stops.
  while (s.move(sel::Dir::Right)) {
  }
  TEST_ASSERT_EQUAL(s.count() - 1, s.cursor());
  TEST_ASSERT_FALSE(s.move(sel::Dir::Down));
}

void test_ok_selects_one_word() {
  g_fonts.load();
  sel::Selector s;
  const uint32_t cs0 = layout_page0(s, false);
  s.key(Key::Right, false);
  s.key(Key::Right, false);
  TEST_ASSERT_EQUAL((int)sel::Event::Selected, (int)s.key(Key::Ok, false));
  const sel::Range r = s.range();
  TEST_ASSERT_TRUE(r.valid);
  TEST_ASSERT_EQUAL(3, r.spine);
  TEST_ASSERT_EQUAL_STRING("rode", r.text);
  TEST_ASSERT_EQUAL_UINT32(cs0 + 9, r.char_start);  // "The ship " is 9 characters
  TEST_ASSERT_EQUAL_UINT32(cs0 + 13, r.char_end);
  TEST_ASSERT_FALSE(s.extending());
}

void test_hold_ok_extends_a_range_across_lines() {
  g_fonts.load();
  sel::Selector s;
  layout_page0(s, true);
  for (int i = 0; i < 3; i++) s.key(Key::Right, false);
  TEST_ASSERT_EQUAL((int)sel::Event::ExtendStart, (int)s.key(Key::Ok, true));
  TEST_ASSERT_TRUE(s.extending());
  TEST_ASSERT_EQUAL((int)sel::Event::Moved, (int)s.key(Key::Right, false));
  TEST_ASSERT_EQUAL((int)sel::Event::Moved, (int)s.key(Key::Right, false));
  sel::Range r = s.range();
  TEST_ASSERT_EQUAL_STRING("low in the", r.text);
  TEST_ASSERT_EQUAL((int)sel::Event::Moved, (int)s.key(Key::Next, false));  // a line down: the range spans two lines
  r = s.range();
  TEST_ASSERT_TRUE(strlen(r.text) > 30);
  TEST_ASSERT_TRUE(strncmp(r.text, "low in the", 10) == 0);
  TEST_ASSERT_TRUE(r.char_end > r.char_start + 30);
  const sel::Range spanning = r;
  TEST_ASSERT_EQUAL((int)sel::Event::RangeDone, (int)s.key(Key::Ok, false));
  r = s.range();
  TEST_ASSERT_EQUAL_STRING(spanning.text, r.text);  // the range survives the confirmation
  TEST_ASSERT_EQUAL_UINT32(spanning.char_start, r.char_start);
  TEST_ASSERT_EQUAL_UINT32(spanning.char_end, r.char_end);
  // Moving afterwards collapses to the cursor word.
  s.key(Key::Right, false);
  r = s.range();
  TEST_ASSERT_TRUE(strchr(r.text, ' ') == nullptr);
}

void test_extending_backwards_and_cancel() {
  g_fonts.load();
  sel::Selector s;
  layout_page0(s, true);
  for (int i = 0; i < 4; i++) s.key(Key::Right, false);
  s.key(Key::Ok, true);
  s.key(Key::Left, false);
  s.key(Key::Left, false);
  const sel::Range r = s.range();  // cursor before the anchor: the range still reads in text order
  TEST_ASSERT_EQUAL_STRING("rode low in", r.text);
  TEST_ASSERT_TRUE(r.char_start < r.char_end);
  TEST_ASSERT_EQUAL((int)sel::Event::Cancelled, (int)s.key(Key::Back, false));
  TEST_ASSERT_FALSE(s.extending());
  TEST_ASSERT_EQUAL_STRING("rode", s.range().text);  // collapsed to the cursor word (index 2)
  TEST_ASSERT_EQUAL((int)sel::Event::None, (int)s.key(Key::Back, false));  // plain Back is the caller's
  TEST_ASSERT_EQUAL((int)sel::Event::None, (int)s.key(Key::Power, false));
}

void test_range_text_is_capped() {
  g_fonts.load();
  sel::Selector s;
  layout_page0(s, true);
  s.key(Key::Ok, true);
  while (s.move(sel::Dir::Right)) {
  }
  const sel::Range r = s.range();
  TEST_ASSERT_EQUAL(sel::RANGE_TEXT_MAX - 1, (int)strlen(r.text));
  TEST_ASSERT_EQUAL_UINT32(s.word(s.count() - 1)->ce, r.char_end);  // offsets still cover the whole range
}

void test_current_word_trims_punctuation() {
  g_fonts.load();
  sel::Selector s;
  synthetic(s, "\"Hello,\" (Wait...) chandler's end.");
  TEST_ASSERT_EQUAL_STRING("Hello", s.current_word());
  s.move(sel::Dir::Right);
  TEST_ASSERT_EQUAL_STRING("Wait", s.current_word());
  TEST_ASSERT_EQUAL_STRING("(Wait...)", s.word_text(1));  // the raw text keeps it
  s.move(sel::Dir::Right);
  TEST_ASSERT_EQUAL_STRING("chandler's", s.current_word());
  s.move(sel::Dir::Right);
  TEST_ASSERT_EQUAL_STRING("end", s.current_word());
  synthetic(s, "\xE2\x80\x9Cquiet,\xE2\x80\x9D \xE2\x80\x94 ...");
  TEST_ASSERT_EQUAL_STRING("quiet", s.current_word());
  s.move(sel::Dir::Right);
  TEST_ASSERT_EQUAL_STRING("", s.current_word());  // a dash alone: nothing to look up
  // char range of the first word: starts at the page's charStart (10), counts codepoints not bytes
  synthetic(s, "\xC3\xA9t\xC3\xA9 x");
  TEST_ASSERT_EQUAL_UINT32(10, s.word(0)->cs);
  TEST_ASSERT_EQUAL_UINT32(13, s.word(0)->ce);
  TEST_ASSERT_EQUAL_UINT32(14, s.word(1)->cs);
}

void test_empty_page_and_memory() {
  g_fonts.load();
  const uint32_t before = hal::power::psram_free();
  {
    sel::Selector s;
    Page p{};
    TEST_ASSERT_FALSE(s.begin(p, g_fonts.chain, 0));
    TEST_ASSERT_FALSE(s.active());
    TEST_ASSERT_EQUAL((int)sel::Event::None, (int)s.key(Key::Ok, false));
    TEST_ASSERT_FALSE(s.move(sel::Dir::Right));
    TEST_ASSERT_FALSE(s.range().valid);
    TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
    layout_page0(s, true);
    TEST_ASSERT_TRUE(hal::power::psram_free() < before);
    s.end();
    TEST_ASSERT_FALSE(s.active());
    TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
    layout_page0(s, true);
  }  // destructor frees too
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
  hal::host::power_set_psram_total(1024);  // no memory: begin fails cleanly
  sel::Selector s2;
  Page p{};
  static PageTextRun run;
  run.text = "a b";
  run.len = 3;
  p.runs = &run;
  p.runCount = 1;
  TEST_ASSERT_FALSE(s2.begin(p, g_fonts.chain, 0));
}

void test_cursor_golden() {
  g_fonts.load();
  sel::Selector s;
  layout_page0(s, true, true);
  for (int i = 0; i < 37; i++) s.key(Key::Right, false);
  s.draw(g_fb);
  check_golden("select_cursor");
}

void test_range_golden() {
  g_fonts.load();
  sel::Selector s;
  layout_page0(s, true, true);
  for (int i = 0; i < 26; i++) s.key(Key::Right, false);
  s.key(Key::Ok, true);
  for (int i = 0; i < 6; i++) s.key(Key::Right, false);
  s.key(Key::Next, false);
  s.draw(g_fb);
  check_golden("select_range");
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_words_of_a_justified_page);
  RUN_TEST(test_char_ranges_address_the_chapter_text);
  RUN_TEST(test_box_is_where_the_word_is_drawn);
  RUN_TEST(test_word_and_line_navigation);
  RUN_TEST(test_ok_selects_one_word);
  RUN_TEST(test_hold_ok_extends_a_range_across_lines);
  RUN_TEST(test_extending_backwards_and_cancel);
  RUN_TEST(test_range_text_is_capped);
  RUN_TEST(test_current_word_trims_punctuation);
  RUN_TEST(test_empty_page_and_memory);
  RUN_TEST(test_cursor_golden);
  RUN_TEST(test_range_golden);
  return UNITY_END();
}
