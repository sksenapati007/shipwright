// test_dict (Phase 7.5, task R2): StarDict reader (reader/dict) and the Dictionary screen (apps/dictionary).
// Fixtures: test/fixtures/dict/{shipdict,shipdict_dz,markup} (scripts/make_test_dict.py). Goldens: dict_ship.png,
// dict_swell_p1.png, dict_swell_p2.png, dict_notfound.png, dict_nodict.png.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/dictionary.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "reader/dict.h"
#include "sys/settings.h"

namespace rd = reader::dict;
namespace sh = apps::shell;
namespace dic = apps::dictionary;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;

static void sh_cmd(const std::string& c) { TEST_ASSERT_EQUAL(0, system(c.c_str())); }
static void put(const std::string& rel, const std::string& data) {
  const std::string full = g_tmp + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static std::string slurp(const std::string& p) {
  std::string s;
  FILE* f = fopen(p.c_str(), "rb");
  TEST_ASSERT_NOT_NULL(f);
  char b[4096];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
  fclose(f);
  return s;
}
static void install(const char* name) {  // copies a fixture dictionary onto the fake card
  sh_cmd(std::string("mkdir -p '") + g_tmp + "/dict' && cp -R test/fixtures/dict/" + name + " '" + g_tmp + "/dict/'");
}

void setUp() {
  hal::host::reset_all();
  sys::settings::reset();
  dic::reset();
  sh::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/dict_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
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
  dic::reset();
  sh_cmd("rm -rf '" + g_tmp + "'");
  hal::host::fs_set_root(nullptr);
}

// ---- goldens ----
static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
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
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  Bytes want;
  uint8_t buf[4096];
  size_t k;
  while ((k = fread(buf, 1, sizeof buf, f)) > 0) want.insert(want.end(), buf, buf + k);
  fclose(f);
  if (want != now) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

// All words of a fixture .idx, in file order.
static std::vector<std::string> idx_words(const char* dir) {
  const std::string idx = slurp(std::string("test/fixtures/dict/") + dir + "/shipdict.idx");
  std::vector<std::string> w;
  size_t i = 0;
  while (i < idx.size()) {
    w.push_back(idx.c_str() + i);
    i += strlen(idx.c_str() + i) + 1 + 8;
  }
  return w;
}

// ---------------------------------------------------------------- reader/dict
void test_list_sorted_with_names_and_dz_flag() {
  install("shipdict_dz");
  install("markup");
  install("shipdict");
  put("/dict/stray.txt", "x");  // a file and a directory without dictionary files are skipped
  put("/dict/empty/readme.txt", "x");
  rd::Info in[rd::MAX_DICTS];
  TEST_ASSERT_EQUAL(3, rd::list(in, rd::MAX_DICTS));
  TEST_ASSERT_EQUAL_STRING("markup", in[0].dir);
  TEST_ASSERT_EQUAL_STRING("Markup Words", in[0].name);
  TEST_ASSERT_EQUAL_STRING("shipdict", in[1].dir);
  TEST_ASSERT_EQUAL_STRING("Ship Words", in[1].name);
  TEST_ASSERT_FALSE(in[1].dz);
  TEST_ASSERT_EQUAL_STRING("shipdict_dz", in[2].dir);
  TEST_ASSERT_TRUE(in[2].dz);
}

void test_list_without_dict_dir_is_zero() {
  rd::Info in[rd::MAX_DICTS];
  TEST_ASSERT_EQUAL(0, rd::list(in, rd::MAX_DICTS));
}

void test_lookup_every_word_plain_and_dictzip_agree() {
  install("shipdict");
  install("shipdict_dz");
  const std::vector<std::string> words = idx_words("shipdict");
  TEST_ASSERT_TRUE(words.size() >= 20);
  static char a[rd::DEF_MAX + 1], b[rd::DEF_MAX + 1];
  for (int stride : {1, 2, 3, 0}) {
    rd::Dict plain, dz;
    TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)plain.open("shipdict", stride));
    TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)dz.open("shipdict_dz", stride));
    TEST_ASSERT_FALSE(plain.compressed());
    TEST_ASSERT_TRUE(dz.compressed());
    TEST_ASSERT_EQUAL((int)words.size(), (int)plain.wordcount());
    const int st = stride ? stride : rd::DEFAULT_STRIDE;
    TEST_ASSERT_EQUAL((int)((words.size() + st - 1) / st), plain.blocks());
    for (const std::string& w : words) {
      TEST_ASSERT_EQUAL_MESSAGE((int)rd::Status::Ok, (int)plain.lookup(w.c_str(), a, sizeof a), w.c_str());
      TEST_ASSERT_EQUAL_MESSAGE((int)rd::Status::Ok, (int)dz.lookup(w.c_str(), b, sizeof b), w.c_str());
      TEST_ASSERT_TRUE_MESSAGE(strlen(a) > 10, w.c_str());
      TEST_ASSERT_EQUAL_STRING(a, b);
    }
  }
}

