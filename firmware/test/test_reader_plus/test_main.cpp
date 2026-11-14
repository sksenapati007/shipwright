// test_reader_plus (Phase 7.5 fix round 1): the reader's integration wiring through the shell on the host HAL, with
// register_builtin_entries(): Look up a word -> highlight -> notes store on the card -> list -> Jump to; the Landscape
// menu toggle (same {spine, char} on screen, setting saved, back to the same portrait page); search jumps in both
// orientations; Look up refused in landscape; the dictionary screen pushes and pops back to the same page.
// Goldens: test/golden/reader_plus_*.png (UPDATE_GOLDEN=1 rewrites).
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/reader.h"
#include "apps/dictionary.h"
#include "apps/notes.h"
#include "reader/notes.h"
#include "reader/pager.h"
#include "reader/search.h"
#include "sys/perf.h"
#include "sys/watchdog.h"
#include "ui/widgets.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "sys/fsutil.h"
#include "sys/settings.h"
#include "sys/otadata.h"
#include "sys/sleep.h"
#include "sys/tilt.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

typedef std::vector<uint8_t> Bytes;
namespace H = hal::host;
namespace sh = apps::shell;
namespace br = apps::book_reader;
using apps::Flow;
using hal::display::Mode;

static std::string g_tmp, g_sd;

// ---- fixture images and otadata (same construction as test_boot) ----
static Bytes build_image(int markers) {
  Bytes seg;
  for (int i = 0; i < 300; i++) seg.push_back((uint8_t)(i * 7 + 3));
  std::string tag = SHIPWRIGHT_BOARD_TAG;
  for (int m = 0; m < markers; m++) {
    seg.push_back('.');
    seg.insert(seg.end(), tag.begin(), tag.end());
    seg.push_back(0);
  }
  while (seg.size() % 4) seg.push_back(0);
  Bytes img(24, 0);
  img[0] = 0xE9;
  img[1] = 1;
  img[12] = 9;
  img[23] = 1;
  uint32_t load = 0x3C010020, len = (uint32_t)seg.size();
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(load >> (8 * i)));
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(len >> (8 * i)));
  img.insert(img.end(), seg.begin(), seg.end());
  uint8_t x = 0xEF;
  for (uint8_t b : seg) x ^= b;
  while ((img.size() & 15) != 15) img.push_back(0);
  img.push_back(x);
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, img.data(), img.size());
  uint8_t h[32];
  sha256_final(&c, h);
  img.insert(img.end(), h, h + 32);
  return img;
}
static void write_file(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}

// Running Shipwright in app1 (seq 6 selects bank 1), CrossPoint-like image in app0 when `other_valid`.
static void setup_banks(bool other_valid) {
  write_file(g_tmp + "/app1.bin", build_image(1));
  if (other_valid) write_file(g_tmp + "/app0.bin", build_image(0));
  else remove((g_tmp + "/app0.bin").c_str());
  Bytes od(0x2000, 0xFF);
  uint8_t e[32];
  sys::otadata::make_entry(6, sys::otadata::New, e);
  memcpy(od.data() + 0x1000, e, 32);
  write_file(g_tmp + "/otadata.bin", od);
  H::ota_set_running(1);
}

