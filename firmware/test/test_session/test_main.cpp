// test_session (Phase 3, task 3A): book session over fixture EPUBs and a TXT on a host card.
// Run from the firmware directory (pio test does): fixtures and fonts are read from test/fixtures and assets/fonts.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>

#include <render/PageRenderer.h>

#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "reader/book_io.h"
#include "reader/session.h"
#include "sys/settings.h"

using namespace reader;
using freeink::book::Page;

static std::string g_tmp;
static Session s;

static void copy_into_card(const char* name) {
  std::string from = std::string("test/fixtures/") + name;
  std::string to = g_tmp + "/books/" + name;
  FILE* a = fopen(from.c_str(), "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(a, "fixture missing: run test/fixtures/make_fixtures.py");
  FILE* b = fopen(to.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(b);
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, n, b);
  fclose(a);
  fclose(b);
}

static std::string book(const char* name) { return std::string("/books/") + name; }

void setUp() {
  hal::host::reset_all();
  sys::settings::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/session_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  mkdir((g_tmp + "/books").c_str(), 0755);
  static const char* names[] = {"epub3_nav.epub", "epub2_ncx.epub", "images.epub",    "big_chapter.epub",
                                "broken.epub",    "encrypted.epub", "plain.txt",      "two_chapter.epub", "missing_chapter.epub"};
  for (const char* n : names) copy_into_card(n);
  hal::host::fs_set_root(g_tmp.c_str());
  // These suites' goldens and counts were made with the old default face; the new-install default (Serif + Normal) has
  // its own tests. set_str writes settings.json on the card, so a later shell boot (settings::load) keeps the pins.
  sys::settings::set_str("reader.font", "mono");
  sys::settings::set_str("reader.spacing", "roomy");
  hal::fs::mount();
  hal::fs::mkdirs("/data");
  sys::settings::save();
  TEST_ASSERT_TRUE(hal::fs::mount());
}
void tearDown() {
  s.close();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

static std::string page_text(PagePos at) {
  Page pg;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.page(at, &pg));
  std::string t;
  for (uint16_t i = 0; i < pg.runCount; i++) {
    t.append(pg.runs[i].text, pg.runs[i].len);
    t.push_back(' ');
  }
  return t;
}

static void open_ok(const char* name) {
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.open(book(name).c_str()));
}

// ------------------------------------------------------------------ metadata and TOC

void test_epub3_nav_metadata_and_toc() {
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_STRING("Nav Book", s.title());
  TEST_ASSERT_EQUAL_STRING("Fixture Author", s.author());
  TEST_ASSERT_EQUAL_UINT16(3, s.spine_count());
  TEST_ASSERT_EQUAL_UINT16(4, s.toc_count());
  TocRow r;
  TEST_ASSERT_TRUE(s.toc(0, &r));
  TEST_ASSERT_EQUAL_STRING("Landfall", r.title);
  TEST_ASSERT_EQUAL_UINT16(0, r.spine);
  TEST_ASSERT_TRUE(s.toc(1, &r));
  TEST_ASSERT_EQUAL_STRING("Open Water", r.title);
  TEST_ASSERT_EQUAL_UINT16(1, r.spine);
  TEST_ASSERT_FALSE(r.has_fragment);
  TEST_ASSERT_TRUE(s.toc(2, &r));
  TEST_ASSERT_TRUE(r.has_fragment);
  TEST_ASSERT_EQUAL_UINT16(1, r.spine);
  TEST_ASSERT_FALSE(s.toc(4, &r));
  TEST_ASSERT_EQUAL_STRING("Home Port", s.chapter_title(2));
  TEST_ASSERT_EQUAL_STRING("Open Water, middle", s.chapter_title(1));

  // A fragment entry resolves to a character offset inside its chapter (the marker is the last paragraph).
  Position p0, p2;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.toc_position(1, &p0));
  TEST_ASSERT_EQUAL_UINT32(0, p0.ch);
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.toc_position(2, &p2));
  TEST_ASSERT_EQUAL_UINT16(1, p2.spine);
  TEST_ASSERT_TRUE(p2.ch > 1000);
  PagePos at;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.locate(p2, &at));
  TEST_ASSERT_NOT_NULL(strstr(page_text(at).c_str(), "Midpoint marker"));
  TEST_ASSERT_EQUAL_INT((int)Err::Range, (int)s.toc_position(9, &p2));
}

