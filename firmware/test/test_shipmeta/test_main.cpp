// test_shipmeta (Phase 4, task 4F): ship header parsing, the /ships scan, built-in install, and Home listing ships.
// Golden: test/golden/home_ships.png (byte-compared; mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/shell.h"
#include "budget.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "lua/ship_meta.h"
#include "lua/ship_screen.h"
#include "sys/fsutil.h"

namespace apps::shell {
int home_ship_count();
const char* home_ship_path(int i);
int home_selected();
int home_builtin_count();
}  // namespace apps::shell

namespace sh = apps::shell;
namespace sm = lua::ship_meta;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;

static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static void mount_card() {
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}

void setUp() {
  hal::host::reset_all();
  sh::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/shipmeta_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
}
void tearDown() {
  lua::ship_screen::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
}

static bool parse(const std::string& s, sm::Meta* m) { return sm::parse(s.data(), s.size(), m); }

// ---- header parsing ----
void test_parse_full_header() {
  sm::Meta m;
  TEST_ASSERT_TRUE(parse("-- @ship   Snake  \n-- @icon snake\n-- @api 1\n-- @version 1.0.0\n"
                         "-- @accounts github, weather\nlocal x = 1\n", &m));
  TEST_ASSERT_EQUAL_STRING("Snake", m.name);  // whitespace trimmed
  TEST_ASSERT_EQUAL_STRING("snake", m.icon);
  TEST_ASSERT_EQUAL(1, m.api);
  TEST_ASSERT_EQUAL_STRING("1.0.0", m.version);
  TEST_ASSERT_EQUAL_STRING("github, weather", m.accounts);
}

void test_missing_ship_tag() {
  sm::Meta m;
  TEST_ASSERT_FALSE(parse("-- @api 1\n-- just a comment\nprint('x')\n", &m));
  TEST_ASSERT_EQUAL_STRING("", m.name);
  TEST_ASSERT_EQUAL(1, m.api);
  TEST_ASSERT_FALSE(parse("-- @ship\n", &m));  // empty name does not count
  TEST_ASSERT_FALSE(parse("", &m));
}

void test_long_name_is_cut_to_20_bytes() {
  sm::Meta m;
  TEST_ASSERT_TRUE(parse("-- @ship ABCDEFGHIJKLMNOPQRSTUVWXYZ\n", &m));
  TEST_ASSERT_EQUAL_STRING("ABCDEFGHIJKLMNOPQRST", m.name);
  // 19 ASCII bytes then a 2-byte character: cut before it, never inside it.
  TEST_ASSERT_TRUE(parse("-- @ship ABCDEFGHIJKLMNOPQRS\xC3\xA9tail\n", &m));
  TEST_ASSERT_EQUAL_STRING("ABCDEFGHIJKLMNOPQRS", m.name);
}

void test_crlf_and_bom() {
  sm::Meta m;
  TEST_ASSERT_TRUE(parse("\xEF\xBB\xBF-- @ship Blackjack\r\n-- @api 1\r\n-- @version 2.1\r\n", &m));
  TEST_ASSERT_EQUAL_STRING("Blackjack", m.name);
  TEST_ASSERT_EQUAL(1, m.api);
  TEST_ASSERT_EQUAL_STRING("2.1", m.version);
}

void test_only_first_10_lines() {
  sm::Meta m;
  std::string s;
  for (int i = 0; i < 10; i++) s += "-- filler\n";
  s += "-- @ship Late\n";
  TEST_ASSERT_FALSE(parse(s, &m));
  TEST_ASSERT_TRUE(parse(s.substr(strlen("-- filler\n")), &m));  // now on line 10
}

// ---- scan ----
void test_scan_sorted_filtered() {
  put("/ships/zeta.lua", "-- @ship Zeta\n");
  put("/ships/alpha.lua", "-- @ship banana\n");
  put("/ships/b.lua", "-- @ship Apple\n");
  put("/ships/plain.lua", "print('no header')\n");  // listed under its file name
  put("/ships/notes.txt", "-- @ship No\n");
  put("/ships/.hidden.lua", "-- @ship Hid\n");
  put("/ships/art/x.lua", "-- @ship InDir\n");
  mount_card();
  sm::Entry e[64];
  TEST_ASSERT_EQUAL(4, sm::scan(e, 64));
  TEST_ASSERT_EQUAL_STRING("Apple", e[0].meta.name);
  TEST_ASSERT_EQUAL_STRING("banana", e[1].meta.name);
  TEST_ASSERT_EQUAL_STRING("plain", e[2].meta.name);
  TEST_ASSERT_FALSE(e[2].has_header);
  TEST_ASSERT_EQUAL_STRING("Zeta", e[3].meta.name);
  TEST_ASSERT_EQUAL_STRING("/ships/zeta.lua", e[3].path);
}