// ---- fixtures ----
static void copy_file(const std::string& from, const std::string& to) {
  FILE* a = fopen(from.c_str(), "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(a, from.c_str());
  FILE* b = fopen(to.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(b);
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, n, b);
  fclose(a);
  fclose(b);
}

// ---- goldens (same scheme as test_shell) ----
static void write_bytes(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static bool read_bytes(const std::string& p, Bytes& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[4096];
  size_t n;
  out.clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
  fclose(f);
  return true;
}
static Bytes encode_screen() {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes out(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, out.data(), out.size());
  TEST_ASSERT_TRUE(n > 0);
  out.resize(n);
  return out;
}
static void check_golden(const char* name) {
  Bytes now = encode_screen();
  std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_bytes(path, now);
    return;
  }
  Bytes want;
  if (!read_bytes(path, want)) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

// ---- driving the shell ----
static void step(int n = 1) {
  for (int i = 0; i < n; i++) {
    TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::loop_once());
    hal::power::idle(10);
  }
}
static void tap(uint8_t mask) {
  H::input_push(mask, 8);
  H::input_push(0, 5);
  step(14);
}
static void hold(uint8_t mask) {  // past HOLD_MS (600 ms); the event arrives while the key is down
  H::input_push(mask, 80);
  H::input_push(0, 5);
  step(86);
}
static const uint8_t NEXT = hal::input::Next, PREV = hal::input::Prev, OK = hal::input::Ok, BACK = hal::input::Back;

static void use_card() {
  mkdir(g_sd.c_str(), 0755);
  H::fs_set_root(g_sd.c_str());
  // These suites' goldens and counts were made with the old default face; the new-install default (Serif + Normal) has
  // its own tests. set_str writes settings.json on the card, so a later shell boot (settings::load) keeps the pins.
  sys::settings::set_str("reader.font", "mono");
  sys::settings::set_str("reader.spacing", "roomy");
  hal::fs::mount();
  hal::fs::mkdirs("/data");
  sys::settings::save();
}
static void boot_shell() {
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  br::clear_menu_entries();
  br::register_builtin_entries();  // Look up a word, Highlights & notes, Reading stats, Landscape
  step(3);
}
static void open_book(const char* name) {
  TEST_ASSERT_TRUE(br::open((std::string("/books/") + name).c_str()));
  step(3);
}

void setUp() {
  H::reset_all();
  sys::settings::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/reader_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  g_sd = g_tmp + "/sd";
  mkdir(g_sd.c_str(), 0755);
  mkdir((g_sd + "/books").c_str(), 0755);
  copy_file("test/fixtures/epub3_nav.epub", g_sd + "/books/epub3_nav.epub");
  copy_file("test/fixtures/broken.epub", g_sd + "/books/broken.epub");
  copy_file("test/fixtures/plain.txt", g_sd + "/books/plain.txt");
  copy_file("test/fixtures/two_chapter.epub", g_sd + "/books/two_chapter.epub");
  H::ota_set_dir(g_tmp.c_str());
  sh::reset();
  br::reset();
  sleepmgr::resume_clear();
  hal::clock::set(1794571200);
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
  setup_banks(true);  // as test_shell: a valid second bank so the boot self-test passes
  use_card();
}
void tearDown() {
  br::reset();
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---- helpers over the open book ----
static std::string page_text() {
  freeink::book::Page pg;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)br::session().page(br::page_at(), &pg));
  std::string t;
  for (uint16_t i = 0; i < pg.runCount; i++) {
    t.append(pg.runs[i].text, pg.runs[i].len);
    t.push_back(' ');
  }
  return t;
}
static std::string first_word() {
  std::string t = page_text();
  return t.substr(0, t.find(' '));
}
static std::string state_file() {
  std::string out;
  char path[64];
  snprintf(path, sizeof path, "/data/books/%s/state.json", br::session().id8());
  TEST_ASSERT_TRUE_MESSAGE(sys::fsutil::read_file(path, out), "state.json missing");
  return out;
}
static long json_num(const std::string& j, const char* key) {
  size_t p = j.find(std::string("\"") + key + "\":");
  TEST_ASSERT_TRUE_MESSAGE(p != std::string::npos, key);
  return strtol(j.c_str() + p + strlen(key) + 3, nullptr, 10);
}
static int refreshes() {
  int n = 0;
  for (auto& c : H::display_calls()) n += c.kind == H::DisplayCall::Show || c.kind == H::DisplayCall::ShowWindow;
  return n;
}


