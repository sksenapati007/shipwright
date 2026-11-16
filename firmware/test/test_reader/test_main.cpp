// test_reader (Phase 3, task 3D): the reader app through the shell loop on the host HAL with a fixture card.
// Open gives cover then page 1; next/prev across a chapter boundary; menu to chapters jumps; bookmarks add, list,
// jump, delete; size and justify keep the position; relaunch resumes at {spine, char}; Clean every clean_every pages;
// progress written atomically on every page turn. Goldens: test/golden/reader_*.png (UPDATE_GOLDEN=1 rewrites).
#include <math.h>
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
  br::clear_menu_entries();  // these suites test the base menu; shell::boot registers the Reader+ rows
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
  copy_file("test/test_reader/cover_book.epub", g_sd + "/books/cover_book.epub");
  copy_file("test/fixtures/epub3_nav.epub", g_sd + "/books/epub3_nav.epub");
  copy_file("test/fixtures/broken.epub", g_sd + "/books/broken.epub");
  copy_file("test/fixtures/plain.txt", g_sd + "/books/plain.txt");
  copy_file("test/fixtures/big_chapter.epub", g_sd + "/books/big_chapter.epub");
  copy_file("test/fixtures/missing_chapter.epub", g_sd + "/books/missing_chapter.epub");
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

// ---------------------------------------------------------------------------------------------- tests