void test_scan_caps_at_64() {
  for (int i = 0; i < 70; i++) {
    char rel[48];
    snprintf(rel, sizeof rel, "/ships/s%02d.lua", i);
    put(rel, "-- @ship S\n");
  }
  mount_card();
  static sm::Entry e[100];
  TEST_ASSERT_EQUAL(64, sm::scan(e, 100));
  TEST_ASSERT_EQUAL(5, sm::scan(e, 5));
}

void test_scan_takes_alphabetically_first_64() {
  for (int i = 69; i >= 0; i--) {  // created in reverse, so directory order cannot be the alphabetical one
    char rel[48];
    snprintf(rel, sizeof rel, "/ships/s%02d.lua", i);
    put(rel, "-- @ship S\n");
  }
  mount_card();
  static sm::Entry e[64];
  TEST_ASSERT_EQUAL(64, sm::scan(e, 64));
  bool seen[70] = {};
  for (int i = 0; i < 64; i++) {
    int k = atoi(e[i].path + strlen("/ships/s"));
    TEST_ASSERT_TRUE(k >= 0 && k < 70);
    seen[k] = true;
  }
  for (int k = 0; k < 64; k++) TEST_ASSERT_TRUE_MESSAGE(seen[k], "alphabetically-first ship missing");
  for (int k = 64; k < 70; k++) TEST_ASSERT_FALSE(seen[k]);
  TEST_ASSERT_EQUAL(5, sm::scan(e, 5));
  TEST_ASSERT_EQUAL_STRING("/ships/s00.lua", e[0].path);
  TEST_ASSERT_EQUAL_STRING("/ships/s04.lua", e[4].path);
}

void test_scan_missing_dir() {
  mount_card();
  sm::Entry e[4];
  TEST_ASSERT_EQUAL(0, sm::scan(e, 4));
}

// ---- built-in install ----
void test_install_builtin_when_absent() {
  put("/ships/snake.lua", "-- user edited\n");
  mount_card();
  const char* a = "-- @ship Snake\n";
  const char* b = "-- @ship Blackjack\n";
  const sm::Builtin list[] = {{"snake.lua", a, strlen(a)}, {"blackjack.lua", b, strlen(b)}};
  TEST_ASSERT_EQUAL(1, sm::install_builtin(list, 2));  // snake exists: untouched
  sm::Entry e[8];
  TEST_ASSERT_EQUAL(2, sm::scan(e, 8));
  TEST_ASSERT_EQUAL_STRING("Blackjack", e[0].meta.name);
  TEST_ASSERT_EQUAL_STRING("snake", e[1].meta.name);  // still the edited, header-less file
  TEST_ASSERT_EQUAL(0, sm::install_builtin(list, 2));  // idempotent
}

void test_install_builtin_writes_art_files_too() {
  mount_card();
  struct Row {  // the shape of the generated lua::kBuiltinArt rows
    const char* name;
    const uint8_t* data;
    size_t len;
  };
  static const uint8_t kArt[] = {'S', 'B', 'M', '1', 0, 8, 0, 8, 1, 2, 3, 4, 5, 6, 7, 8};
  static const uint8_t kArt2[] = {'S', 'B', 'M', '1', 0, 8, 0, 8, 9, 9, 9, 9, 9, 9, 9, 9};
  static const Row art[] = {{"snake.sbm", kArt, sizeof kArt}, {"snake2.sbm", kArt2, sizeof kArt2}};
  TEST_ASSERT_EQUAL(2, sm::install_builtin_art(art, 2));
  std::string out;
  TEST_ASSERT_TRUE(sys::fsutil::read_file("/ships/art/snake.sbm", out));
  TEST_ASSERT_EQUAL(sizeof kArt, out.size());
  TEST_ASSERT_EQUAL_MEMORY(kArt, out.data(), sizeof kArt);
  TEST_ASSERT_EQUAL(0, sm::install_builtin_art(art, 2));  // idempotent
  // An edited art file is never touched; a deleted one comes back.
  put("/ships/art/snake.sbm", "mine");
  hal::fs::remove("/ships/art/snake2.sbm");
  TEST_ASSERT_EQUAL(1, sm::install_builtin_art(art, 2));
  TEST_ASSERT_TRUE(sys::fsutil::read_file("/ships/art/snake.sbm", out));
  TEST_ASSERT_EQUAL_STRING("mine", out.c_str());
  TEST_ASSERT_TRUE(hal::fs::exists("/ships/art/snake2.sbm"));
}

// Home writes the built-in ships and their art on a card that has neither.
void test_home_installs_builtin_art() {
  mount_card();
  sh::home_screen.enter();
  TEST_ASSERT_TRUE(hal::fs::exists("/ships/coin.lua"));
  TEST_ASSERT_TRUE(hal::fs::exists("/ships/art/coin_heads.sbm"));
  TEST_ASSERT_TRUE(hal::fs::exists("/ships/art/coin_spin3.sbm"));
  sh::home_screen.leave();
}