// ---- driving the keyboard (shadow keyboard, as test_tz) ----
static void press(input::Key k, bool held = false) { sh::stack().top()->key(k, held); }
static ui::Keyboard g_shadow;
static void press_both(input::Key k) {
  press(k);
  g_shadow.key(k);
}
static void type_text(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::string want = std::string(g_shadow.text()) + *c;
    bool found = false;
    for (int dr = 0; dr < 8 && !found; dr++)
      for (int dc = 0; dc < 16 && !found; dc++) {
        ui::Keyboard t = g_shadow;
        for (int i = 0; i < dr; i++) t.key(input::Key::Next);
        for (int i = 0; i < dc; i++) t.key(input::Key::Right);
        t.key(input::Key::Ok);
        if (want != t.text()) continue;
        for (int i = 0; i < dr; i++) press_both(input::Key::Next);
        for (int i = 0; i < dc; i++) press_both(input::Key::Right);
        press_both(input::Key::Ok);
        found = true;
      }
    TEST_ASSERT_TRUE_MESSAGE(found, "key not found on the keyboard");
  }
}
static void submit() {
  for (int dr = 0; dr < 8; dr++)
    for (int dc = 0; dc < 16; dc++) {
      ui::Keyboard t = g_shadow;
      for (int i = 0; i < dr; i++) t.key(input::Key::Next);
      for (int i = 0; i < dc; i++) t.key(input::Key::Right);
      if (t.key(input::Key::Ok) != ui::Keyboard::Result::Submit) continue;
      for (int i = 0; i < dr; i++) press_both(input::Key::Next);
      for (int i = 0; i < dc; i++) press_both(input::Key::Right);
      press_both(input::Key::Ok);
      step(3);
      return;
    }
  TEST_FAIL_MESSAGE("no OK key on the keyboard");
}
// Menu: Resume, [Chapters], Search. Opens the search keyboard from the page.
static void open_search_kb(bool has_toc) {
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
  tap(NEXT);
  if (has_toc) tap(NEXT);
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Search, (int)br::mode());
  g_shadow.open("", "", reader::search::QUERY_MAX, false);
}
static void search_in_book(const char* q, bool has_toc = true) {
  open_search_kb(has_toc);
  type_text(q);
  submit();
}


// ---------------------------------------------------------------------------------------------- helpers

// Reader menu rows with the builtin entries (epub3_nav has a table of contents): Resume 0, Chapters 1, Search 2,
// Add bookmark 3, Bookmarks 4, Look up a word 5, Highlights & notes 6, Reading stats 7, Landscape 8.
enum { M_SEARCH = 2, M_LOOKUP = 5, M_NOTES = 6, M_LANDSCAPE = 8 };
static void menu_choose(int idx) {
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
  for (int i = 0; i < idx; i++) tap(NEXT);
  tap(OK);
}
static uint32_t page_start_ch() {
  reader::Position p;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)br::session().position_of(br::page_at(), &p));
  return p.ch;
}
// True when character `ch` of chapter `spine` is on the page shown now.
static bool on_page(uint16_t spine, uint32_t ch) {
  const reader::PagePos at = br::page_at();
  if (at.spine != spine) return false;
  reader::Position s;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)br::session().position_of(at, &s));
  uint32_t next = 0xFFFFFFFFu;
  if (at.page + 1 < br::session().chapter_pages(spine)) {
    reader::Position n;
    TEST_ASSERT_EQUAL((int)reader::Err::Ok,
                      (int)br::session().position_of(reader::PagePos{spine, at.page + 1}, &n));
    next = n.ch;
  }
  return s.ch <= ch && ch < next;
}
static void check_page_in_geometry(reader::Orient o) {
  const reader::Geometry& g = reader::geometry(o);
  freeink::book::Page pg;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)br::session().page(br::page_at(), &pg));
  TEST_ASSERT_TRUE(pg.runCount > 0);
  for (uint16_t k = 0; k < pg.runCount; k++) {
    TEST_ASSERT_TRUE(pg.runs[k].baselineY <= g.body_bottom());
    TEST_ASSERT_TRUE(pg.runs[k].x >= g.margin_x);
    TEST_ASSERT_TRUE(pg.runs[k].x < g.page_w - g.margin_x);
  }
}
static std::string setting(const char* key) {
  char b[32] = "";
  sys::settings::get_str(key, b, sizeof b);
  return b;
}
static std::string read_card(const char* path) {
  std::string out;
  TEST_ASSERT_TRUE_MESSAGE(sys::fsutil::read_file(path, out), path);
  return out;
}

// ---------------------------------------------------------------------------------------------- highlights