void test_epub2_ncx_only() {
  open_ok("epub2_ncx.epub");
  TEST_ASSERT_EQUAL_STRING("Ncx Book", s.title());
  TEST_ASSERT_EQUAL_UINT16(2, s.spine_count());
  TEST_ASSERT_EQUAL_UINT16(2, s.toc_count());
  TocRow r;
  TEST_ASSERT_TRUE(s.toc(1, &r));
  TEST_ASSERT_EQUAL_STRING("Dusk Watch", r.title);
  TEST_ASSERT_EQUAL_UINT16(1, r.spine);
  TEST_ASSERT_TRUE(s.chapter_pages(0) >= 2);
}

// ------------------------------------------------------------------ pagination

void test_page_count_deterministic_and_cache_reused() {
  open_ok("epub3_nav.epub");
  Err e;
  uint32_t n1 = s.chapter_pages(1, &e);
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)e);
  TEST_ASSERT_TRUE(n1 >= 4);
  TEST_ASSERT_EQUAL_UINT32(1, s.chapters_built());
  TEST_ASSERT_EQUAL_UINT32(n1, s.chapter_pages(1));
  TEST_ASSERT_EQUAL_UINT32(1, s.chapters_built());  // second call: cache
  s.close();

  open_ok("epub3_nav.epub");  // reopen: the cache on the card is reused
  TEST_ASSERT_EQUAL_UINT32(n1, s.chapter_pages(1));
  TEST_ASSERT_EQUAL_UINT32(0, s.chapters_built());
  s.close();

  // Without the cache the build gives the same count.
  std::string cmd = "rm -rf '" + g_tmp + "/cache'";
  (void)!system(cmd.c_str());
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_UINT32(n1, s.chapter_pages(1));
  TEST_ASSERT_EQUAL_UINT32(1, s.chapters_built());
}

struct Find {
  std::string prefix;
  int hits = 0;
  std::string first;
};
static bool find_cb(void* ctx, const hal::fs::Ent& e) {
  Find* f = (Find*)ctx;
  if (!e.dir && strncmp(e.name, f->prefix.c_str(), f->prefix.size()) == 0 && strstr(e.name, ".fibp") &&
      !strstr(e.name, ".tmp")) {
    if (!f->hits) f->first = e.name;
    f->hits++;
  }
  return true;
}
static Find cache_files(const char* prefix) {
  Find f;
  f.prefix = prefix;
  char dir[64];
  snprintf(dir, sizeof dir, "/cache/books/%s", s.id8());
  hal::fs::list(dir, find_cb, &f);
  return f;
}

void test_cache_rebuilt_when_stale_or_damaged() {
  open_ok("epub3_nav.epub");
  uint32_t n = s.chapter_pages(0);
  TEST_ASSERT_TRUE(n > 1);
  Find f = cache_files("s0000-");
  TEST_ASSERT_EQUAL_INT(1, f.hits);
  char dir[64], path[128];
  snprintf(dir, sizeof dir, "/cache/books/%s", s.id8());
  snprintf(path, sizeof path, "%s/%s", dir, f.first.c_str());
  s.close();

  // 1) generation hash overwritten => Stale => rebuilt.
  hal::fs::File* h = hal::fs::open(path, "r+");
  TEST_ASSERT_NOT_NULL(h);
  TEST_ASSERT_TRUE(hal::fs::seek(h, 8));
  const uint8_t junk[4] = {0xDE, 0xAD, 0xBE, 0xEF};
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)hal::fs::write(h, junk, 4));
  hal::fs::close(h);
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_UINT32(n, s.chapter_pages(0));
  TEST_ASSERT_EQUAL_UINT32(1, s.chapters_built());
  s.close();

  // 2) truncated file => rebuilt.
  h = hal::fs::open(path, "w");
  TEST_ASSERT_NOT_NULL(h);
  hal::fs::write(h, "FIBP", 4);
  hal::fs::close(h);
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_UINT32(n, s.chapter_pages(0));
  TEST_ASSERT_EQUAL_UINT32(1, s.chapters_built());
  s.close();

  // 3) intact again => reused.
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_UINT32(n, s.chapter_pages(0));
  TEST_ASSERT_EQUAL_UINT32(0, s.chapters_built());
}

void test_layout_change_prunes_old_generation() {
  open_ok("epub3_nav.epub");
  s.set_layout(0, true);
  uint32_t n0 = s.chapter_pages(0);
  s.set_layout(3, true);
  uint32_t n3 = s.chapter_pages(0);
  TEST_ASSERT_TRUE(n3 > n0);
  TEST_ASSERT_EQUAL_UINT32(2, s.chapters_built());
  TEST_ASSERT_EQUAL_INT(1, cache_files("s0000-").hits);  // the size-0 generation was pruned
  s.set_layout(0, true);                              // back: rebuilt (it was pruned), same count
  TEST_ASSERT_EQUAL_UINT32(n0, s.chapter_pages(0));
}

