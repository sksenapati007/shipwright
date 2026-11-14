// test_search (Phase 7.5, R1): in-book search (reader/search) and the reader menu's Search flow through the shell on the
// host HAL. Text folding (case, accents), results with chapter title and snippet, Ok jumps to {spine, char} and the page
// shows the match, the 100-result cap, matches across a page break, watchdog feeds and a boost while searching, the
// "Searching chapter N of M" Working frame, and menu entries registered by other Reader+ features.
// Goldens: test/golden/reader_search_*.png (UPDATE_GOLDEN=1 rewrites).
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

static int g_feeds = 0;
static void count_feed() { g_feeds++; }

// ---------------------------------------------------------------------------------------------- fold

static std::string F(const char* s) {
  std::string o;
  reader::search::fold(s, strlen(s), &o);
  return o;
}

void test_fold_case_accents_and_space() {
  TEST_ASSERT_EQUAL_STRING("cafe etoile", F("Caf\xC3\xA9  \xC3\x89toile").c_str());
  TEST_ASSERT_EQUAL_STRING("angstrom", F("\xC3\x85ngstr\xC3\xB6m").c_str());
  TEST_ASSERT_EQUAL_STRING("strasse", F("Stra\xC3\x9F" "e").c_str());
  TEST_ASSERT_EQUAL_STRING("aeon oeuvre", F("\xC3\x86on \xC5\x93uvre").c_str());
  TEST_ASSERT_EQUAL_STRING("lodz zolw", F("\xC5\x81" "\xC3\xB3" "d\xC5\xBA \xC5\xBC\xC3\xB3\xC5\x82w").c_str());
  TEST_ASSERT_EQUAL_STRING("o'clock \"hi\"", F("o\xE2\x80\x99" "clock \xE2\x80\x9Chi\xE2\x80\x9D").c_str());
  TEST_ASSERT_EQUAL_STRING("e", F("e\xCC\x81").c_str());  // combining acute dropped
  TEST_ASSERT_EQUAL_STRING("a b c", F("a\n\t b\xC2\xA0 c").c_str());
  // Cyrillic and Greek fold to lower case
  TEST_ASSERT_EQUAL_STRING("\xD0\xBC\xD0\xBE\xD1\x81\xD0\xBA\xD0\xB2\xD0\xB0", F("\xD0\x9C\xD0\xBE\xD1\x81\xD0\xBA\xD0\xB2\xD0\xB0").c_str());
  TEST_ASSERT_EQUAL_STRING("\xCE\xB1\xCE\xB2", F("\xCE\x91\xCE\x92").c_str());
  TEST_ASSERT_EQUAL_STRING("a b", reader::search::fold_query("  A   B ").c_str());
  TEST_ASSERT_TRUE(reader::search::contains_folded("Zo\xC3\xAB M\xC3\xBCller", "zoe muller"));
  // The offset map points every folded byte at its source character.
  std::string f;
  std::vector<uint32_t> m;
  const char* src = "\xC3\x89t\xC3\xA9";
  reader::search::fold(src, strlen(src), &f, &m);
  TEST_ASSERT_EQUAL_UINT32(4, m.size());  // "ete" + the end entry
  TEST_ASSERT_EQUAL_UINT32(0, m[0]);
  TEST_ASSERT_EQUAL_UINT32(2, m[1]);
  TEST_ASSERT_EQUAL_UINT32(3, m[2]);
  TEST_ASSERT_EQUAL_UINT32(5, m[3]);
}

// ---------------------------------------------------------------------------------------------- engine

static reader::Session g_sess;
static void open_session(const char* name) {
  if (!hal::fs::mounted()) TEST_ASSERT_TRUE(hal::fs::mount());
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)g_sess.open((std::string("/books/") + name).c_str()));
}
static std::string text_of(reader::PagePos at) {
  freeink::book::Page pg;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)g_sess.page(at, &pg));
  std::string t;
  for (uint16_t i = 0; i < pg.runCount; i++) {
    if (i) t += ' ';
    t.append(pg.runs[i].text, pg.runs[i].len);
  }
  return t;
}

void test_engine_finds_a_unique_word_in_the_right_chapter_and_page() {
  use_card();
  open_session("epub3_nav.epub");
  reader::search::Search se;
  TEST_ASSERT_TRUE(se.begin(&g_sess, "XACFS"));  // upper case: folded
  int steps = 0;
  while (se.step()) steps++;
  TEST_ASSERT_EQUAL(3, se.chapters());
  TEST_ASSERT_EQUAL(3, se.chapter());
  TEST_ASSERT_EQUAL(1, se.count());
  const reader::search::Hit* h = se.hit(0);
  TEST_ASSERT_EQUAL_UINT16(1, h->spine);  // "Open Water"
  TEST_ASSERT_NOT_NULL(strstr(h->snippet, "xacfs"));
  TEST_ASSERT_NOT_NULL(strstr(h->snippet, "Open Water"));  // context before (the chapter heading)
  TEST_ASSERT_NOT_NULL(strstr(h->snippet, "xacft"));
  reader::PagePos at;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)g_sess.locate(reader::Position{h->spine, h->ch}, &at));
  TEST_ASSERT_EQUAL_UINT16(1, at.spine);
  TEST_ASSERT_NOT_NULL(strstr(text_of(at).c_str(), "xacfs"));
  TEST_ASSERT_FALSE(se.capped());
  g_sess.close();
}