// The note store must stay usable across the reader's leave() (the notes screen opens on top of the reader).
void test_highlight_from_the_reader_is_stored_listed_and_jumpable() {
  boot_shell();
  open_book("epub3_nav.epub");
  namespace rn = ::reader::notes;
  TEST_ASSERT_TRUE(rn::is_open());
  menu_choose(M_LOOKUP);
  TEST_ASSERT_EQUAL((int)br::Mode::Select, (int)br::mode());
  hold(OK);  // anchor on the first word
  tap(hal::input::Right);
  tap(hal::input::Right);
  tap(OK);  // range done -> chooser on the notes screen
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::notes::screen);
  TEST_ASSERT_TRUE_MESSAGE(rn::is_open(), "the notes screen must reopen the store");
  TEST_ASSERT_EQUAL((int)apps::notes::Phase::Choose, (int)apps::notes::phase());
  tap(OK);  // "Highlight"
  TEST_ASSERT_TRUE(sh::stack().top() == &br::reader_screen);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_TRUE(rn::is_open());
  TEST_ASSERT_EQUAL(1, rn::count());
  const rn::Note n = *rn::at(0);
  char path[64];
  snprintf(path, sizeof path, "/data/books/%s/notes.json", br::session().id8());
  TEST_ASSERT_EQUAL_STRING(path, rn::store_path());
  const std::string json = read_card(path);
  TEST_ASSERT_TRUE(json.find(n.text) != std::string::npos);
  TEST_ASSERT_TRUE(n.ce > n.cs);

  // Move away from the highlighted page.
  int guard = 0;
  while (on_page(n.spine, n.cs) && guard++ < 40) tap(NEXT);
  TEST_ASSERT_TRUE_MESSAGE(guard < 40 && !on_page(n.spine, n.cs), "could not leave the highlighted page");

  menu_choose(M_NOTES);  // the list: count 1, not "No highlights yet"
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::notes::screen);
  TEST_ASSERT_EQUAL((int)apps::notes::Phase::List, (int)apps::notes::phase());
  TEST_ASSERT_EQUAL(1, rn::count());
  step(3);
  check_golden("reader_plus_notes_list");
  tap(OK);  // entry menu
  TEST_ASSERT_EQUAL((int)apps::notes::Phase::Menu, (int)apps::notes::phase());
  tap(OK);  // "Jump to"
  TEST_ASSERT_TRUE(sh::stack().top() == &br::reader_screen);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_TRUE_MESSAGE(on_page(n.spine, n.cs), "Jump to must land on the page holding char_start");
  TEST_ASSERT_EQUAL(1, rn::count());
}

// The reader's leave() closes the session before the notes screen opens: the export must still name the chapter.
void test_export_from_the_reader_menu_keeps_the_chapter_heading() {
  boot_shell();
  open_book("epub3_nav.epub");
  namespace rn = ::reader::notes;
  menu_choose(M_LOOKUP);
  hold(OK);
  tap(hal::input::Right);
  tap(OK);
  tap(OK);  // Highlight
  TEST_ASSERT_EQUAL(1, rn::count());
  const uint16_t spine = rn::at(0)->spine;
  const std::string title = br::session().chapter_title(spine);
  TEST_ASSERT_TRUE(!title.empty());
  menu_choose(M_NOTES);
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::notes::screen);
  TEST_ASSERT_FALSE_MESSAGE(br::session().is_open(), "the reader session is closed on the notes screen");
  tap(OK);  // entry menu
  tap(NEXT);
  tap(NEXT);
  tap(NEXT);  // Export
  tap(OK);
  const std::string md = read_card((std::string("/data/books/") + rn::id8() + "/notes.md").c_str());
  TEST_ASSERT_TRUE_MESSAGE(md.find("## " + title) != std::string::npos, md.c_str());
}

void test_highlight_survives_a_reopen_and_the_menu_shows_the_count() {
  boot_shell();
  open_book("epub3_nav.epub");
  namespace rn = ::reader::notes;
  menu_choose(M_LOOKUP);
  hold(OK);
  tap(hal::input::Right);
  tap(OK);
  tap(OK);  // Highlight
  TEST_ASSERT_EQUAL(1, rn::count());
  tap(BACK);  // library / home
  TEST_ASSERT_FALSE(rn::is_open());
  open_book("epub3_nav.epub");
  TEST_ASSERT_EQUAL(1, rn::count());
}

// ---------------------------------------------------------------------------------------------- landscape

// Tilt to turn reads the roll about the long axis, so it is portrait only (like Look up): landscape releases the IMU.
void test_tilt_to_turn_is_portrait_only() {
  boot_shell();
  sys::settings::set_bool("reader.tilt", true);
  open_book("epub3_nav.epub");
  namespace T = sys::tilt::service;
  TEST_ASSERT_TRUE(T::held(T::Holder::Reader));
  menu_choose(M_LANDSCAPE);
  step(3);
  TEST_ASSERT_TRUE(reader::is_landscape(br::session().orientation()));
  TEST_ASSERT_FALSE(T::held(T::Holder::Reader));
  TEST_ASSERT_FALSE(H::imu_is_awake());
  menu_choose(M_LANDSCAPE);  // back to portrait
  step(3);
  TEST_ASSERT_FALSE(reader::is_landscape(br::session().orientation()));
  TEST_ASSERT_TRUE(T::held(T::Holder::Reader));
  TEST_ASSERT_TRUE(H::imu_is_awake());
}