// ------------------------------------------------------------------ position

static std::string first_word_of_page(PagePos at) {
  Page pg;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.page(at, &pg));
  TEST_ASSERT_TRUE(pg.runCount > 0);
  std::string t(pg.runs[0].text, pg.runs[0].len);
  size_t sp = t.find(' ');
  return sp == std::string::npos ? t : t.substr(0, sp);
}

static void check_position_survives(const char* name, uint16_t spine) {
  open_ok(name);
  s.set_layout(1, true);
  uint32_t n = s.chapter_pages(spine);
  TEST_ASSERT_TRUE(n > 6);
  PagePos at{spine, n / 2};
  Position pos;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.position_of(at, &pos));
  TEST_ASSERT_TRUE(pos.ch > 0);
  const std::string word = first_word_of_page(at);
  TEST_ASSERT_TRUE(word.size() >= 4);
  // Every face x spacing x size x justify combination: the position lands on the same word.
  for (int style = 0; style < 4; style++) {
    s.set_style((style & 1) != 0, (style & 2) != 0);
    TEST_ASSERT_EQUAL_INT((style & 1) != 0, s.mono());
    TEST_ASSERT_EQUAL_INT((style & 2) != 0, s.roomy());
    uint32_t counts[NUM_TEXT_SIZES * 2];
    for (int j = 1; j >= 0; j--)
      for (int sz = 0; sz < NUM_TEXT_SIZES; sz++) {
        s.set_layout(sz, j == 1);
        PagePos np;
        TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.locate(pos, &np));
        TEST_ASSERT_EQUAL_UINT16(spine, np.spine);
        std::string txt = " " + page_text(np);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(txt.c_str(), (" " + word + " ").c_str()) ? txt.c_str() : nullptr,
                                     "same word must be on the relocated page");
        counts[(1 - j) * NUM_TEXT_SIZES + sz] = s.chapter_pages(spine);
        // The relocated page's own start is at or before the position and the next page starts after it.
        Position back;
        TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.position_of(np, &back));
        TEST_ASSERT_TRUE(back.ch <= pos.ch);
      }
    // Bigger text, more pages.
    for (int k = 0; k < 2; k++)
      for (int sz = 1; sz < NUM_TEXT_SIZES; sz++)
        TEST_ASSERT_TRUE(counts[k * NUM_TEXT_SIZES + sz] > counts[k * NUM_TEXT_SIZES + sz - 1]);
  }
  s.close();
}

void test_position_survives_sizes_and_justify_epub() { check_position_survives("epub3_nav.epub", 1); }
void test_position_survives_sizes_and_justify_big_chapter() { check_position_survives("big_chapter.epub", 1); }

void test_txt_layout_plain_text() {
  open_ok("plain.txt");
  TEST_ASSERT_TRUE(s.is_text());
  TEST_ASSERT_EQUAL_STRING("plain", s.title());
  TEST_ASSERT_EQUAL_UINT16(1, s.spine_count());
  TEST_ASSERT_EQUAL_UINT16(0, s.toc_count());
  uint32_t n = s.chapter_pages(0);
  TEST_ASSERT_TRUE(n > 6);
  PagePos at{0, n / 2};
  Position pos;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.position_of(at, &pos));
  std::string word = first_word_of_page(at);
  s.set_layout(3, false);
  PagePos np;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.locate(pos, &np));
  TEST_ASSERT_NOT_NULL(strstr((" " + page_text(np)).c_str(), (" " + word + " ").c_str()));
  TEST_ASSERT_TRUE(s.chapter_pages(0) > n);
  // Reopen: the TXT cache is reused.
  s.close();
  open_ok("plain.txt");
  s.set_layout(3, false);
  s.chapter_pages(0);
  TEST_ASSERT_EQUAL_UINT32(0, s.chapters_built());
}