void test_lookup_text_is_the_definition() {
  install("shipdict");
  rd::Dict d;
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.open("shipdict", 2));
  TEST_ASSERT_EQUAL_STRING("Ship Words", d.name());
  char out[512];
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("ship", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("A large boat that carries people or goods across the sea.", out);
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("noon", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("Twelve o'clock in the middle of the day.", out);
}

void test_lookup_is_case_insensitive_and_exact_case_wins() {
  install("shipdict");
  rd::Dict d;
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.open("shipdict", 2));
  char a[512], b[512];
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("SHIP", a, sizeof a));
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("ship", b, sizeof b));
  TEST_ASSERT_EQUAL_STRING(b, a);
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("harbour", a, sizeof a));  // stored as "Harbour"
  TEST_ASSERT_TRUE(strstr(a, "sheltered place") != nullptr);
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("Harbour", b, sizeof b));
  TEST_ASSERT_EQUAL_STRING(a, b);
}

void test_lookup_not_found_cases() {
  install("shipdict");
  rd::Dict d;
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.open("shipdict", 2));
  char out[64];
  for (const char* w : {"aardvark", "between", "zzz", "shi", "ships", "", "anchors"}) {
    const rd::Status s = d.lookup(w, out, sizeof out);
    TEST_ASSERT_TRUE_MESSAGE(s == rd::Status::NotFound || (w[0] == 0 && s == rd::Status::NoDict), w);
    TEST_ASSERT_EQUAL_STRING("", out);
  }
}

void test_long_definition_spans_dictzip_chunks() {
  install("shipdict");
  install("shipdict_dz");
  static char a[rd::DEF_MAX + 1], b[rd::DEF_MAX + 1];
  rd::Dict p, z;
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)p.open("shipdict"));
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)z.open("shipdict_dz"));
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)p.lookup("swell", a, sizeof a));
  TEST_ASSERT_TRUE(strlen(a) > 1024);  // more than two 512-byte chunks
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)z.lookup("swell", b, sizeof b));
  TEST_ASSERT_EQUAL_STRING(a, b);
  TEST_ASSERT_TRUE(strstr(a, "\n2. To grow bigger") != nullptr);
}

void test_small_output_cap_cuts_with_ellipsis() {
  install("shipdict");
  rd::Dict d;
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.open("shipdict"));
  char out[40];
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("swell", out, sizeof out));
  TEST_ASSERT_TRUE(strlen(out) < sizeof out);
  TEST_ASSERT_EQUAL_STRING("...", out + strlen(out) - 3);
  TEST_ASSERT_EQUAL(0, strncmp(out, "A long, rolling wave", 20));
}