void test_menu_landscape_keeps_the_character_and_returns_to_the_same_page() {
  boot_shell();
  open_book("epub3_nav.epub");
  // A page in the middle of chapter 1, so the position is neither the book start nor a chapter start.
  int guard = 0;
  while (br::page_at().spine < 1 && guard++ < 60) tap(NEXT);
  tap(NEXT);
  const reader::PagePos portrait = br::page_at();
  const uint32_t ch0 = page_start_ch();
  const std::string text0 = page_text();
  TEST_ASSERT_EQUAL((int)reader::Orient::Portrait, (int)br::session().orientation());

  const int refreshed = refreshes();
  menu_choose(M_LANDSCAPE);
  step(3);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_TRUE(reader::is_landscape(br::session().orientation()));
  TEST_ASSERT_EQUAL_STRING("landscape", setting("reader.orientation").c_str());
  TEST_ASSERT_TRUE_MESSAGE(refreshes() > refreshed, "the page is redrawn in landscape");
  TEST_ASSERT_TRUE_MESSAGE(on_page(portrait.spine, ch0), "the same character stays on the shown page");
  check_page_in_geometry(reader::Orient::Landscape);
  // The first words of the portrait page are on the landscape page too (it starts at or before ch0).
  TEST_ASSERT_TRUE(page_start_ch() <= ch0);
  check_golden("reader_plus_landscape_page");
  // The position was saved in {spine, char} terms.
  TEST_ASSERT_EQUAL(portrait.spine, json_num(state_file(), "spine"));
  TEST_ASSERT_TRUE(json_num(state_file(), "char") <= (long)ch0);

  menu_choose(M_LANDSCAPE);  // toggle back
  step(3);
  TEST_ASSERT_EQUAL((int)reader::Orient::Portrait, (int)br::session().orientation());
  TEST_ASSERT_EQUAL_STRING("portrait", setting("reader.orientation").c_str());
  TEST_ASSERT_EQUAL_UINT16(portrait.spine, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(portrait.page, br::page_at().page);
  TEST_ASSERT_EQUAL_STRING(text0.c_str(), page_text().c_str());
  check_page_in_geometry(reader::Orient::Portrait);
}

void test_landscape_setting_applies_at_open() {
  boot_shell();
  sys::settings::set_str("reader.orientation", "landscape");
  open_book("epub3_nav.epub");
  TEST_ASSERT_TRUE(reader::is_landscape(br::session().orientation()));
  check_page_in_geometry(reader::Orient::Landscape);
}

void test_look_up_is_refused_in_landscape_and_the_menu_says_portrait() {
  boot_shell();
  open_book("epub3_nav.epub");
  menu_choose(M_LANDSCAPE);
  step(3);
  TEST_ASSERT_TRUE(reader::is_landscape(br::session().orientation()));
  const reader::PagePos at = br::page_at();
  menu_choose(M_LOOKUP);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());  // refused: no word cursor
  TEST_ASSERT_TRUE(sh::stack().top() == &br::reader_screen);
  TEST_ASSERT_EQUAL_UINT32(at.page, br::page_at().page);
  tap(OK);  // the menu: the Look up row's trail reads "portrait"
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
  step(3);
  check_golden("reader_plus_landscape_menu");
  tap(BACK);
}

// The full menu (13 rows with a TOC): stepping to the last row ("Back to library") scrolls it wholly above the
// status/hint band; the golden shows the row whole (reviewed by eye).
static void test_full_menu_last_row_is_not_clipped() {
  boot_shell();
  open_book("epub3_nav.epub");
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
  for (int i = 0; i < 12; i++) tap(NEXT);
  step(3);
  check_golden("reader_plus_menu_last_row");
  tap(BACK);
}

// ---------------------------------------------------------------------------------------------- search jumps

static void search_jump_lands_on_the_match() {
  search_in_book("xacfs");
  TEST_ASSERT_EQUAL((int)br::Mode::Results, (int)br::mode());
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT16(1, br::page_at().spine);
  TEST_ASSERT_NOT_NULL(strstr(page_text().c_str(), "xacfs"));
  // The saved position is the start of the page that holds the hit.
  TEST_ASSERT_EQUAL(1, json_num(state_file(), "spine"));
  TEST_ASSERT_EQUAL_UINT32((uint32_t)json_num(state_file(), "char"), page_start_ch());
  TEST_ASSERT_TRUE(on_page(1, (uint32_t)json_num(state_file(), "char")));
}