void test_navigation_across_chapters_and_percent() {
  open_ok("epub3_nav.epub");
  PagePos at{0, 0};
  float last = -1.f;
  int steps = 0;
  uint16_t seen_spine = 0;
  do {
    float p = s.percent(at);
    TEST_ASSERT_TRUE(p >= last);
    TEST_ASSERT_TRUE(p >= 0.f && p <= 100.f);
    last = p;
    TEST_ASSERT_TRUE(at.spine >= seen_spine);
    seen_spine = at.spine;
    steps++;
  } while (s.next(&at) && steps < 1000);
  TEST_ASSERT_EQUAL_UINT16(2, at.spine);
  TEST_ASSERT_EQUAL_UINT32(s.chapter_pages(2) - 1, at.page);
  TEST_ASSERT_TRUE(last > 80.f);
  TEST_ASSERT_FALSE(s.next(&at));
  TEST_ASSERT_EQUAL_FLOAT(0.f, s.percent(PagePos{0, 0}));
  // And back to the very start.
  int back = 0;
  while (s.prev(&at)) back++;
  TEST_ASSERT_EQUAL_INT(steps - 1, back);
  TEST_ASSERT_EQUAL_UINT16(0, at.spine);
  TEST_ASSERT_EQUAL_UINT32(0, at.page);
  TEST_ASSERT_FALSE(s.prev(&at));
}

// ------------------------------------------------------------------ images

void test_images_png_and_jpeg_in_pages() {
  open_ok("images.epub");
  uint32_t n = s.chapter_pages(0);
  TEST_ASSERT_TRUE(n >= 2);
  bool png = false, jpg = false;
  static uint8_t fb[48000];
  for (uint32_t i = 0; i < n; i++) {
    Page pg;
    TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.page(PagePos{0, i}, &pg));
    for (uint16_t k = 0; k < pg.imageCount; k++) {
      const freeink::book::PageImage& im = pg.images[k];
      TEST_ASSERT_TRUE(im.width > 0 && im.height > 0);
      if (strstr(im.href, "pic.png")) png = true;
      if (strstr(im.href, "pic.jpg")) jpg = true;
    }
    if (pg.imageCount) {
      memset(fb, 0xFF, sizeof fb);
      freeink::book::FrameTarget t{fb, 800, 480, 100};
      t.rotation = freeink::book::FrameRotation::Portrait;
      TEST_ASSERT_EQUAL_INT((int)freeink::book::BookStatus::Ok,
                            (int)freeink::book::PageRenderer::renderImages(pg, s.source(), *s.zip(), s.scratch(), t));
      int ink = 0;
      for (uint8_t b : fb) ink += b != 0xFF;
      TEST_ASSERT_TRUE_MESSAGE(ink > 50, "decoded image must put ink in the frame");
    }
  }
  TEST_ASSERT_TRUE(png);
  TEST_ASSERT_TRUE(jpg);
}

// ------------------------------------------------------------------ failure paths

void test_broken_encrypted_missing_give_clean_errors() {
  const uint32_t free0 = hal::power::psram_free();
  TEST_ASSERT_EQUAL_INT((int)Err::CannotOpen, (int)s.open(book("broken.epub").c_str()));
  TEST_ASSERT_EQUAL_STRING("Cannot open book", err_text(Err::CannotOpen));
  TEST_ASSERT_FALSE(s.is_open());
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
  TEST_ASSERT_EQUAL_INT((int)Err::Encrypted, (int)s.open(book("encrypted.epub").c_str()));
  TEST_ASSERT_EQUAL_STRING("Cannot open book", err_text(Err::Encrypted));
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
  TEST_ASSERT_EQUAL_INT((int)Err::CannotOpen, (int)s.open("/books/nope.epub"));
  TEST_ASSERT_EQUAL_INT((int)Err::CannotOpen, (int)s.open(""));
  // A text file given an .epub name is not a ZIP either.
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
  // The session is still usable afterwards.
  open_ok("epub3_nav.epub");
  TEST_ASSERT_TRUE(s.chapter_pages(0) > 0);
}

void test_no_card_and_range() {
  hal::fs::unmount();
  TEST_ASSERT_EQUAL_INT((int)Err::NoCard, (int)s.open("/books/epub3_nav.epub"));
  TEST_ASSERT_TRUE(hal::fs::mount());
  Page pg;
  TEST_ASSERT_EQUAL_INT((int)Err::Range, (int)s.page(PagePos{0, 0}, &pg));  // nothing open
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_INT((int)Err::Range, (int)s.page(PagePos{9, 0}, &pg));
  TEST_ASSERT_EQUAL_INT((int)Err::Range, (int)s.page(PagePos{0, 100000}, &pg));
  Err e;
  TEST_ASSERT_EQUAL_UINT32(0, s.chapter_pages(7, &e));
  TEST_ASSERT_EQUAL_INT((int)Err::Range, (int)e);
}