void test_engine_hits_in_every_chapter_and_none_for_a_missing_phrase() {
  use_card();
  open_session("two_chapter.epub");
  reader::search::Search se;
  TEST_ASSERT_TRUE(se.begin(&g_sess, "crew mended"));
  while (se.step()) {}
  TEST_ASSERT_TRUE(se.count() >= 2);
  bool in0 = false, in1 = false;
  for (int i = 0; i < se.count(); i++) {
    in0 |= se.hit(i)->spine == 0;
    in1 |= se.hit(i)->spine == 1;
    TEST_ASSERT_NOT_NULL(strstr(se.hit(i)->snippet, "crew mended"));
  }
  TEST_ASSERT_TRUE(in0 && in1);
  TEST_ASSERT_TRUE(se.begin(&g_sess, "zzyzx nowhere"));
  while (se.step()) {}
  TEST_ASSERT_EQUAL(0, se.count());
  TEST_ASSERT_FALSE(se.begin(&g_sess, "   "));  // nothing to search for
  g_sess.close();
}

void test_engine_caps_at_100_and_stops() {
  use_card();
  std::string body;
  for (int i = 0; i < 400; i++) body += "the anchor dragged and the line parted. ";
  write_bytes(g_sd + "/books/many.txt", Bytes(body.begin(), body.end()));
  open_session("many.txt");
  reader::search::Search se;
  TEST_ASSERT_TRUE(se.begin(&g_sess, "anchor"));
  while (se.step()) {}
  TEST_ASSERT_EQUAL(100, se.count());
  TEST_ASSERT_TRUE(se.capped());
  g_sess.close();
}

void test_engine_finds_a_phrase_across_a_page_break() {
  use_card();
  open_session("plain.txt");
  reader::PagePos p0{0, 0}, p1{0, 1};
  TEST_ASSERT_TRUE(g_sess.chapter_pages(0) >= 3);
  const std::string a = text_of(p0), b = text_of(p1);
  const std::string last = a.substr(a.rfind(' ') + 1);
  const std::string first = b.substr(0, b.find(' '));
  const std::string phrase = last + " " + first;
  reader::search::Search se;
  TEST_ASSERT_TRUE(se.begin(&g_sess, phrase.c_str()));
  while (se.step()) {}
  TEST_ASSERT_EQUAL_MESSAGE(1, se.count(), phrase.c_str());  // once, not once per page
  reader::Position pos;
  TEST_ASSERT_EQUAL((int)reader::Err::Ok, (int)g_sess.position_of(p0, &pos));
  TEST_ASSERT_EQUAL_UINT32(pos.ch, se.hit(0)->ch);  // reported on the page where the phrase starts
  g_sess.close();
}

void test_engine_matches_accented_book_text_with_plain_query() {
  use_card();
  const std::string t = "Un caf\xC3\xA9 \xC3\xA0 la cr\xC3\xA8me, s'il vous pla\xC3\xAEt. Stra\xC3\x9F" "e und \xC3\x85ngstr\xC3\xB6m.";
  write_bytes(g_sd + "/books/accents.txt", Bytes(t.begin(), t.end()));
  open_session("accents.txt");
  const char* queries[] = {"cafe a la creme", "plait", "strasse", "ANGSTROM"};
  for (const char* q : queries) {
    reader::search::Search se;
    TEST_ASSERT_TRUE(se.begin(&g_sess, q));
    while (se.step()) {}
    TEST_ASSERT_EQUAL_MESSAGE(1, se.count(), q);
  }
  reader::search::Search se;
  TEST_ASSERT_TRUE(se.begin(&g_sess, "creme"));
  while (se.step()) {}
  TEST_ASSERT_NOT_NULL(strstr(se.hit(0)->snippet, "cr\xC3\xA8me"));  // the snippet keeps the book's spelling
  g_sess.close();
}

void test_engine_boosts_and_feeds_the_watchdog() {
  use_card();
  open_session("epub3_nav.epub");
  sys::watchdog::set_feed(count_feed);
  g_feeds = 0;
  const uint32_t boosts = sys::perf::boosts_started();
  reader::search::Search se;
  TEST_ASSERT_TRUE(se.begin(&g_sess, "nothing"));
  while (se.step()) {}
  TEST_ASSERT_TRUE_MESSAGE(g_feeds >= 3, "at least one feed per chapter");
  TEST_ASSERT_TRUE(sys::perf::boosts_started() > boosts);
  sys::watchdog::set_feed(nullptr);
  g_sess.close();
}

void test_hit_store_is_psram_and_freed() {
  use_card();
  open_session("epub3_nav.epub");
  const uint32_t free0 = hal::power::psram_free();
  {
    reader::search::Search se;
    TEST_ASSERT_TRUE(se.begin(&g_sess, "xaaaa"));
    TEST_ASSERT_TRUE(hal::power::psram_free() < free0);
    se.release();
    TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
  }
  g_sess.close();
}