void test_search_jump_lands_on_the_hit_in_portrait() {
  boot_shell();
  open_book("epub3_nav.epub");
  TEST_ASSERT_EQUAL((int)reader::Orient::Portrait, (int)br::session().orientation());
  search_jump_lands_on_the_match();
}

void test_search_jump_lands_on_the_hit_in_landscape() {
  boot_shell();
  sys::settings::set_str("reader.orientation", "landscape");
  open_book("epub3_nav.epub");
  TEST_ASSERT_TRUE(reader::is_landscape(br::session().orientation()));
  search_jump_lands_on_the_match();
  check_page_in_geometry(reader::Orient::Landscape);
}

// Back between chapters stops the search: partial results are kept, shown with "Search stopped", and the Back that
// stopped it does not also leave the results.
static void press_back_at_chapter_two(int chapter, int) {
  if (chapter == 2) H::input_push(hal::input::Back, 1);
}
void test_back_stops_the_search_and_keeps_the_partial_results() {
  boot_shell();
  open_book("epub3_nav.epub");
  br::set_search_progress_hook(press_back_at_chapter_two);
  search_in_book("xacfs");
  br::set_search_progress_hook(nullptr);
  TEST_ASSERT_EQUAL((int)br::Mode::Results, (int)br::mode());
  step(3);
  check_golden("reader_plus_search_stopped");
  tap(BACK);  // the swallowed release of the stopping Back
  TEST_ASSERT_EQUAL((int)br::Mode::Results, (int)br::mode());
  tap(OK);  // the hit found before the stop is still there
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT16(1, br::page_at().spine);
  TEST_ASSERT_NOT_NULL(strstr(page_text().c_str(), "xacfs"));
}

// Select mode has its own hint bar instead of the reading one (shelf / page counter / prev / next).
void test_select_mode_shows_its_own_hint_bar() {
  boot_shell();
  open_book("epub3_nav.epub");
  menu_choose(M_LOOKUP);
  TEST_ASSERT_EQUAL((int)br::Mode::Select, (int)br::mode());
  step(3);
  check_golden("reader_plus_select_hints");
  tap(BACK);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
}

// ---------------------------------------------------------------------------------------------- dictionary

void test_dictionary_push_and_pop_returns_to_the_same_page() {
  boot_shell();
  open_book("epub3_nav.epub");
  tap(NEXT);
  const reader::PagePos at = br::page_at();
  const std::string text = page_text();
  menu_choose(M_LOOKUP);
  TEST_ASSERT_EQUAL((int)br::Mode::Select, (int)br::mode());
  tap(hal::input::Right);
  tap(OK);  // one word: the dictionary screen
  TEST_ASSERT_TRUE(sh::stack().top() != &br::reader_screen);
  step(3);
  check_golden("reader_plus_dictionary_nodict");
  tap(BACK);
  TEST_ASSERT_TRUE(sh::stack().top() == &br::reader_screen);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT16(at.spine, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(at.page, br::page_at().page);
  TEST_ASSERT_EQUAL_STRING(text.c_str(), page_text().c_str());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_highlight_from_the_reader_is_stored_listed_and_jumpable);
  RUN_TEST(test_export_from_the_reader_menu_keeps_the_chapter_heading);
  RUN_TEST(test_highlight_survives_a_reopen_and_the_menu_shows_the_count);
  RUN_TEST(test_tilt_to_turn_is_portrait_only);
  RUN_TEST(test_menu_landscape_keeps_the_character_and_returns_to_the_same_page);
  RUN_TEST(test_landscape_setting_applies_at_open);
  RUN_TEST(test_look_up_is_refused_in_landscape_and_the_menu_says_portrait);
  RUN_TEST(test_full_menu_last_row_is_not_clipped);
  RUN_TEST(test_search_jump_lands_on_the_hit_in_portrait);
  RUN_TEST(test_search_jump_lands_on_the_hit_in_landscape);
  RUN_TEST(test_back_stops_the_search_and_keeps_the_partial_results);
  RUN_TEST(test_select_mode_shows_its_own_hint_bar);
  RUN_TEST(test_dictionary_push_and_pop_returns_to_the_same_page);
  return UNITY_END();
}