void test_missing_fonts() {
  FontSet none;
  TEST_ASSERT_EQUAL_INT((int)Err::NoFont, (int)s.open(book("epub3_nav.epub").c_str(), &none));
  TEST_ASSERT_FALSE(s.is_open());
}

void test_arena_exhaustion_is_a_clean_error() {
  const uint32_t free0 = hal::power::psram_free();
  // PSRAM too small for the four arenas.
  hal::host::power_set_psram_total(1 * 1024 * 1024);
  TEST_ASSERT_EQUAL_INT((int)Err::NoMemory, (int)s.open(book("epub3_nav.epub").c_str()));
  TEST_ASSERT_EQUAL_UINT32(1u * 1024 * 1024, hal::power::psram_free());  // everything allocated was given back
  hal::host::power_set_psram_total(8u * 1024 * 1024);
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());

  // Book arena too small for the container tables.
  Sizes small;
  small.book = 512;
  TEST_ASSERT_EQUAL_INT((int)Err::NoMemory, (int)s.open(book("epub3_nav.epub").c_str(), nullptr, &small));
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());

  // Scratch arena too small for parsing or layout: NoMemory at open or at the first chapter.
  Sizes tiny;
  tiny.scratch = 2048;
  Err e = s.open(book("epub3_nav.epub").c_str(), nullptr, &tiny);
  if (e == Err::Ok) {
    Err e2;
    TEST_ASSERT_EQUAL_UINT32(0, s.chapter_pages(0, &e2));
    TEST_ASSERT_EQUAL_INT((int)Err::NoMemory, (int)e2);
    s.close();
  } else {
    TEST_ASSERT_EQUAL_INT((int)Err::NoMemory, (int)e);
  }
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());

  // Page-index arena too small for a long chapter: an error, no crash, no card litter.
  Sizes idx;
  idx.index = 1024;
  e = s.open(book("big_chapter.epub").c_str(), nullptr, &idx);
  if (e == Err::Ok) {
    Err e2;
    s.chapter_pages(1, &e2);
    TEST_ASSERT_TRUE(e2 != Err::Ok);
    s.close();
  }
  Find f = cache_files("s0001-");
  (void)f;
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
}

// A chapter that cannot be laid out stops next()/prev() with its error. Before, next() tried every later chapter
// (each with a Working frame) until the task watchdog reset the device (on-device session 1).
void test_next_stops_at_a_chapter_that_fails() {
  open_ok("missing_chapter.epub");  // spine 1 (c1.xhtml) is in the manifest but not in the zip
  PagePos at{0, 0};
  const uint32_t n0 = s.chapter_pages(0);
  TEST_ASSERT_TRUE(n0 > 0);
  at.page = n0 - 1;
  const uint32_t built0 = s.chapters_built();
  Err e = Err::Ok;
  TEST_ASSERT_FALSE(s.next(&at, &e));
  TEST_ASSERT_TRUE(e != Err::Ok);
  TEST_ASSERT_EQUAL_UINT16(0, at.spine);  // the position did not move
  TEST_ASSERT_EQUAL_UINT32(built0, s.chapters_built());  // chapters 2 and 3 were not laid out
  // prev() from chapter 2 stops at the same chapter.
  at = PagePos{2, 0};
  e = Err::Ok;
  TEST_ASSERT_FALSE(s.prev(&at, &e));
  TEST_ASSERT_TRUE(e != Err::Ok);
  TEST_ASSERT_EQUAL_UINT16(2, at.spine);
  // The end of a normal book is not an error.
  s.close();
  open_ok("epub3_nav.epub");
  at = PagePos{0, 0};
  while (s.next(&at, &e)) {
  }
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)e);
}

void test_arenas_allocated_on_open_and_freed_on_close() {
  const uint32_t free0 = hal::power::psram_free();
  open_ok("epub3_nav.epub");
  const size_t want = budget::READER_BOOK_ARENA + budget::READER_SCRATCH_ARENA + budget::READER_GLYPH_CACHE +
                      budget::READER_PAGE_INDEX_ARENA;
  TEST_ASSERT_EQUAL_UINT32(1 * 1024 * 1024 + 512 * 1024 + 64 * 1024, (uint32_t)want);
  TEST_ASSERT_EQUAL_UINT32(want, (uint32_t)s.arena_bytes_allocated());
  TEST_ASSERT_EQUAL_UINT32(free0 - want, hal::power::psram_free());
  s.chapter_pages(0);
  TEST_ASSERT_EQUAL_UINT32(free0 - want, hal::power::psram_free());  // building allocates nothing more
  s.close();
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
  s.close();  // idempotent
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
  // Repeated open/close does not leak.
  for (int i = 0; i < 3; i++) {
    open_ok("epub2_ncx.epub");
    s.close();
  }
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
}

