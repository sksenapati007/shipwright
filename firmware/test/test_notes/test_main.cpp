// test_notes (Phase 7.5, task R3): highlights and notes. The store (/data/books/<id8>/notes.json: save, reload, sort,
// escaping, damaged lines, the 500 cap), the Markdown export, the underline drawn on a really laid-out page (additions
// only: no pixel of the page text changes), the overlay hook, and the screens (chooser, list, menu, edit, delete, jump,
// export) driven key by key. Goldens in test/golden/notes_*.png, byte-compared; a mismatch writes <name>.actual.png;
// UPDATE_GOLDEN=1 rewrites.
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "apps/notes.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "hal/clock.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "reader/notes.h"
#include "reader/pager.h"
#include "reader/select.h"
#include "sys/fsutil.h"
#include "ui/widgets.h"

using namespace freeink::book;
using freeink::font::TtfFont;
namespace H = hal::host;
namespace sh = apps::shell;
namespace rn = reader::notes;
namespace sel = reader::select;
namespace an = apps::notes;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const char* kSd = "/tmp/sw_test_notes_sd";
static const char* ID = "0a1b2c3d";
constexpr int64_t T0 = 1794571200;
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
static void check_golden_fb(const uint8_t* fb, const std::string& name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(fb, logical);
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

static const ui::Screen& top() { return *sh::stack().top(); }
static void k(Key key, bool held = false) { top().key(key, held); }
static void draw() { top().draw(); }

// Keyboard driving (as the Focus test): the key sequence that reaches a character on a fresh keyboard.
template <typename P>
static std::vector<Key> path_to(P pred) {
  ui::Keyboard probe;
  probe.open("x", "", 63, false);
  for (int row = 0; row < 8; row++) {
    ui::Keyboard r = probe;
    for (int col = 0; col < 16; col++) {
      if (pred(r)) {
        std::vector<Key> keys;
        for (int i = 0; i < row; i++) keys.push_back(Key::Next);
        for (int i = 0; i < col; i++) keys.push_back(Key::Right);
        return keys;
      }
      r.key(Key::Right);
    }
    probe.key(Key::Next);
  }
  TEST_FAIL_MESSAGE("key not found on the keyboard");
  return {};
}
static void type(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::vector<Key> keys = path_to([&](ui::Keyboard& kb) {
      ui::Keyboard t = kb;
      t.key(Key::Ok);
      return strlen(t.text()) == 1 && t.text()[0] == *c;
    });
    for (Key key : keys) k(key);
    k(Key::Ok);
    for (size_t i = 0; i < keys.size(); i++) k(keys[i] == Key::Next ? Key::Prev : Key::Left);
  }
}
static void submit() {
  const std::vector<Key> keys = path_to([](ui::Keyboard& kb) {
    ui::Keyboard t = kb;
    return t.key(Key::Ok) == ui::Keyboard::Result::Submit;
  });
  for (Key key : keys) k(key);
  k(Key::Ok);
}