// ---------------------------------------------------------------------------------------------- reader flow

static std::vector<int> g_progress;
static void on_progress(int ch, int total) {
  g_progress.push_back(ch * 100 + total);
  if (ch == 2 && total == 3) check_golden("reader_search_working");
}

void test_menu_has_search_and_flow_jumps_to_the_match() {
  boot_shell();
  open_book("epub3_nav.epub");
  tap(OK);
  check_golden("reader_menu_search");
  tap(BACK);
  g_progress.clear();
  br::set_search_progress_hook(on_progress);
  search_in_book("xacfs");
  br::set_search_progress_hook(nullptr);
  TEST_ASSERT_EQUAL((int)br::Mode::Results, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT32(3, g_progress.size());
  TEST_ASSERT_EQUAL(103, g_progress[0]);
  TEST_ASSERT_EQUAL(203, g_progress[1]);
  TEST_ASSERT_EQUAL(303, g_progress[2]);
  step(3);
  check_golden("reader_search_results");
  tap(OK);  // jump
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_EQUAL_UINT16(1, br::page_at().spine);
  TEST_ASSERT_NOT_NULL(strstr(page_text().c_str(), "xacfs"));
  check_golden("reader_search_jump");
  // the position was saved
  TEST_ASSERT_EQUAL(1, json_num(state_file(), "spine"));
}

void test_flow_many_results_list_scrolls_and_caps() {
  boot_shell();
  std::string body;
  for (int i = 0; i < 400; i++) body += "the anchor dragged and the line parted. ";
  write_bytes(g_sd + "/books/many.txt", Bytes(body.begin(), body.end()));
  open_book("many.txt");
  search_in_book("anchor", false);
  TEST_ASSERT_EQUAL((int)br::Mode::Results, (int)br::mode());
  step(3);
  check_golden("reader_search_results_capped");
  for (int i = 0; i < 5; i++) tap(NEXT);
  tap(OK);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  TEST_ASSERT_NOT_NULL(strstr(page_text().c_str(), "anchor"));
}

void test_flow_no_match_and_back_edits_the_query() {
  boot_shell();
  open_book("epub3_nav.epub");
  search_in_book("zzyzx");
  TEST_ASSERT_EQUAL((int)br::Mode::Results, (int)br::mode());
  step(3);
  check_golden("reader_search_none");
  tap(BACK);  // back to the keyboard, prefilled
  TEST_ASSERT_EQUAL((int)br::Mode::Search, (int)br::mode());
  step(3);
  check_golden("reader_search_keyboard_prefilled");
  press(input::Key::Back);  // Cancel returns to the menu
  step(3);
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
}

void test_flow_empty_phrase_is_refused() {
  boot_shell();
  open_book("epub3_nav.epub");
  open_search_kb(true);
  submit();
  TEST_ASSERT_EQUAL((int)br::Mode::Search, (int)br::mode());
  step(3);
  check_golden("reader_search_empty");
}

static int g_act = 0;
static void act_one() { g_act = 1; }
static const char* trail_on() { return "on"; }
void test_menu_entries_from_other_features() {
  boot_shell();
  br::clear_menu_entries();
  TEST_ASSERT_TRUE(br::add_menu_entry({"Look up a word", nullptr, act_one}));
  TEST_ASSERT_TRUE(br::add_menu_entry({"Landscape", trail_on, act_one}));
  TEST_ASSERT_FALSE(br::add_menu_entry({"Landscape", nullptr, act_one}));  // duplicate label
  open_book("epub3_nav.epub");
  tap(OK);
  step(3);
  check_golden("reader_menu_entries");
  for (int i = 0; i < 4; i++) tap(NEXT);  // Resume, Chapters, Search, Add bookmark, Bookmarks -> Look up a word
  tap(NEXT);
  tap(OK);
  TEST_ASSERT_EQUAL(1, g_act);
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());  // the menu closed first
  br::clear_menu_entries();
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_fold_case_accents_and_space);
  RUN_TEST(test_engine_finds_a_unique_word_in_the_right_chapter_and_page);
  RUN_TEST(test_engine_hits_in_every_chapter_and_none_for_a_missing_phrase);
  RUN_TEST(test_engine_caps_at_100_and_stops);
  RUN_TEST(test_engine_finds_a_phrase_across_a_page_break);
  RUN_TEST(test_engine_matches_accented_book_text_with_plain_query);
  RUN_TEST(test_engine_boosts_and_feeds_the_watchdog);
  RUN_TEST(test_hit_store_is_psram_and_freed);
  RUN_TEST(test_menu_has_search_and_flow_jumps_to_the_match);
  RUN_TEST(test_flow_many_results_list_scrolls_and_caps);
  RUN_TEST(test_flow_no_match_and_back_edits_the_query);
  RUN_TEST(test_flow_empty_phrase_is_refused);
  RUN_TEST(test_menu_entries_from_other_features);
  return UNITY_END();
}