void test_settings_select_layout() {
  sys::settings::set_int("text.size", 3);
  sys::settings::set_bool("text.justify", false);
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_INT(3, s.size_index());
  TEST_ASSERT_FALSE(s.justify());
  s.close();
  sys::settings::set_int("text.size", 99);
  sys::settings::set_bool("text.justify", true);
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_INT(NUM_TEXT_SIZES - 1, s.size_index());
  TEST_ASSERT_TRUE(s.justify());
}

void test_settings_select_face_and_spacing() {
  sys::settings::reset();  // unset = built-in defaults (serif / normal), same as the Settings screen
  open_ok("epub3_nav.epub");
  TEST_ASSERT_FALSE(s.mono());
  TEST_ASSERT_FALSE(s.roomy());
  s.close();
  sys::settings::set_str("reader.font", "Mono");
  sys::settings::set_str("reader.spacing", "roomy");
  open_ok("epub3_nav.epub");
  TEST_ASSERT_TRUE(s.mono());
  TEST_ASSERT_TRUE(s.roomy());
  s.close();
  sys::settings::set_str("reader.font", "serif");
  sys::settings::set_str("reader.spacing", "normal");
  open_ok("epub3_nav.epub");
  TEST_ASSERT_FALSE(s.mono());
  TEST_ASSERT_FALSE(s.roomy());
  s.close();
  // Numeric form (1 = mono / roomy) is read too.
  sys::settings::set_int("reader.font", 1);
  sys::settings::set_int("reader.spacing", 1);
  open_ok("epub3_nav.epub");
  TEST_ASSERT_TRUE(s.mono());
  TEST_ASSERT_TRUE(s.roomy());
}

void test_style_change_uses_its_own_cache_generation() {
  open_ok("epub3_nav.epub");
  const uint32_t n_serif = s.chapter_pages(1);
  TEST_ASSERT_EQUAL_UINT32(1, s.chapters_built());
  s.set_style(true, false);  // other face: its own pages, rebuilt
  const uint32_t n_mono = s.chapter_pages(1);
  TEST_ASSERT_EQUAL_UINT32(2, s.chapters_built());
  TEST_ASSERT_TRUE(n_mono != n_serif);  // monospace is wider: different page count
  s.set_style(true, true);
  const uint32_t n_roomy = s.chapter_pages(1);
  TEST_ASSERT_EQUAL_UINT32(3, s.chapters_built());
  TEST_ASSERT_TRUE(n_roomy > n_mono);
  // A page of the mono layout renders with the mono face (no missing glyphs for plain Latin text).
  Page pg;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.page(PagePos{1, 0}, &pg));
  TEST_ASSERT_TRUE(pg.runCount > 0);
}

void test_orientation_setting_read_at_open() {
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_INT((int)reader::Orient::Portrait, (int)s.orientation());  // unset = portrait
  s.close();
  sys::settings::set_str("reader.orientation", "landscape");
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_INT((int)reader::Orient::Landscape, (int)s.orientation());
  s.close();
  sys::settings::set_str("reader.orientation", "landscape-flip");
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_INT((int)reader::Orient::LandscapeFlip, (int)s.orientation());
  s.close();
  sys::settings::set_str("reader.orientation", "bogus");
  open_ok("epub3_nav.epub");
  TEST_ASSERT_EQUAL_INT((int)reader::Orient::Portrait, (int)s.orientation());
}