// ---- Home ----
static void ships_card() {
  put("/ships/snake.lua", "-- @ship Snake\n-- @api 1\n-- @version 1.0.0\n");
  put("/ships/blackjack.lua", "-- @ship Blackjack\n-- @api 1\n-- @version 2.0\n");
  put("/ships/clock.lua", "-- @ship Clock\n-- @api 1\n");
  mount_card();
}

static void draw_home() {
  sh::home_screen.enter();
  sh::home_screen.draw();
}

static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  const size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = std::string("test/golden/") + name + ".png";
  auto wr = [&](const std::string& p) {
    FILE* f = fopen(p.c_str(), "wb");
    if (f) {
      fwrite(now.data(), 1, now.size(), f);
      fclose(f);
    }
  };
  if (getenv("UPDATE_GOLDEN")) {
    wr(path);
    return;
  }
  Bytes want;
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) {
    wr(std::string("test/golden/") + name + ".actual.png");
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  uint8_t buf[4096];
  size_t k;
  while ((k = fread(buf, 1, sizeof buf, f)) > 0) want.insert(want.end(), buf, buf + k);
  fclose(f);
  if (want != now) {
    wr(std::string("test/golden/") + name + ".actual.png");
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

void test_home_lists_ships_golden() {
  ships_card();
  draw_home();
  TEST_ASSERT_EQUAL(5, sh::home_ship_count());  // the built-in blockfall and coin are installed beside the card's ships
  TEST_ASSERT_EQUAL_STRING("/ships/blackjack.lua", sh::home_ship_path(0));  // sorted
  TEST_ASSERT_EQUAL_STRING("/ships/blockfall.lua", sh::home_ship_path(1));
  TEST_ASSERT_EQUAL_STRING("/ships/clock.lua", sh::home_ship_path(2));
  TEST_ASSERT_EQUAL_STRING("/ships/coin.lua", sh::home_ship_path(3));
  TEST_ASSERT_EQUAL_STRING("/ships/snake.lua", sh::home_ship_path(4));
  // the built-in rows come first: step to the first ship so the golden shows the ships section (divider + ship rows).
  for (int i = 0; i < sh::home_builtin_count(); i++) sh::home_screen.key(input::Key::Next, false);
  sh::home_screen.draw();
  check_golden("home_ships");
  sh::home_screen.leave();
}

void test_home_ok_launches_ship() {
  ships_card();
  sh::push(&sh::home_screen);
  const int clock_pos = sh::home_builtin_count() + 2;
  for (int i = 0; i < clock_pos; i++) sh::home_screen.key(Key::Next, false);  // built-ins, then blackjack, blockfall, clock
  TEST_ASSERT_EQUAL(clock_pos, sh::home_selected());
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  sh::home_screen.key(Key::Ok, false);  // clock
  TEST_ASSERT_TRUE(sh::stack().top() == &lua::ship_screen::screen);
  sh::stack().key(Key::Back, false);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  TEST_ASSERT_EQUAL(clock_pos, sh::home_selected());  // selection survives the round trip
}

void test_home_64_ships_scroll() {
  for (int i = 0; i < 70; i++) {
    char rel[48];
    snprintf(rel, sizeof rel, "/ships/s%02d.lua", i);
    put(rel, "-- @ship S\n");
  }
  mount_card();
  draw_home();
  TEST_ASSERT_EQUAL(64, sh::home_ship_count());
  for (int i = 0; i < 40; i++) sh::home_screen.key(Key::Next, false);
  sh::home_screen.draw();
  sh::home_screen.key(Key::Prev, false);
  sh::home_screen.key(Key::Prev, false);
  for (int i = 0; i < 100; i++) sh::home_screen.key(Key::Prev, false);  // wraps past the top
  sh::home_screen.draw();
  sh::home_screen.leave();
}

void test_home_without_card_has_no_ships() {
  draw_home();
  TEST_ASSERT_EQUAL(0, sh::home_ship_count());
  sh::home_screen.leave();
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_parse_full_header);
  RUN_TEST(test_missing_ship_tag);
  RUN_TEST(test_long_name_is_cut_to_20_bytes);
  RUN_TEST(test_crlf_and_bom);
  RUN_TEST(test_only_first_10_lines);
  RUN_TEST(test_scan_sorted_filtered);
  RUN_TEST(test_scan_caps_at_64);
  RUN_TEST(test_scan_takes_alphabetically_first_64);
  RUN_TEST(test_scan_missing_dir);
  RUN_TEST(test_install_builtin_when_absent);
  RUN_TEST(test_install_builtin_writes_art_files_too);
  RUN_TEST(test_home_installs_builtin_art);
  RUN_TEST(test_home_lists_ships_golden);
  RUN_TEST(test_home_ok_launches_ship);
  RUN_TEST(test_home_64_ships_scroll);
  RUN_TEST(test_home_without_card_has_no_ships);
  return UNITY_END();
}