void test_markup_is_stripped() {
  install("markup");
  rd::Dict d;
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.open("markup"));
  char out[256];
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("alpha", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("alpha \xE2\x80\x94 the first letter of the Greek alphabet.\n\n- used in science\n- used in maths & logic", out);
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("beta", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("beta\nThe second letter <\xCE\xB2> of the Greek alphabet.", out);
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.lookup("gamma", out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("The third letter.\nUsed for a kind of ray.", out);
}

void test_definition_text_field_types() {
  // no sametypesequence: each field starts with its type letter; 't' phonetic, 'm' meaning, 'W' binary skipped
  const uint8_t raw[] = {'t', 'a', 'b', 0, 'm', 'h', 'i', 0, 'W', 0, 0, 0, 2, 'x', 'y'};
  char out[64];
  rd::definition_text(raw, sizeof raw, "", out, sizeof out);
  TEST_ASSERT_EQUAL_STRING("/ab/\nhi", out);
  // sametypesequence "tm": the last field takes the rest
  const uint8_t r2[] = {'f', 'o', 'o', 0, 'b', 'a', 'r', ' ', 'b', 'a', 'z'};
  rd::definition_text(r2, sizeof r2, "tm", out, sizeof out);
  TEST_ASSERT_EQUAL_STRING("/foo/\nbar baz", out);
}

void test_open_failures() {
  rd::Dict d;
  TEST_ASSERT_EQUAL((int)rd::Status::NoDict, (int)d.open("nothing"));
  TEST_ASSERT_EQUAL((int)rd::Status::NoDict, (int)d.open("../x"));
  // idx.gz only
  put("/dict/gz/g.ifo", "StarDict's dict ifo file\nversion=2.4.2\nbookname=G\nwordcount=1\n");
  put("/dict/gz/g.idx.gz", "x");
  put("/dict/gz/g.dict.dz", "x");
  TEST_ASSERT_EQUAL((int)rd::Status::Unsupported, (int)d.open("gz"));
  // ifo without the magic first line
  install("shipdict");
  put("/dict/shipdict/shipdict.ifo", "bookname=x\n");
  TEST_ASSERT_EQUAL((int)rd::Status::BadFiles, (int)d.open("shipdict"));
  // .dict.dz that is not gzip
  install("shipdict_dz");
  put("/dict/shipdict_dz/shipdict.dict.dz", "this is not gzip at all");
  TEST_ASSERT_EQUAL((int)rd::Status::Unsupported, (int)d.open("shipdict_dz"));
  // truncated .dict
  install("shipdict");
  put("/dict/shipdict/shipdict.ifo", slurp("test/fixtures/dict/shipdict/shipdict.ifo"));
  put("/dict/shipdict/shipdict.dict", "tiny");
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.open("shipdict"));
  char out[64];
  TEST_ASSERT_EQUAL((int)rd::Status::BadFiles, (int)d.lookup("swell", out, sizeof out));
  // not open
  d.close();
  TEST_ASSERT_EQUAL((int)rd::Status::NoDict, (int)d.lookup("ship", out, sizeof out));
}

void test_big_idx_is_streamed_not_loaded() {
  // 60,000 words (about 1 MB of .idx): the table must stay far below the idx size, lookups must still hit.
  const int N = 60000;
  std::string idx, dict;
  for (int i = 0; i < N; i++) {
    char w[16];
    snprintf(w, sizeof w, "w%05d", i);
    const std::string def = std::string("def of ") + w;
    const uint32_t off = (uint32_t)dict.size(), sz = (uint32_t)def.size();
    dict += def;
    idx += std::string(w) + '\0';
    const uint32_t be[2] = {__builtin_bswap32(off), __builtin_bswap32(sz)};
    idx.append((const char*)be, 8);
  }
  char ifo[200];
  snprintf(ifo, sizeof ifo, "StarDict's dict ifo file\nversion=2.4.2\nbookname=Big\nwordcount=%d\nidxfilesize=%d\nsametypesequence=m\n", N,
           (int)idx.size());
  put("/dict/big/big.ifo", ifo);
  put("/dict/big/big.idx", idx);
  put("/dict/big/big.dict", dict);
  const uint32_t before = hal::power::psram_free();
  rd::Dict d;
  TEST_ASSERT_EQUAL((int)rd::Status::Ok, (int)d.open("big"));
  const uint32_t used = before - hal::power::psram_free();
  TEST_ASSERT_TRUE_MESSAGE(used <= rd::TABLE_MAX * 4 + 1024, "sparse table over its cap");
  TEST_ASSERT_TRUE(used * 4 < idx.size());
  TEST_ASSERT_EQUAL(N, (int)d.wordcount());
  char out[64];
  for (int i : {0, 1, 15, 16, 17, 29999, 59998, 59999}) {
    char w[16], want[40];
    snprintf(w, sizeof w, "w%05d", i);
    snprintf(want, sizeof want, "def of %s", w);
    TEST_ASSERT_EQUAL_MESSAGE((int)rd::Status::Ok, (int)d.lookup(w, out, sizeof out), w);
    TEST_ASSERT_EQUAL_STRING(want, out);
  }
  TEST_ASSERT_EQUAL((int)rd::Status::NotFound, (int)d.lookup("w60000", out, sizeof out));
  TEST_ASSERT_EQUAL((int)rd::Status::NotFound, (int)d.lookup("w", out, sizeof out));
  d.close();
  TEST_ASSERT_EQUAL((int)before, (int)hal::power::psram_free());  // everything given back
}

static bool has(char c[][48], int n, const char* s) {
  for (int i = 0; i < n; i++)
    if (!strcmp(c[i], s)) return true;
  return false;
}
void test_candidates_trim_and_strip() {
  char c[10][48];
  int n = rd::candidates("Ships,", c, 10);
  TEST_ASSERT_EQUAL_STRING("Ships", c[0]);
  TEST_ASSERT_TRUE(has(c, n, "ships") && has(c, n, "ship"));
  n = rd::candidates("\xE2\x80\x9CHarbour,\xE2\x80\x9D", c, 10);  // curly quotes round it
  TEST_ASSERT_EQUAL_STRING("Harbour", c[0]);
  n = rd::candidates("ship\xE2\x80\x99s", c, 10);
  TEST_ASSERT_TRUE(has(c, n, "ship's") && has(c, n, "ship"));
  n = rd::candidates("stories", c, 10);
  TEST_ASSERT_TRUE(has(c, n, "story"));
  n = rd::candidates("running.", c, 10);
  TEST_ASSERT_TRUE(has(c, n, "run") && has(c, n, "runn"));
  n = rd::candidates("tied", c, 10);
  TEST_ASSERT_TRUE(has(c, n, "tie"));
  TEST_ASSERT_EQUAL(0, rd::candidates("...", c, 10));
  TEST_ASSERT_EQUAL(0, rd::candidates("", c, 10));
  TEST_ASSERT_EQUAL(0, rd::candidates(nullptr, c, 10));
}

// ---------------------------------------------------------------- screen
static void press(Key k, bool held = false) { dic::screen.key(k, held); }
static void open_word(const char* w) {
  sh::push(&sh::home_screen);
  TEST_ASSERT_TRUE(dic::lookup(w));
  TEST_ASSERT_TRUE(sh::stack().top() == &dic::screen);
}

void test_screen_found_golden() {
  install("shipdict");
  open_word("ship");
  TEST_ASSERT_EQUAL((int)dic::State::Found, (int)dic::state());
  TEST_ASSERT_EQUAL_STRING("ship", dic::word());
  TEST_ASSERT_EQUAL_STRING("Ship Words", dic::dict_name());
  TEST_ASSERT_EQUAL(1, dic::pages());
  dic::screen.draw();
  check_golden("dict_ship");
  press(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_screen_inflected_word_and_punctuation() {
  install("shipdict");
  open_word("\xE2\x80\x9CShips,\xE2\x80\x9D");
  TEST_ASSERT_EQUAL((int)dic::State::Found, (int)dic::state());
  TEST_ASSERT_EQUAL_STRING("Ships", dic::word());
  TEST_ASSERT_EQUAL_STRING("ship", dic::found_as());
}

void test_screen_pages_long_definition_golden() {
  install("shipdict_dz");
  open_word("swell");
  TEST_ASSERT_EQUAL((int)dic::State::Found, (int)dic::state());
  TEST_ASSERT_TRUE_MESSAGE(dic::pages() >= 2, "definition should need two pages");
  TEST_ASSERT_EQUAL(0, dic::page());
  dic::screen.draw();
  check_golden("dict_swell_p1");
  press(Key::Left);  // clamped
  TEST_ASSERT_EQUAL(0, dic::page());
  press(Key::Right);
  TEST_ASSERT_EQUAL(1, dic::page());
  dic::screen.draw();
  check_golden("dict_swell_p2");
  for (int i = 0; i < 5; i++) press(Key::Next);
  TEST_ASSERT_EQUAL(dic::pages() - 1, dic::page());  // clamped
  press(Key::Prev);
  TEST_ASSERT_EQUAL(dic::pages() - 2, dic::page());
}

void test_screen_not_found_golden() {
  install("shipdict");
  open_word("zebra");
  TEST_ASSERT_EQUAL((int)dic::State::NotFound, (int)dic::state());
  dic::screen.draw();
  check_golden("dict_notfound");
}

void test_screen_no_dictionary_message_and_golden() {
  open_word("ship");
  TEST_ASSERT_EQUAL((int)dic::State::NoDict, (int)dic::state());
  TEST_ASSERT_EQUAL_STRING("No dictionary found \xE2\x80\x94 copy a StarDict dictionary to /dict", dic::message());
  dic::screen.draw();
  check_golden("dict_nodict");
  press(Key::Ok);  // nothing to cycle
  TEST_ASSERT_TRUE(sh::stack().top() == &dic::screen);
}

void test_screen_no_letters_is_refused() {
  sh::push(&sh::home_screen);
  TEST_ASSERT_FALSE(dic::lookup("..."));
  TEST_ASSERT_FALSE(dic::lookup(nullptr));
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_screen_multiple_dictionaries_cycle_and_setting() {
  install("shipdict");
  install("markup");
  install("shipdict_dz");
  open_word("gamma");  // only in markup: found there although it is not the selected (first) dictionary... markup sorts first
  TEST_ASSERT_EQUAL_STRING("Markup Words", dic::dict_name());
  TEST_ASSERT_EQUAL(3, dic::dict_count());
  // "ship" is not in markup: the others are tried
  dic::screen.leave();
  sh::pop();
  open_word("ship");
  TEST_ASSERT_EQUAL((int)dic::State::Found, (int)dic::state());
  TEST_ASSERT_EQUAL_STRING("Ship Words", dic::dict_name());
  // Ok moves to the next dictionary (shipdict_dz) and stores it
  press(Key::Ok);
  TEST_ASSERT_EQUAL_STRING("Ship Words (dictzip)", dic::dict_name());
  char v[48];
  sys::settings::get_str("dict.name", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("shipdict_dz", v);
  // next: wraps to markup, which has no "ship": not found there
  press(Key::Ok);
  TEST_ASSERT_EQUAL((int)dic::State::NotFound, (int)dic::state());
  TEST_ASSERT_EQUAL_STRING("Markup Words", dic::dict_name());
}

void test_screen_selected_dictionary_goes_first() {
  install("shipdict");
  install("shipdict_dz");
  sys::settings::set_str("dict.name", "shipdict_dz");
  open_word("ship");
  TEST_ASSERT_EQUAL_STRING("Ship Words (dictzip)", dic::dict_name());
}

void test_screen_leave_frees_psram() {
  install("shipdict_dz");
  sh::push(&sh::home_screen);
  const uint32_t before = hal::power::psram_free();
  TEST_ASSERT_TRUE(dic::lookup("swell"));
  TEST_ASSERT_TRUE(hal::power::psram_free() < before);
  press(Key::Back);
  TEST_ASSERT_EQUAL((int)before, (int)hal::power::psram_free());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_list_sorted_with_names_and_dz_flag);
  RUN_TEST(test_list_without_dict_dir_is_zero);
  RUN_TEST(test_lookup_every_word_plain_and_dictzip_agree);
  RUN_TEST(test_lookup_text_is_the_definition);
  RUN_TEST(test_lookup_is_case_insensitive_and_exact_case_wins);
  RUN_TEST(test_lookup_not_found_cases);
  RUN_TEST(test_long_definition_spans_dictzip_chunks);
  RUN_TEST(test_small_output_cap_cuts_with_ellipsis);
  RUN_TEST(test_markup_is_stripped);
  RUN_TEST(test_definition_text_field_types);
  RUN_TEST(test_open_failures);
  RUN_TEST(test_big_idx_is_streamed_not_loaded);
  RUN_TEST(test_candidates_trim_and_strip);
  RUN_TEST(test_screen_found_golden);
  RUN_TEST(test_screen_inflected_word_and_punctuation);
  RUN_TEST(test_screen_pages_long_definition_golden);
  RUN_TEST(test_screen_not_found_golden);
  RUN_TEST(test_screen_no_dictionary_message_and_golden);
  RUN_TEST(test_screen_no_letters_is_refused);
  RUN_TEST(test_screen_multiple_dictionaries_cycle_and_setting);
  RUN_TEST(test_screen_selected_dictionary_goes_first);
  RUN_TEST(test_screen_leave_frees_psram);
  return UNITY_END();
}