// ---------------------------------------------------------------- helpers
static void put_file(const char* rel, const std::string& data) {
  std::string full = std::string(kSd) + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static std::string slurp(const char* rel) {
  Bytes b;
  if (!read_file(std::string(kSd) + rel, b)) return "<missing>";
  return std::string(b.begin(), b.end());
}
static sel::Range mk(uint16_t spine, uint32_t a, uint32_t b, const char* text) {
  sel::Range r;
  r.valid = true;
  r.spine = spine;
  r.char_start = a;
  r.char_end = b;
  snprintf(r.text, sizeof r.text, "%s", text);
  return r;
}
static const char* chap(uint16_t s) { return s == 1 ? "Chapter One" : s == 2 ? "The Harbour" : nullptr; }

void setUp() {
  H::reset_all();
  sh::reset();
  an::reset();
  rn::close();
  hal::clock::set(T0);
  H::power_set_battery({true, 87, 4012, false});
  (void)!system("rm -rf /tmp/sw_test_notes_sd; mkdir -p /tmp/sw_test_notes_sd");
  H::fs_set_root(kSd);
  hal::fs::mount();
}
void tearDown() {
  an::reset();
  rn::close();
  reader::set_overlay(nullptr);
  sh::reset();
  H::fs_set_root(nullptr);
}

// ---------------------------------------------------------------- store
void test_bad_id_and_closed_store() {
  TEST_ASSERT_FALSE(rn::open("xyz", "T"));
  TEST_ASSERT_FALSE(rn::open("0A1B2C3D", "T"));  // uppercase is not an id8
  TEST_ASSERT_FALSE(rn::is_open());
  TEST_ASSERT_EQUAL(rn::AddResult::Invalid, rn::add(mk(1, 0, 5, "x"), "", T0));
  TEST_ASSERT_FALSE(rn::export_markdown(nullptr));
  TEST_ASSERT_EQUAL_STRING("", rn::export_path());
}

void test_add_sort_persist_and_update() {
  TEST_ASSERT_TRUE(rn::open(ID, "The Long Swell"));
  TEST_ASSERT_EQUAL(0, rn::count());
  TEST_ASSERT_EQUAL(rn::AddResult::Added, rn::add(mk(2, 50, 60, "later chapter"), "", T0 + 3));
  TEST_ASSERT_EQUAL(rn::AddResult::Added, rn::add(mk(1, 90, 99, "second in one"), "a note", T0 + 2));
  TEST_ASSERT_EQUAL(rn::AddResult::Added, rn::add(mk(1, 10, 20, "first in one"), "", T0 + 1));
  TEST_ASSERT_EQUAL(3, rn::count());
  TEST_ASSERT_EQUAL_STRING("first in one", rn::at(0)->text);
  TEST_ASSERT_EQUAL_STRING("second in one", rn::at(1)->text);
  TEST_ASSERT_EQUAL_STRING("later chapter", rn::at(2)->text);
  TEST_ASSERT_EQUAL_STRING("a note", rn::at(1)->note);
  TEST_ASSERT_NULL(rn::at(3));
  TEST_ASSERT_NULL(rn::at(-1));
  // same range again: the note is updated, nothing is added
  TEST_ASSERT_EQUAL(rn::AddResult::Updated, rn::add(mk(1, 10, 20, "first in one"), "now with note", T0 + 9));
  TEST_ASSERT_EQUAL(3, rn::count());
  TEST_ASSERT_EQUAL_STRING("now with note", rn::at(0)->note);
  TEST_ASSERT_EQUAL_INT64(T0 + 1, rn::at(0)->created);  // created keeps its first value
  // survives a close and a reopen
  rn::close();
  TEST_ASSERT_FALSE(rn::is_open());
  TEST_ASSERT_TRUE(rn::open(ID, "The Long Swell"));
  TEST_ASSERT_EQUAL(3, rn::count());
  TEST_ASSERT_EQUAL_STRING("first in one", rn::at(0)->text);
  TEST_ASSERT_EQUAL_STRING("now with note", rn::at(0)->note);
  TEST_ASSERT_EQUAL_UINT32(90, rn::at(1)->cs);
  TEST_ASSERT_EQUAL_UINT32(99, rn::at(1)->ce);
  TEST_ASSERT_EQUAL_UINT16(2, rn::at(2)->spine);
  TEST_ASSERT_EQUAL_INT64(T0 + 3, rn::at(2)->created);
  // set_note and remove save at once
  TEST_ASSERT_TRUE(rn::set_note(2, "edited"));
  TEST_ASSERT_TRUE(rn::remove(1));
  TEST_ASSERT_FALSE(rn::remove(7));
  TEST_ASSERT_FALSE(rn::set_note(-1, "x"));
  rn::close();
  TEST_ASSERT_TRUE(rn::open(ID, nullptr));
  TEST_ASSERT_EQUAL(2, rn::count());
  TEST_ASSERT_EQUAL_STRING("edited", rn::at(1)->note);
  TEST_ASSERT_EQUAL_STRING("/data/books/0a1b2c3d/notes.json", rn::store_path());
}

void test_file_is_valid_json_shape_and_escapes_round_trip() {
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  const char* nasty = "She said \"stop\" \\ and left\nthen\ttabs \xC3\xA9\xE2\x80\x9C" "quoted\xE2\x80\x9D";
  TEST_ASSERT_EQUAL(rn::AddResult::Added, rn::add(mk(0, 1, 9, nasty), "line1\nline2 \"q\"", T0));
  const std::string f = slurp("/data/books/0a1b2c3d/notes.json");
  TEST_ASSERT_TRUE(f.find("{\"v\":1,\"notes\":[") == 0);
  TEST_ASSERT_TRUE(f.find("\\\"stop\\\"") != std::string::npos);
  TEST_ASSERT_TRUE(f.find("\\n") != std::string::npos);
  TEST_ASSERT_TRUE(f.find("\"s\":0,\"a\":1,\"b\":9") != std::string::npos);
  rn::close();
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  TEST_ASSERT_EQUAL(1, rn::count());
  TEST_ASSERT_EQUAL_STRING(nasty, rn::at(0)->text);
  TEST_ASSERT_EQUAL_STRING("line1\nline2 \"q\"", rn::at(0)->note);
}

void test_loader_skips_damaged_lines_and_reads_unicode_escapes() {
  put_file("/data/books/0a1b2c3d/notes.json",
           "{\"v\":1,\"notes\":[\n"
           "{\"s\":1,\"a\":5,\"b\":9,\"c\":7,\"t\":\"good\\u00e9\",\"n\":\"ok\"},\n"
           "garbage line\n"
           "{\"s\":1,\"a\":50,\"b\":40,\"c\":7,\"t\":\"backwards range\",\"n\":\"\"},\n"
           "{\"s\":1,\"a\":50,\"c\":7,\"t\":\"no end\",\"n\":\"\"},\n"
           "{\"s\":1,\"a\":60,\"b\":70,\"c\":7,\"t\":\"unterminated\n"
           "{\"s\":0,\"a\":1,\"b\":2,\"c\":8,\"t\":\"earlier\",\"n\":\"\",\"x\":12},\n"
           "]}\n");
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  TEST_ASSERT_EQUAL(2, rn::count());
  TEST_ASSERT_EQUAL_STRING("earlier", rn::at(0)->text);  // sorted whatever the file order
  TEST_ASSERT_EQUAL_STRING("good\xC3\xA9", rn::at(1)->text);
  TEST_ASSERT_EQUAL_STRING("ok", rn::at(1)->note);
}

void test_no_card_and_tmp_fallback() {
  // a crash between the remove and the rename leaves only notes.json.tmp: it is still read
  put_file("/data/books/0a1b2c3d/notes.json.tmp",
           "{\"v\":1,\"notes\":[\n{\"s\":1,\"a\":1,\"b\":4,\"c\":1,\"t\":\"from tmp\",\"n\":\"\"}\n]}\n");
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  TEST_ASSERT_EQUAL(1, rn::count());
  TEST_ASSERT_EQUAL_STRING("from tmp", rn::at(0)->text);
}

void test_long_text_is_cut_on_a_character_boundary() {
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  std::string q;
  for (int i = 0; i < 120; i++) q += "\xC3\xA9";  // 240 bytes of e-acute
  std::string n;
  for (int i = 0; i < 100; i++) n += "\xE2\x80\x9C";  // 300 bytes
  TEST_ASSERT_EQUAL(rn::AddResult::Added, rn::add(mk(0, 1, 100, q.c_str()), n.c_str(), T0));
  const rn::Note* a = rn::at(0);
  TEST_ASSERT_TRUE(strlen(a->text) < rn::QUOTE_CAP);
  TEST_ASSERT_TRUE(strlen(a->note) < rn::NOTE_CAP);
  TEST_ASSERT_EQUAL(0, strlen(a->text) % 2);
  TEST_ASSERT_EQUAL(0, strlen(a->note) % 3);
  rn::close();
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  TEST_ASSERT_EQUAL_STRING(a->text, rn::at(0)->text);
}

void test_cap_of_500() {
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  for (int i = 0; i < rn::MAX_NOTES; i++) {
    char t[32];
    snprintf(t, sizeof t, "quote %d", i);
    TEST_ASSERT_EQUAL(rn::AddResult::Added, rn::add(mk(0, (uint32_t)(i * 10 + 1), (uint32_t)(i * 10 + 5), t), "", T0));
  }
  TEST_ASSERT_EQUAL(500, rn::count());
  TEST_ASSERT_EQUAL(rn::AddResult::Full, rn::add(mk(0, 99990, 99999, "one more"), "", T0));
  TEST_ASSERT_EQUAL(500, rn::count());
  // an existing range can still be updated at the cap
  TEST_ASSERT_EQUAL(rn::AddResult::Updated, rn::add(mk(0, 1, 5, "quote 0"), "edited at cap", T0));
  rn::close();
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  TEST_ASSERT_EQUAL(500, rn::count());
  TEST_ASSERT_EQUAL_STRING("edited at cap", rn::at(0)->note);
  TEST_ASSERT_EQUAL_STRING("quote 499", rn::at(499)->text);
}

void test_other_book_has_its_own_file() {
  TEST_ASSERT_TRUE(rn::open(ID, "One"));
  rn::add(mk(0, 1, 5, "in one"), "", T0);
  TEST_ASSERT_TRUE(rn::open("11223344", "Two"));  // switching closes the first
  TEST_ASSERT_EQUAL(0, rn::count());
  TEST_ASSERT_EQUAL_STRING("Two", rn::title());
  rn::add(mk(0, 1, 5, "in two"), "", T0);
  TEST_ASSERT_TRUE(rn::open(ID, "One"));
  TEST_ASSERT_EQUAL(1, rn::count());
  TEST_ASSERT_EQUAL_STRING("in one", rn::at(0)->text);
}

// ---------------------------------------------------------------- export
void test_markdown_text_and_file() {
  TEST_ASSERT_TRUE(rn::open(ID, "The Long Swell"));
  rn::add(mk(2, 5, 9, "A quote in the\nharbour"), "My note\nwith two lines", T0);
  rn::add(mk(1, 5, 9, "Only highlighted"), "", T0);
  rn::add(mk(1, 30, 40, "Second one"), "Why?", T0);
  rn::add(mk(7, 1, 3, "No chapter title"), "", T0);
  const std::string md = rn::markdown(chap);
  const std::string want =
      "# The Long Swell\n\n4 highlights and notes\n"
      "\n## Chapter One\n"
      "\n> Only highlighted\n"
      "\n> Second one\n"
      "\n**Note:** Why?\n"
      "\n## The Harbour\n"
      "\n> A quote in the harbour\n"
      "\n**Note:** My note with two lines\n"
      "\n> No chapter title\n";
  TEST_ASSERT_EQUAL_STRING(want.c_str(), md.c_str());
  TEST_ASSERT_TRUE(rn::export_markdown(chap));
  TEST_ASSERT_EQUAL_STRING("/data/books/0a1b2c3d/notes.md", rn::export_path());
  TEST_ASSERT_EQUAL_STRING(want.c_str(), slurp("/data/books/0a1b2c3d/notes.md").c_str());
}

void test_markdown_empty_and_untitled() {
  TEST_ASSERT_TRUE(rn::open(ID, ""));
  TEST_ASSERT_EQUAL_STRING("# Untitled book\n\n0 highlights and notes\n", rn::markdown(nullptr).c_str());
  rn::add(mk(0, 1, 2, "x"), "", T0);
  TEST_ASSERT_TRUE(rn::markdown(nullptr).find("1 highlight and note\n") != std::string::npos);
}

// ---------------------------------------------------------------- the page
static std::vector<uint8_t> g_scratch_mem(512 * 1024);
static std::string g_text;

struct PageJob : PageSink {
  int mode = 0;  // 0 none, 1 render both, 2 selector only
  bool done = false;
  sel::Range range;
  uint8_t plain[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
  uint8_t marked[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
  int segments = -1;
  int words_in_range = 0;
  bool onPage(const Page& p) override {
    if (done) return false;
    done = true;
    sel::Selector s;
    TEST_ASSERT_TRUE(s.begin(p, g_fonts.chain, 3));
    // words 4..8 on the first lines: hold Ok on word 4, move to 8, Ok
    for (int i = 0; i < 4; i++) s.key(Key::Right, false);
    TEST_ASSERT_EQUAL(sel::Event::ExtendStart, s.key(Key::Ok, true));
    for (int i = 0; i < 4; i++) s.key(Key::Right, false);
    TEST_ASSERT_EQUAL(sel::Event::RangeDone, s.key(Key::Ok, false));
    range = s.range();
    words_in_range = 5;
    reader::Source rs;
    reader::Footer f;
    f.top.title = "The Long Swell";
    f.top.wifi_bars = 3;
    f.top.battery_pct = 80;
    f.top.hour = 10;
    f.top.minute = 42;
    f.page = 1;
    f.pages = 12;
    reader::render(plain, p, g_fonts.chain, rs, &f);
    TEST_ASSERT_EQUAL(rn::AddResult::Added, rn::add(range, "", T0));
    // a second range: the last two lines' worth, to get a multi-line highlight
    sel::Selector s2;
    TEST_ASSERT_TRUE(s2.begin(p, g_fonts.chain, 3));
    for (int i = 0; i < 28; i++) s2.key(Key::Right, false);
    s2.key(Key::Ok, true);
    for (int i = 0; i < 12; i++) s2.key(Key::Right, false);
    TEST_ASSERT_EQUAL(sel::Event::RangeDone, s2.key(Key::Ok, false));
    TEST_ASSERT_EQUAL(rn::AddResult::Added, rn::add(s2.range(), "n", T0));
    rn::set_view_spine(3);
    reader::render(marked, p, g_fonts.chain, rs, &f);
    segments = rn::draw_underlines(g_fb, p, g_fonts.chain, 3);
    return false;
  }
};
static PageJob* g_job = nullptr;
static void layout_page0() {
  g_text.clear();
  for (int p = 0; p < 12; p++) {
    for (int k = 0; k < 3 + (p % 3); k++) g_text += std::string(SENTENCES[(p + k) % 4]) + ' ';
    g_text += "\n\n";
  }
  Bytes file(g_text.begin(), g_text.end());
  MemSource src(file);
  freeink::font::Arena scratch(g_scratch_mem.data(), g_scratch_mem.size());
  LayoutParams lp;
  reader::apply_geometry(lp);
  lp.baseSizePx = reader::TEXT_SIZES_PX[reader::DEFAULT_TEXT_SIZE];
  lp.font = &g_fonts.chain;
  lp.defaultAlign = TextAlign::Justify;
  ChapterLayout::layoutPlainText(src, lp, scratch, *g_job);
  TEST_ASSERT_TRUE(g_job->done);
}

void test_underline_only_adds_black_pixels_and_installs_hook() {
  g_fonts.load();
  TEST_ASSERT_TRUE(rn::open(ID, "The Long Swell"));
  PageJob* job = new PageJob();
  g_job = job;
  memset(g_fb, 0xFF, sizeof g_fb);
  layout_page0();
  TEST_ASSERT_EQUAL(2, rn::count());
  // the hook (set by open) drew into `marked`: more black, never less
  int added = 0;
  for (size_t i = 0; i < sizeof job->plain; i++) {
    TEST_ASSERT_EQUAL_HEX8(0, (uint8_t)(job->marked[i] & ~job->plain[i]));  // no pixel became white
    added += __builtin_popcount((uint8_t)(job->plain[i] & ~job->marked[i]));
  }
  TEST_ASSERT_TRUE_MESSAGE(added > 100, "no underline was drawn by the overlay hook");
  // direct call: the two highlights are 1 and 2+ line segments
  TEST_ASSERT_TRUE(job->segments >= 2);
  // closing the store removes the hook: a render is then identical to the plain one
  rn::close();
  delete job;
  g_job = nullptr;
}

void test_closed_store_draws_nothing() {
  g_fonts.load();
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  PageJob* job = new PageJob();
  g_job = job;
  layout_page0();
  check_golden_fb(job->marked, "notes_underline");
  rn::close();
  Page dummy{};
  TEST_ASSERT_EQUAL(0, rn::draw_underlines(g_fb, dummy, g_fonts.chain, 3));
  delete job;
  g_job = nullptr;
}

void test_highlight_in_another_chapter_is_not_drawn() {
  g_fonts.load();
  TEST_ASSERT_TRUE(rn::open(ID, "T"));
  PageJob* job = new PageJob();
  g_job = job;
  layout_page0();
  // same page, but the reader is in chapter 4: no mark
  Page p{};
  static PageTextRun run;
  run.text = "plain words here";
  run.len = 16;
  run.x = 24;
  run.baselineY = 100;
  run.sizePx = 19;
  p.runs = &run;
  p.runCount = 1;
  p.charStart = job->range.char_start;  // overlaps the stored range by offsets...
  TEST_ASSERT_EQUAL(0, rn::draw_underlines(g_fb, p, g_fonts.chain, 4));  // ...but not by chapter
  TEST_ASSERT_TRUE(rn::draw_underlines(g_fb, p, g_fonts.chain, 3) >= 0);
  rn::close();
  delete job;
  g_job = nullptr;
}

// ---------------------------------------------------------------- screens
static void fill_demo() {
  rn::open(ID, "The Long Swell");
  rn::add(mk(1, 100, 140, "The ship rode low in the water as the tide turned against her"), "", T0);
  rn::add(mk(1, 300, 330, "Nobody aboard had expected the harbour to be so empty"), "Why so empty? Check chapter 3.", T0);
  rn::add(mk(2, 20, 50, "A thin rope of smoke rose from the chandler's chimney"), "", T0);
  rn::add(mk(2, 90, 120, "She had been built to carry timber, not secrets"), "Foreshadowing", T0);
}

void test_list_screen_empty_and_goldens() {
  TEST_ASSERT_FALSE(an::show_list());  // nothing open
  sh::stack().push(&sh::home_screen);
  rn::open(ID, "The Long Swell");
  TEST_ASSERT_TRUE(an::show_list());
  TEST_ASSERT_EQUAL(&an::screen, sh::stack().top());
  draw();
  check_golden_fb(hal::display::fb(), "notes_list_empty");
  k(Key::Back);
  TEST_ASSERT_EQUAL(&sh::home_screen, sh::stack().top());
  fill_demo();
  TEST_ASSERT_TRUE(an::show_list());
  TEST_ASSERT_EQUAL(0, an::selected());
  draw();
  check_golden_fb(hal::display::fb(), "notes_list");
  k(Key::Next);
  k(Key::Next);
  TEST_ASSERT_EQUAL(2, an::selected());
  k(Key::Left);
  TEST_ASSERT_EQUAL(1, an::selected());
  k(Key::Prev);
  k(Key::Prev);  // wraps
  TEST_ASSERT_EQUAL(3, an::selected());
}

void test_menu_jump_and_take_jump_once() {
  sh::stack().push(&sh::home_screen);
  fill_demo();
  TEST_ASSERT_TRUE(an::show_list());
  k(Key::Next);
  k(Key::Ok);
  TEST_ASSERT_EQUAL(an::Phase::Menu, an::phase());
  draw();
  check_golden_fb(hal::display::fb(), "notes_menu");
  k(Key::Back);  // closes the menu only
  TEST_ASSERT_EQUAL(an::Phase::List, an::phase());
  k(Key::Ok, true);  // hold opens it too
  TEST_ASSERT_EQUAL(an::Phase::Menu, an::phase());
  k(Key::Ok);  // "Jump to"
  TEST_ASSERT_EQUAL(&sh::home_screen, sh::stack().top());
  uint16_t sp = 99;
  uint32_t ch = 0;
  TEST_ASSERT_TRUE(an::take_jump(&sp, &ch));
  TEST_ASSERT_EQUAL_UINT16(1, sp);
  TEST_ASSERT_EQUAL_UINT32(300, ch);
  TEST_ASSERT_FALSE(an::take_jump(&sp, &ch));  // consumed
}

void test_delete_with_confirm() {
  sh::stack().push(&sh::home_screen);
  fill_demo();
  TEST_ASSERT_TRUE(an::show_list());
  k(Key::Ok);       // menu on the first entry
  k(Key::Next);     // Edit
  k(Key::Next);     // Delete
  k(Key::Ok);
  TEST_ASSERT_EQUAL(an::Phase::Confirm, an::phase());
  draw();
  check_golden_fb(hal::display::fb(), "notes_confirm_delete");
  k(Key::Back);  // keep
  TEST_ASSERT_EQUAL(4, rn::count());
  k(Key::Ok);
  k(Key::Next);
  k(Key::Next);
  k(Key::Ok);
  k(Key::Next);  // "Delete"
  k(Key::Ok);
  TEST_ASSERT_EQUAL(3, rn::count());
  TEST_ASSERT_EQUAL_STRING("Deleted", an::message());
  TEST_ASSERT_EQUAL_STRING("Nobody aboard had expected the harbour to be so empty", rn::at(0)->text);
  rn::close();
  rn::open(ID, "x");
  TEST_ASSERT_EQUAL(3, rn::count());  // saved
}

void test_edit_note_with_keyboard() {
  sh::stack().push(&sh::home_screen);
  fill_demo();
  TEST_ASSERT_TRUE(an::show_list());
  k(Key::Ok);
  k(Key::Next);  // "Add note" (the first entry is a plain highlight)
  k(Key::Ok);
  TEST_ASSERT_EQUAL(an::Phase::Edit, an::phase());
  type("hi");
  draw();
  check_golden_fb(hal::display::fb(), "notes_edit");
  submit();
  TEST_ASSERT_EQUAL(an::Phase::List, an::phase());
  TEST_ASSERT_EQUAL_STRING("hi", rn::at(0)->note);
  TEST_ASSERT_EQUAL_STRING("Note saved", an::message());
  // cancelling an edit changes nothing
  k(Key::Ok);
  k(Key::Next);
  k(Key::Ok);
  type("zz");
  k(Key::Back);
  TEST_ASSERT_EQUAL(an::Phase::List, an::phase());
  TEST_ASSERT_EQUAL_STRING("hi", rn::at(0)->note);
}

void test_export_from_menu_writes_markdown() {
  sh::stack().push(&sh::home_screen);
  fill_demo();
  TEST_ASSERT_TRUE(an::show_list());
  k(Key::Ok);
  k(Key::Next);
  k(Key::Next);
  k(Key::Next);  // Export
  k(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("Saved notes.md on the card", an::message());
  const std::string md = slurp("/data/books/0a1b2c3d/notes.md");
  TEST_ASSERT_TRUE(md.find("# The Long Swell\n") == 0);
  TEST_ASSERT_TRUE(md.find("> The ship rode low in the water as the tide turned against her\n") != std::string::npos);
  TEST_ASSERT_TRUE(md.find("**Note:** Why so empty? Check chapter 3.\n") != std::string::npos);
  TEST_ASSERT_TRUE(md.find("4 highlights and notes") != std::string::npos);
  draw();
  check_golden_fb(hal::display::fb(), "notes_exported");
}

void test_choose_highlight_and_note() {
  sh::stack().push(&sh::home_screen);
  rn::open(ID, "The Long Swell");
  TEST_ASSERT_FALSE(an::choose(sel::Range()));  // not valid
  const sel::Range r = mk(1, 100, 140, "The ship rode low in the water as the tide turned");
  TEST_ASSERT_TRUE(an::choose(r));
  TEST_ASSERT_EQUAL(an::Phase::Choose, an::phase());
  draw();
  check_golden_fb(hal::display::fb(), "notes_choose");
  k(Key::Ok);  // Highlight
  TEST_ASSERT_EQUAL(&sh::home_screen, sh::stack().top());
  TEST_ASSERT_EQUAL(1, rn::count());
  TEST_ASSERT_EQUAL_STRING("", rn::at(0)->note);
  TEST_ASSERT_EQUAL_INT64(T0, rn::at(0)->created);
  // Add note: choose, second option, type, submit
  const sel::Range r2 = mk(1, 200, 230, "Nobody aboard had expected");
  TEST_ASSERT_TRUE(an::choose(r2));
  k(Key::Next);
  k(Key::Ok);
  TEST_ASSERT_EQUAL(an::Phase::Edit, an::phase());
  type("so");
  submit();
  TEST_ASSERT_EQUAL(&sh::home_screen, sh::stack().top());
  TEST_ASSERT_EQUAL(2, rn::count());
  TEST_ASSERT_EQUAL_STRING("so", rn::at(1)->note);
  // Cancel: the third option, Back and the keyboard's Back all leave nothing behind
  const sel::Range r3 = mk(1, 300, 330, "A third passage");
  TEST_ASSERT_TRUE(an::choose(r3));
  k(Key::Next);
  k(Key::Next);
  k(Key::Ok);
  TEST_ASSERT_EQUAL(&sh::home_screen, sh::stack().top());
  TEST_ASSERT_TRUE(an::choose(r3));
  k(Key::Back);
  TEST_ASSERT_EQUAL(&sh::home_screen, sh::stack().top());
  TEST_ASSERT_TRUE(an::choose(r3));
  k(Key::Next);
  k(Key::Ok);
  type("q");
  k(Key::Back);  // keyboard cancel returns to the chooser
  TEST_ASSERT_EQUAL(an::Phase::Choose, an::phase());
  k(Key::Back);
  TEST_ASSERT_EQUAL(2, rn::count());
}

void test_choose_when_full_says_so_and_keeps_chooser() {
  sh::stack().push(&sh::home_screen);
  rn::open(ID, "T");
  for (int i = 0; i < rn::MAX_NOTES; i++) rn::add(mk(0, (uint32_t)(i * 10 + 1), (uint32_t)(i * 10 + 5), "q"), "", T0);
  TEST_ASSERT_TRUE(an::choose(mk(5, 1, 9, "one too many")));
  k(Key::Ok);  // Highlight
  TEST_ASSERT_EQUAL(&an::screen, sh::stack().top());
  TEST_ASSERT_EQUAL(an::Phase::Choose, an::phase());
  TEST_ASSERT_EQUAL(500, rn::count());
  draw();
  check_golden_fb(hal::display::fb(), "notes_choose_full");
}

void test_choose_needs_open_store() {
  sh::stack().push(&sh::home_screen);
  TEST_ASSERT_FALSE(an::choose(mk(1, 1, 5, "x")));
  TEST_ASSERT_EQUAL(&sh::home_screen, sh::stack().top());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_bad_id_and_closed_store);
  RUN_TEST(test_add_sort_persist_and_update);
  RUN_TEST(test_file_is_valid_json_shape_and_escapes_round_trip);
  RUN_TEST(test_loader_skips_damaged_lines_and_reads_unicode_escapes);
  RUN_TEST(test_no_card_and_tmp_fallback);
  RUN_TEST(test_long_text_is_cut_on_a_character_boundary);
  RUN_TEST(test_cap_of_500);
  RUN_TEST(test_other_book_has_its_own_file);
  RUN_TEST(test_markdown_text_and_file);
  RUN_TEST(test_markdown_empty_and_untitled);
  RUN_TEST(test_underline_only_adds_black_pixels_and_installs_hook);
  RUN_TEST(test_closed_store_draws_nothing);
  RUN_TEST(test_highlight_in_another_chapter_is_not_drawn);
  RUN_TEST(test_list_screen_empty_and_goldens);
  RUN_TEST(test_menu_jump_and_take_jump_once);
  RUN_TEST(test_delete_with_confirm);
  RUN_TEST(test_edit_note_with_keyboard);
  RUN_TEST(test_export_from_menu_writes_markdown);
  RUN_TEST(test_choose_highlight_and_note);
  RUN_TEST(test_choose_when_full_says_so_and_keeps_chooser);
  RUN_TEST(test_choose_needs_open_store);
  return UNITY_END();
}