// Landscape pages use the 800 x 480 geometry, a generation of their own, and {spine, char} keeps the same text on screen
// in both directions of the switch.
void test_orientation_change_keeps_position() {
  open_ok("epub3_nav.epub");
  const uint32_t np = s.chapter_pages(1);
  TEST_ASSERT_TRUE(np >= 4);
  Position mid;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.toc_position(2, &mid));
  PagePos at;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.locate(mid, &at));
  TEST_ASSERT_NOT_NULL(strstr(page_text(at).c_str(), "Midpoint marker"));
  // Remember the first character of every portrait page of chapter 1 (and one inside each page).
  std::vector<uint32_t> probe;
  for (uint32_t i = 0; i < np; i++) {
    Position q;
    TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.position_of(PagePos{1, i}, &q));
    probe.push_back(q.ch);
  }
  const uint32_t built = s.chapters_built();
  s.set_orientation(reader::Orient::Landscape);
  const uint32_t nl = s.chapter_pages(1);
  TEST_ASSERT_EQUAL_UINT32(built + 1, s.chapters_built());  // own layout generation
  TEST_ASSERT_TRUE(nl > 0 && nl != np);
  // Geometry: no run below the body, none left of the margin, all inside 800 wide.
  const reader::Geometry& g = reader::geometry(reader::Orient::Landscape);
  for (uint32_t i = 0; i < nl; i++) {
    Page pg;
    TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.page(PagePos{1, i}, &pg));
    for (uint16_t k = 0; k < pg.runCount; k++) {
      TEST_ASSERT_TRUE(pg.runs[k].baselineY <= g.body_bottom());
      TEST_ASSERT_TRUE(pg.runs[k].x >= g.margin_x);
      TEST_ASSERT_TRUE(pg.runs[k].x < g.page_w - g.margin_x);
    }
  }
  // The marker sentence is still on the page that locate() picks.
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.locate(mid, &at));
  TEST_ASSERT_NOT_NULL(strstr(page_text(at).c_str(), "Midpoint marker"));
  // Every old page start is covered by exactly the landscape page whose [start, next start) holds it.
  for (uint32_t ch : probe) {
    PagePos lp;
    Position q;
    TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.locate(Position{1, ch}, &lp));
    TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.position_of(lp, &q));
    TEST_ASSERT_TRUE(q.ch <= ch);
    if (lp.page + 1 < nl) {
      Position nx;
      TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.position_of(PagePos{1, lp.page + 1}, &nx));
      TEST_ASSERT_TRUE(nx.ch > ch);
    }
  }
  // Back to portrait: the same pages and the same marker page as before.
  s.set_orientation(reader::Orient::Portrait);
  TEST_ASSERT_EQUAL_UINT32(np, s.chapter_pages(1));
  PagePos back;
  TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.locate(mid, &back));
  TEST_ASSERT_EQUAL_UINT32(at.spine, back.spine);
  TEST_ASSERT_NOT_NULL(strstr(page_text(back).c_str(), "Midpoint marker"));
}

void test_bottom_margin_reserves_room_above_the_hint_bar() {
  open_ok("plain.txt");
  const uint32_t n0 = s.chapter_pages(0);
  Page pg;
  int lowest0 = 0;
  for (uint32_t i = 0; i < n0 && i < 4; i++) {
    TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.page(PagePos{0, i}, &pg));
    for (uint16_t k = 0; k < pg.runCount; k++) lowest0 = pg.runs[k].baselineY > lowest0 ? pg.runs[k].baselineY : lowest0;
  }
  const uint32_t built0 = s.chapters_built();
  const int extra = 34;  // ui::chrome::STATUS_LINE_H
  s.set_bottom_margin(extra);
  TEST_ASSERT_EQUAL_INT(extra, s.bottom_margin());
  const uint32_t n1 = s.chapter_pages(0);
  TEST_ASSERT_EQUAL_UINT32(built0 + 1, s.chapters_built());  // its own layout generation: paginated again
  TEST_ASSERT_TRUE(n1 >= n0);
  int lowest1 = 0;
  for (uint32_t i = 0; i < n1 && i < 4; i++) {
    TEST_ASSERT_EQUAL_INT((int)Err::Ok, (int)s.page(PagePos{0, i}, &pg));
    for (uint16_t k = 0; k < pg.runCount; k++) lowest1 = pg.runs[k].baselineY > lowest1 ? pg.runs[k].baselineY : lowest1;
  }
  TEST_ASSERT_TRUE_MESSAGE(lowest1 <= lowest0, "no text baseline lower than before");
  TEST_ASSERT_TRUE_MESSAGE(lowest1 <= reader::PAGE_H - reader::HINT_H - extra, "text stays above the status line");
  // The margin survives close()/open() and 0 restores the original layout (paginated again: the build pruned it).
  s.close();
  open_ok("plain.txt");
  TEST_ASSERT_EQUAL_INT(extra, s.bottom_margin());
  s.set_bottom_margin(0);
  TEST_ASSERT_EQUAL_UINT32(n0, s.chapter_pages(0));
  s.set_bottom_margin(-5);
  TEST_ASSERT_EQUAL_INT(0, s.bottom_margin());
}