void test_open_gives_cover_then_page_one() {
  boot_shell();
  H::display_clear_calls();
  TEST_ASSERT_TRUE(br::open("/books/cover_book.epub"));
  sh::loop_once();  // not yet drawn: enter() ran inside open(); the cover is already on the panel
  TEST_ASSERT_TRUE(sh::stack().top() == &br::reader_screen);
  const auto& c = H::display_calls();
  TEST_ASSERT_TRUE_MESSAGE(!c.empty(), "the cover must be shown while the book opens");
  size_t first_show = 0;
  while (first_show < c.size() && c[first_show].kind != H::DisplayCall::Show) first_show++;
  TEST_ASSERT_TRUE(first_show < c.size());
  TEST_ASSERT_EQUAL((int)Mode::Clean, (int)c[first_show].mode);
  step(3);
  TEST_ASSERT_TRUE_MESSAGE(refreshes() >= 2, "cover refresh then page 1 refresh");
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT16(0, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(0, br::page_at().page);
  check_golden("reader_page1");
}

void test_cover_screen_golden() {
  boot_shell();
  TEST_ASSERT_TRUE(br::open("/books/cover_book.epub"));
  // The cover is on the panel buffer right after enter(): nothing has drawn over it yet.
  check_golden("reader_cover");
}

void test_second_open_skips_cover() {
  boot_shell();
  open_book("cover_book.epub");
  tap(NEXT);
  tap(BACK);  // library (home here)
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  H::display_clear_calls();
  TEST_ASSERT_TRUE(br::open("/books/cover_book.epub"));
  for (auto& c : H::display_calls()) TEST_ASSERT_FALSE_MESSAGE(c.kind == H::DisplayCall::Show, "no cover on reopen");
  step(3);
  TEST_ASSERT_EQUAL_UINT32(1, br::page_at().page);
}

void test_next_prev_across_a_chapter_boundary() {
  boot_shell();
  open_book("cover_book.epub");
  int guard = 0;
  while (br::page_at().spine == 0 && guard++ < 60) tap(NEXT);
  TEST_ASSERT_TRUE_MESSAGE(guard < 60, "never left chapter 0");
  TEST_ASSERT_EQUAL_UINT16(1, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(0, br::page_at().page);
  tap(PREV);
  TEST_ASSERT_EQUAL_UINT16(0, br::page_at().spine);
  TEST_ASSERT_TRUE(br::page_at().page > 0);  // last page of chapter 0
  tap(hal::input::Right);
  TEST_ASSERT_EQUAL_UINT16(1, br::page_at().spine);
  tap(hal::input::Left);
  TEST_ASSERT_EQUAL_UINT16(0, br::page_at().spine);
  // Start of the book: Prev does nothing.
  for (int i = 0; i < 20; i++) tap(PREV);
  TEST_ASSERT_EQUAL_UINT16(0, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(0, br::page_at().page);
}

void test_menu_golden_and_chapters_jump() {
  boot_shell();
  open_book("cover_book.epub");
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
  check_golden("reader_menu");
  tap(NEXT);  // Chapters
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Chapters, (int)br::mode());
  check_golden("reader_chapters");
  tap(NEXT);  // Second Leg
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT16(1, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(0, br::page_at().page);
  // Back in the menu, Back returns to the page.
  tap(OK);
  tap(BACK);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
}

void test_bookmarks_add_list_jump_delete() {
  boot_shell();
  open_book("cover_book.epub");
  tap(NEXT);
  tap(NEXT);
  const std::string w2 = first_word();
  const reader::PagePos p2 = br::page_at();
  tap(OK);
  tap(NEXT);
  tap(NEXT);
  tap(NEXT);  // Add bookmark (Resume, Chapters, Search, Add)
  tap(OK);
  TEST_ASSERT_EQUAL(1, br::mark_count());
  tap(OK);  // adding the same page again does not duplicate
  TEST_ASSERT_EQUAL(1, br::mark_count());
  tap(BACK);
  for (int i = 0; i < 2; i++) tap(NEXT);
  tap(OK);
  tap(NEXT);
  tap(NEXT);
  tap(NEXT);
  tap(OK);  // second bookmark
  TEST_ASSERT_EQUAL(2, br::mark_count());
  const std::string js = state_file();
  TEST_ASSERT_NOT_NULL(strstr(js.c_str(), "\"marks\":[{"));
  tap(NEXT);  // Bookmarks
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Marks, (int)br::mode());
  check_golden("reader_marks");
  tap(OK);  // first bookmark: back to page 3 of chapter 0
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT16(p2.spine, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(p2.page, br::page_at().page);
  TEST_ASSERT_EQUAL_STRING(w2.c_str(), first_word().c_str());
  // Delete the second bookmark with a long Ok.
  tap(OK);
  for (int i = 0; i < 4; i++) tap(NEXT);  // Bookmarks
  tap(OK);
  tap(NEXT);  // second row
  hold(OK);
  TEST_ASSERT_EQUAL(1, br::mark_count());
  TEST_ASSERT_EQUAL((int)br::Mode::Marks, (int)br::mode());
  const std::string js2 = state_file();
  TEST_ASSERT_NULL_MESSAGE(strstr(js2.c_str(), "},{\"spine\""), "deleted mark gone from state.json");
  hold(OK);  // the last remaining one
  TEST_ASSERT_EQUAL(0, br::mark_count());
  check_golden("reader_marks_empty");
}

void test_bookmarks_survive_relaunch() {
  boot_shell();
  open_book("cover_book.epub");
  tap(NEXT);
  tap(OK);
  tap(NEXT);
  tap(NEXT);
  tap(NEXT);  // Add bookmark (Resume, Chapters, Search, Add)
  tap(OK);
  TEST_ASSERT_EQUAL(1, br::mark_count());
  tap(BACK);
  tap(BACK);  // leave the reader
  sh::reset();
  br::reset();
  use_card();
  boot_shell();
  open_book("cover_book.epub");
  TEST_ASSERT_EQUAL(1, br::mark_count());
}

void test_size_and_justify_keep_position() {
  boot_shell();
  open_book("cover_book.epub");
  tap(NEXT);
  tap(NEXT);
  const std::string word = first_word();
  for (int size = 0; size < ::reader::NUM_TEXT_SIZES; size++) {
    tap(OK);
    tap(NEXT);
    tap(NEXT);
    tap(NEXT);
    tap(NEXT);
    tap(NEXT);  // Text size
    tap(OK);
    TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
    tap(BACK);
    TEST_ASSERT_TRUE_MESSAGE(page_text().find(word) != std::string::npos, "same text after a size change");
  }
  TEST_ASSERT_EQUAL(1, br::session().size_index());  // NUM_TEXT_SIZES steps wrap to where it started
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("text.size"));
  tap(OK);
  for (int i = 0; i < 5; i++) tap(NEXT);
  tap(OK);  // Text size once more
  tap(NEXT);  // Justify
  tap(OK);
  TEST_ASSERT_FALSE(br::session().justify());
  TEST_ASSERT_FALSE(sys::settings::get_bool("text.justify"));
  tap(BACK);
  TEST_ASSERT_TRUE(page_text().find(word) != std::string::npos);
  // The change is persisted on the card.
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  TEST_ASSERT_FALSE(sys::settings::get_bool("text.justify"));
  TEST_ASSERT_EQUAL(2, sys::settings::get_int("text.size"));
}

// Settings reader.font / reader.spacing apply at open; the saved {spine, char} position survives a reopen in any style.
void test_font_and_spacing_settings_apply_and_keep_position() {
  boot_shell();
  open_book("epub3_nav.epub");
  for (int i = 0; i < 4; i++) tap(NEXT);
  const std::string word = first_word();
  tap(BACK);
  TEST_ASSERT_TRUE(sh::stack().top() != &br::reader_screen);
  for (int style = 1; style < 4; style++) {
    sys::settings::set_str("reader.font", (style & 1) ? "mono" : "serif");
    sys::settings::set_str("reader.spacing", (style & 2) ? "roomy" : "normal");
    open_book("epub3_nav.epub");
    TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
    TEST_ASSERT_EQUAL((style & 1) != 0, br::session().mono());
    TEST_ASSERT_EQUAL((style & 2) != 0, br::session().roomy());
    TEST_ASSERT_TRUE_MESSAGE(page_text().find(word) != std::string::npos, "same text after a font/spacing change");
    if (style == 3) {
      check_golden("reader_page_mono_roomy");
      TEST_ASSERT_TRUE(state_file().find("\"author\":") != std::string::npos);
    }
    tap(BACK);
  }
}

// Settings > Text size writes text.size; the next book open uses it (and shows the name in the reader menu).
void test_settings_text_size_applies_to_the_next_book_open() {
  boot_shell();
  open_book("epub3_nav.epub");
  TEST_ASSERT_EQUAL(1, br::session().size_index());
  tap(BACK);
  sh::push(&sh::settings_screen);
  for (int i = 0; i < 9; i++) tap(NEXT);  // Text size row
  tap(OK);
  tap(OK);  // Medium -> Large -> Extra large
  TEST_ASSERT_EQUAL(3, sys::settings::get_int("text.size"));
  tap(BACK);
  open_book("epub3_nav.epub");
  TEST_ASSERT_EQUAL(3, br::session().size_index());
}

void test_fresh_boot_reader_uses_the_face_settings_shows() {
  hal::fs::remove(sys::settings::PATH);  // a new install: no settings.json (the suite pins the old face for its goldens)
  boot_shell();
  char font[16], sp[16];
  sys::settings::get_str("reader.font", font, sizeof font);  // what the Settings row shows for an unset key
  sys::settings::get_str("reader.spacing", sp, sizeof sp);
  TEST_ASSERT_EQUAL_STRING("serif", font);
  TEST_ASSERT_EQUAL_STRING("normal", sp);
  open_book("epub3_nav.epub");
  TEST_ASSERT_FALSE_MESSAGE(br::session().mono(), "reader face must match the Settings default (Serif)");
  TEST_ASSERT_FALSE_MESSAGE(br::session().roomy(), "reader spacing must match the Settings default (Normal)");
  check_golden("reader_page_default_serif_normal");
}

// Text size Huge (42 px, owner session 1): the page lays out and nothing is clipped (judge the golden by eye).
void test_huge_text_size_page() {
  hal::fs::remove(sys::settings::PATH);
  boot_shell();
  sys::settings::set_int("text.size", 4);
  open_book("epub3_nav.epub");
  TEST_ASSERT_EQUAL(4, br::session().size_index());
  check_golden("reader_page_huge");
}

void test_relaunch_resumes_at_spine_and_char() {
  boot_shell();
  open_book("epub3_nav.epub");
  for (int i = 0; i < 9; i++) tap(NEXT);
  const reader::PagePos at = br::page_at();
  const std::string word = first_word();
  const std::string js = state_file();
  const long spine = json_num(js, "spine"), ch = json_num(js, "char");
  TEST_ASSERT_EQUAL_UINT16(at.spine, (uint16_t)spine);
  TEST_ASSERT_TRUE(ch > 0 || at.page == 0);
  // "Kill": the shell and the reader forget everything; only the card remains.
  sh::reset();
  br::reset();
  use_card();
  boot_shell();
  H::display_clear_calls();
  open_book("epub3_nav.epub");
  TEST_ASSERT_EQUAL_UINT16(at.spine, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(at.page, br::page_at().page);
  TEST_ASSERT_EQUAL_STRING(word.c_str(), first_word().c_str());
  const std::string js2 = state_file();
  TEST_ASSERT_EQUAL(ch, json_num(js2, "char"));
}

// ---- sleep and wake (plan 2.6): the reader comes back on the same book at its saved page ----
static jmp_buf g_sleep_jmp;
static bool g_slept = false;
static void on_deep_sleep() {
  g_slept = true;
  longjmp(g_sleep_jmp, 1);
}
static bool run_until_sleep(int max_steps) {
  g_slept = false;
  H::power_set_deep_sleep_hook(on_deep_sleep);
  if (setjmp(g_sleep_jmp) == 0) {
    for (int i = 0; i < max_steps; i++) {
      sh::loop_once();
      hal::power::idle(10);
    }
  }
  H::power_set_deep_sleep_hook(nullptr);
  return g_slept;
}

void test_sleep_in_reader_wakes_back_into_the_book_at_the_saved_page() {
  boot_shell();
  open_book("epub3_nav.epub");
  for (int i = 0; i < 9; i++) tap(NEXT);
  const reader::PagePos at = br::page_at();
  const std::string word = first_word();
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE_MESSAGE(run_until_sleep(700), "short Power press never reached deep_sleep");
  uint32_t id = 0;
  int32_t arg = 0;
  TEST_ASSERT_TRUE(sleepmgr::resume_load(&id, &arg));
  TEST_ASSERT_EQUAL_UINT32(sh::kReader, id);
  TEST_ASSERT_TRUE(arg != 0);
  // Wake: a fresh boot with the card back; only the card and the resume slot survive.
  sh::reset();
  br::reset();
  use_card();
  setup_banks(true);
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  step(3);
  TEST_ASSERT_TRUE(sh::stack().top() == &br::reader_screen);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT16(at.spine, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(at.page, br::page_at().page);
  TEST_ASSERT_EQUAL_STRING(word.c_str(), first_word().c_str());
  check_golden("reader_resume");
  // the resume slot is spent, and Back leaves to Home
  TEST_ASSERT_FALSE(sleepmgr::resume_load(&id, &arg));
  tap(BACK);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_resume_with_a_missing_book_stays_on_home() {
  boot_shell();
  sleepmgr::resume_save(sh::kReader, 0x1234abcd);  // no such state file
  sh::reset();
  br::reset();
  use_card();
  setup_banks(true);
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  step(3);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_working_frame_before_uncached_chapter_and_size_change() {
  boot_shell();
  open_book("cover_book.epub");
  int guard = 0, crossing_shows = 0, normal_shows = 0;
  while (br::page_at().spine == 0 && guard++ < 60) {
    H::display_clear_calls();
    tap(NEXT);
    if (br::page_at().spine == 0) normal_shows = refreshes();
    else crossing_shows = refreshes();
  }
  TEST_ASSERT_TRUE_MESSAGE(guard < 60, "never left chapter 0");
  TEST_ASSERT_EQUAL_MESSAGE(1, normal_shows, "a cached page turn is one refresh");
  // The chapters of this book are small (under kWorkingFrameMinBytes): they lay out without the Working frame.
  TEST_ASSERT_EQUAL_MESSAGE(1, crossing_shows, "a small uncached chapter: no Working... frame");
}

// A big chapter (over 32 KB uncompressed) gets the Working frame before its layout, on open and on a size change.
void test_working_frame_for_a_big_chapter() {
  boot_shell();
  H::display_clear_calls();
  open_book("big_chapter.epub");
  TEST_ASSERT_TRUE_MESSAGE(br::session().chapters_built() > 0, "the chapter was laid out");
  // c0.xhtml is small, c1.xhtml is 312 KB: the turn into c1 shows Working... first, then the page.
  int guard = 0, crossing = 0;
  while (br::page_at().spine == 0 && guard++ < 60) {
    H::display_clear_calls();
    tap(NEXT);
    if (br::page_at().spine == 1) crossing = refreshes();
  }
  TEST_ASSERT_TRUE_MESSAGE(guard < 60, "never reached the big chapter");
  TEST_ASSERT_TRUE_MESSAGE(crossing >= 2, "Working... frame shown before the big chapter's page");
  // A text size change rebuilds the chapter under the new layout: Working... first, then the menu frame.
  tap(OK);
  for (int i = 0; i < 5; i++) tap(NEXT);  // Text size
  H::display_clear_calls();
  tap(OK);
  TEST_ASSERT_EQUAL(2, br::session().size_index());
  TEST_ASSERT_TRUE_MESSAGE(refreshes() >= 2, "Working... frame shown before the relayout");
}

// A chapter that fails: the page turn shows the error (Back leaves) and does not walk the rest of the book.
void test_a_failed_chapter_shows_an_error() {
  boot_shell();
  open_book("missing_chapter.epub");
  int guard = 0;
  while (br::mode() == br::Mode::Page && guard++ < 40) tap(NEXT);
  TEST_ASSERT_TRUE_MESSAGE(guard < 40, "the turn into the missing chapter ended in the error screen");
  TEST_ASSERT_TRUE(br::mode() == br::Mode::Error);
  TEST_ASSERT_EQUAL_UINT16(0, br::page_at().spine);
}

void test_progress_written_on_every_page_turn() {
  boot_shell();
  open_book("epub3_nav.epub");
  long last = json_num(state_file(), "char");
  TEST_ASSERT_EQUAL(0, last);
  for (int i = 0; i < 4; i++) {
    tap(NEXT);
    const std::string js = state_file();
    const long now = json_num(js, "char");
    TEST_ASSERT_TRUE_MESSAGE(now > last, "progress advanced with the page turn");
    last = now;
    TEST_ASSERT_NOT_NULL(strstr(js.c_str(), "\"title\":\"Nav Book\""));
    TEST_ASSERT_NOT_NULL(strstr(js.c_str(), "\"path\":\"/books/epub3_nav.epub\""));
  }
  // write_atomic leaves no temp file behind.
  char tmp[96];
  snprintf(tmp, sizeof tmp, "/data/books/%s/state.json.tmp", br::session().id8());
  TEST_ASSERT_FALSE(hal::fs::exists(tmp));
  // pct and updated are present
  const std::string js = state_file();
  TEST_ASSERT_TRUE(json_num(js, "updated") > 1794571000);
  TEST_ASSERT_TRUE(json_num(js, "pct") >= 0);
}

void test_clean_every_clean_every_pages() {
  boot_shell();
  sys::settings::set_int("disp.clean_every", 3);  // changed after boot: applies through Policy::set_config on open
  open_book("epub3_nav.epub");
  const size_t base = H::display_calls().size();
  const uint32_t built0 = br::session().chapters_built();
  const int turns = 12;
  for (int i = 0; i < turns; i++) tap(NEXT);
  int cleans = 0, shows = 0;
  std::string pattern;
  const auto& c = H::display_calls();
  for (size_t i = base; i < c.size(); i++) {
    if (c[i].kind == H::DisplayCall::Show) {
      shows++;
      const bool clean = c[i].mode == Mode::Clean;
      cleans += clean;
      pattern += clean ? 'C' : 'f';
    } else if (c[i].kind == H::DisplayCall::ShowWindow) {
      shows++;
      pattern += 'w';
    }
  }
  // The chapters here are small, so a turn into an uncached chapter adds no "Working..." refresh.
  (void)built0;
  TEST_ASSERT_EQUAL_MESSAGE(turns, shows, pattern.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(shows / 4, cleans, pattern.c_str());  // every 3 fast refreshes, the 4th is Clean
  for (size_t i = 3; i < pattern.size(); i += 4) TEST_ASSERT_EQUAL_MESSAGE('C', pattern[i], pattern.c_str());
}

void test_back_returns_to_library_and_frees_the_arenas() {
  boot_shell();
  const uint32_t free_before = hal::power::psram_free();
  open_book("cover_book.epub");
  TEST_ASSERT_TRUE_MESSAGE(hal::power::psram_free() < free_before, "arenas allocated while reading");
  tap(BACK);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  TEST_ASSERT_EQUAL_UINT32(free_before, hal::power::psram_free());
  TEST_ASSERT_FALSE(br::session().is_open());
}

void test_broken_book_shows_an_error_and_back_leaves() {
  boot_shell();
  const uint32_t free_before = hal::power::psram_free();
  open_book("broken.epub");
  TEST_ASSERT_TRUE(sh::stack().top() == &br::reader_screen);
  TEST_ASSERT_EQUAL((int)br::Mode::Error, (int)br::mode());
  check_golden("reader_error");
  tap(NEXT);  // nothing else does anything
  TEST_ASSERT_EQUAL((int)br::Mode::Error, (int)br::mode());
  tap(BACK);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  TEST_ASSERT_EQUAL_UINT32(free_before, hal::power::psram_free());
}

void test_txt_book_opens_and_pages() {
  boot_shell();
  open_book("plain.txt");
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_TRUE(br::session().is_text());
  tap(NEXT);
  TEST_ASSERT_EQUAL_UINT32(1, br::page_at().page);
  tap(OK);
  // A TXT has no chapters: Resume, Search, Add bookmark, Bookmarks, Text size, Justify, Back.
  tap(NEXT);
  tap(NEXT);
  tap(OK);  // Add bookmark (not Chapters)
  TEST_ASSERT_EQUAL(1, br::mark_count());
}

void test_corrupt_state_file_reads_as_never_opened() {
  boot_shell();
  open_book("cover_book.epub");
  tap(NEXT);
  tap(OK);
  tap(NEXT);
  tap(NEXT);
  tap(NEXT);
  tap(OK);
  TEST_ASSERT_EQUAL(1, br::mark_count());
  const std::string path = std::string("/data/books/") + br::session().id8() + "/state.json";
  tap(BACK);
  tap(BACK);  // leave the reader (its state is saved on the way out)
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  const std::string bad = "{\"spine\": 1, \"marks\": [{\"label\": ";
  TEST_ASSERT_TRUE(sys::fsutil::write_atomic(path.c_str(), bad.data(), bad.size()));
  H::display_clear_calls();
  open_book("cover_book.epub");
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL(0, br::mark_count());
  TEST_ASSERT_EQUAL_UINT16(0, br::page_at().spine);
  TEST_ASSERT_EQUAL_UINT32(0, br::page_at().page);
}

void test_missing_card_reports_cannot_open() {
  boot_shell();
  H::fs_set_root(nullptr);
  open_book("cover_book.epub");
  TEST_ASSERT_EQUAL((int)br::Mode::Error, (int)br::mode());
  tap(BACK);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

// ---- tilt to turn (phase 9.3) ----
namespace T = sys::tilt;
static void set_lat(float lat) {
  const float r = lat * 3.14159265f / 180.0f, p = 30 * 3.14159265f / 180.0f;
  H::imu_set_accel(sinf(r), cosf(r) * sinf(p), cosf(r) * cosf(p));
}
static void tilt_menu_on() {  // menu > Tilt to turn (after Justify), then back to the page
  tap(OK);
  tap(PREV);  // wraps to the last row (Back to library)
  tap(PREV);  // Tilt to turn
  tap(OK);
  tap(BACK);
}
void test_tilt_off_by_default_and_imu_not_held() {
  boot_shell();
  open_book("cover_book.epub");
  TEST_ASSERT_FALSE(sys::settings::get_bool("reader.tilt"));
  TEST_ASSERT_FALSE(T::service::held(T::service::Holder::Reader));
  TEST_ASSERT_FALSE(H::imu_is_awake());
}
void test_tilt_switch_on_holds_and_a_tilt_turns_one_page() {
  boot_shell();
  open_book("cover_book.epub");
  tilt_menu_on();
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_TRUE(sys::settings::get_bool("reader.tilt"));
  TEST_ASSERT_TRUE(T::service::held(T::service::Holder::Reader));
  TEST_ASSERT_TRUE(H::imu_is_awake());
  tap(OK);
  check_golden("reader_tilt_menu_on");
  tap(BACK);
  set_lat(0);
  step(60);
  const std::string w0 = first_word();
  const uint32_t pg0 = br::page_at().page;
  set_lat(40);
  step(60);
  TEST_ASSERT_EQUAL_UINT32(pg0 + 1, br::page_at().page);
  TEST_ASSERT_TRUE(first_word() != w0);
  step(200);  // the tilt is held: still one page
  TEST_ASSERT_EQUAL_UINT32(pg0 + 1, br::page_at().page);
  set_lat(0);
  step(100);
  set_lat(-40);
  step(60);
  TEST_ASSERT_EQUAL_UINT32(pg0, br::page_at().page);
}
void test_tilt_in_the_menu_does_nothing_and_releases() {
  boot_shell();
  open_book("cover_book.epub");
  tilt_menu_on();
  set_lat(0);
  step(60);
  tap(OK);  // menu
  TEST_ASSERT_FALSE(T::service::held(T::service::Holder::Reader));
  TEST_ASSERT_FALSE(H::imu_is_awake());
  const uint32_t pg0 = br::page_at().page;
  set_lat(40);
  step(100);
  TEST_ASSERT_EQUAL_UINT32(pg0, br::page_at().page);
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
  tap(BACK);
  TEST_ASSERT_TRUE(T::service::held(T::service::Holder::Reader));
}
void test_tilt_switch_off_releases_and_leaving_releases() {
  boot_shell();
  open_book("cover_book.epub");
  tilt_menu_on();
  TEST_ASSERT_TRUE(H::imu_is_awake());
  tilt_menu_on();  // second toggle: off
  TEST_ASSERT_FALSE(sys::settings::get_bool("reader.tilt"));
  TEST_ASSERT_FALSE(T::service::held(T::service::Holder::Reader));
  TEST_ASSERT_FALSE(H::imu_is_awake());
  set_lat(0);
  step(60);
  const uint32_t pg0 = br::page_at().page;
  set_lat(40);
  step(60);
  TEST_ASSERT_EQUAL_UINT32(pg0, br::page_at().page);
  tilt_menu_on();  // on again, then leave the book
  TEST_ASSERT_TRUE(H::imu_is_awake());
  tap(BACK);
  TEST_ASSERT_FALSE(T::service::held(T::service::Holder::Reader));
  TEST_ASSERT_FALSE(H::imu_is_awake());
}
void test_tilt_setting_persists_across_close_and_reopen() {
  boot_shell();
  open_book("cover_book.epub");
  tilt_menu_on();
  tap(BACK);
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  TEST_ASSERT_TRUE(sys::settings::get_bool("reader.tilt"));
  open_book("cover_book.epub");
  TEST_ASSERT_TRUE(T::service::held(T::service::Holder::Reader));
  TEST_ASSERT_TRUE(H::imu_is_awake());
}
void test_tilt_without_a_sensor_says_so() {
  boot_shell();
  H::imu_set_present(false);
  open_book("cover_book.epub");
  tilt_menu_on();
  TEST_ASSERT_FALSE(sys::settings::get_bool("reader.tilt"));
  TEST_ASSERT_FALSE(T::service::held(T::service::Holder::Reader));
}

void test_tilt_page_turns_keep_the_device_awake_and_no_gesture_sleeps() {
  boot_shell();
  open_book("cover_book.epub");
  tilt_menu_on();
  step(3);
  H::advance_ms(40000);  // past the boot guard
  step(3);
  for (int i = 0; i < 6; i++) {  // 6 turns, 90 s apart: 540 s, well over the 300 s idle timeout, no key at all
    set_lat(0);
    step(60);
    H::advance_ms(90000);
    set_lat(0);
    step(60);
    const uint32_t pg = br::page_at().page;
    set_lat(40);
    step(60);
    TEST_ASSERT_TRUE_MESSAGE(br::page_at().page != pg || br::page_at().spine != 0, "tilt turned a page");
    TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(3), "tilt page turns are activity: no idle sleep");
  }
  set_lat(0);
  step(60);
  H::advance_ms(310000);  // no gesture for longer than the timeout: it sleeps
  TEST_ASSERT_TRUE(run_until_sleep(3));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_open_gives_cover_then_page_one);
  RUN_TEST(test_settings_text_size_applies_to_the_next_book_open);
  RUN_TEST(test_cover_screen_golden);
  RUN_TEST(test_second_open_skips_cover);
  RUN_TEST(test_next_prev_across_a_chapter_boundary);
  RUN_TEST(test_menu_golden_and_chapters_jump);
  RUN_TEST(test_bookmarks_add_list_jump_delete);
  RUN_TEST(test_bookmarks_survive_relaunch);
  RUN_TEST(test_size_and_justify_keep_position);
  RUN_TEST(test_font_and_spacing_settings_apply_and_keep_position);
  RUN_TEST(test_fresh_boot_reader_uses_the_face_settings_shows);
  RUN_TEST(test_huge_text_size_page);
  RUN_TEST(test_relaunch_resumes_at_spine_and_char);
  RUN_TEST(test_sleep_in_reader_wakes_back_into_the_book_at_the_saved_page);
  RUN_TEST(test_resume_with_a_missing_book_stays_on_home);
  RUN_TEST(test_working_frame_before_uncached_chapter_and_size_change);
  RUN_TEST(test_working_frame_for_a_big_chapter);
  RUN_TEST(test_a_failed_chapter_shows_an_error);
  RUN_TEST(test_progress_written_on_every_page_turn);
  RUN_TEST(test_clean_every_clean_every_pages);
  RUN_TEST(test_back_returns_to_library_and_frees_the_arenas);
  RUN_TEST(test_broken_book_shows_an_error_and_back_leaves);
  RUN_TEST(test_txt_book_opens_and_pages);
  RUN_TEST(test_corrupt_state_file_reads_as_never_opened);
  RUN_TEST(test_missing_card_reports_cannot_open);
  RUN_TEST(test_tilt_off_by_default_and_imu_not_held);
  RUN_TEST(test_tilt_switch_on_holds_and_a_tilt_turns_one_page);
  RUN_TEST(test_tilt_in_the_menu_does_nothing_and_releases);
  RUN_TEST(test_tilt_switch_off_releases_and_leaving_releases);
  RUN_TEST(test_tilt_setting_persists_across_close_and_reopen);
  RUN_TEST(test_tilt_without_a_sensor_says_so);
  RUN_TEST(test_tilt_page_turns_keep_the_device_awake_and_no_gesture_sleeps);
  return UNITY_END();
}