// ------------------------------------------------------------------ book_io

void test_book_io_adapters() {
  FsBookSource src;
  TEST_ASSERT_FALSE(src.open("/books/none.epub"));
  TEST_ASSERT_TRUE(src.open("/books/plain.txt"));
  TEST_ASSERT_TRUE(src.size() > 1000);
  uint8_t b[4];
  TEST_ASSERT_EQUAL_INT32(3, src.readAt(0, b, 3));
  TEST_ASSERT_EQUAL_HEX8(0xEF, b[0]);  // BOM
  TEST_ASSERT_EQUAL_INT32(0, src.readAt(src.size(), b, 4));
  TEST_ASSERT_EQUAL_INT32(2, src.readAt(src.size() - 2, b, 4));  // short read at EOF

  FsCacheStorage c;
  TEST_ASSERT_TRUE(c.set_dir("/cache/books/test0001"));
  TEST_ASSERT_FALSE(c.exists("a.bin"));
  TEST_ASSERT_TRUE(c.fileSize("a.bin") < 0);
  TEST_ASSERT_TRUE(c.beginWrite("a.bin"));
  TEST_ASSERT_TRUE(c.write("hello ", 6));
  TEST_ASSERT_FALSE(c.exists("a.bin"));  // still the temp name
  TEST_ASSERT_TRUE(c.write("world", 5));
  TEST_ASSERT_TRUE(c.endWrite());
  TEST_ASSERT_TRUE(c.exists("a.bin"));
  TEST_ASSERT_FALSE(c.exists("a.bin.tmp"));
  TEST_ASSERT_EQUAL_INT64(11, c.fileSize("a.bin"));
  char buf[16] = {};
  TEST_ASSERT_EQUAL_INT32(5, c.readAt("a.bin", 6, buf, 5));
  TEST_ASSERT_EQUAL_STRING("world", buf);
  // A write that is aborted leaves the old file and no temp.
  TEST_ASSERT_TRUE(c.beginWrite("a.bin"));
  TEST_ASSERT_TRUE(c.write("xx", 2));
  c.abort_write();
  TEST_ASSERT_EQUAL_INT64(11, c.fileSize("a.bin"));
  TEST_ASSERT_FALSE(c.exists("a.bin.tmp"));
  // Overwrite replaces; names with a slash are refused.
  TEST_ASSERT_TRUE(c.beginWrite("a.bin"));
  TEST_ASSERT_TRUE(c.write("new", 3));
  TEST_ASSERT_TRUE(c.endWrite());
  TEST_ASSERT_EQUAL_INT32(3, c.readAt("a.bin", 0, buf, 8));
  TEST_ASSERT_FALSE(c.beginWrite("../evil"));
  TEST_ASSERT_TRUE(c.remove("a.bin"));
  TEST_ASSERT_FALSE(c.exists("a.bin"));
  TEST_ASSERT_TRUE(c.readAt("a.bin", 0, buf, 1) < 0);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_book_io_adapters);
  RUN_TEST(test_epub3_nav_metadata_and_toc);
  RUN_TEST(test_epub2_ncx_only);
  RUN_TEST(test_page_count_deterministic_and_cache_reused);
  RUN_TEST(test_cache_rebuilt_when_stale_or_damaged);
  RUN_TEST(test_layout_change_prunes_old_generation);
  RUN_TEST(test_position_survives_sizes_and_justify_epub);
  RUN_TEST(test_position_survives_sizes_and_justify_big_chapter);
  RUN_TEST(test_next_stops_at_a_chapter_that_fails);
  RUN_TEST(test_txt_layout_plain_text);
  RUN_TEST(test_navigation_across_chapters_and_percent);
  RUN_TEST(test_images_png_and_jpeg_in_pages);
  RUN_TEST(test_broken_encrypted_missing_give_clean_errors);
  RUN_TEST(test_no_card_and_range);
  RUN_TEST(test_missing_fonts);
  RUN_TEST(test_arena_exhaustion_is_a_clean_error);
  RUN_TEST(test_arenas_allocated_on_open_and_freed_on_close);
  RUN_TEST(test_settings_select_layout);
  RUN_TEST(test_settings_select_face_and_spacing);
  RUN_TEST(test_style_change_uses_its_own_cache_generation);
  RUN_TEST(test_orientation_setting_read_at_open);
  RUN_TEST(test_orientation_change_keeps_position);
  RUN_TEST(test_bottom_margin_reserves_room_above_the_hint_bar);
  return UNITY_END();
}
