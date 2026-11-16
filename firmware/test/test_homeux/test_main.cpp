// test_homeux (Phase 8.5, task N6): Home grouping with the one Connect entry and its own list (pinning works there
// too), distinct News / Pages icons, and Settings > Lock screen > Quiet hours (on/off and the start and end time
// pickers). Goldens: test/golden/home_*.png, connect_*.png, quiet_*.png (byte-compared; a mismatch writes
// <name>.actual.png; UPDATE_GOLDEN=1 rewrites).
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/news.h"
#include "apps/shell.h"
#include "gfx/icons.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "sys/quietwake.h"
#include "sys/settings.h"
#include "sys/usage.h"

namespace apps::shell {
int home_ship_count();
int home_selected();
int home_pin_count();
int home_builtin_count();
int home_frequent_count();
int home_position_of(const char* label);
const char* library_message();
bool library_now_reading();
}  // namespace apps::shell

namespace sh = apps::shell;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;

static void mount_card() {
  mkdir((g_tmp + "/sd").c_str(), 0755);
  hal::host::fs_set_root((g_tmp + "/sd").c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}

void setUp() {
  hal::host::reset_all();
  sys::settings::reset();
  sh::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/homeux_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::clock::set(1794571200);
  hal::host::power_set_battery({true, 87, 4012, false});
  mount_card();
}
void tearDown() {
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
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

static void key(Key k) { sh::stack().key(k, false); }
static void draw() { sh::stack().top()->draw(); }
static void open_home() {
  sh::push(&sh::home_screen);
  draw();
}
static void next_to(const char* label) {
  const int n = sh::home_position_of(label);
  TEST_ASSERT_TRUE_MESSAGE(n >= 0, label);
  for (int guard = 0; sh::home_selected() != n && guard < 100; guard++) key(Key::Next);
  TEST_ASSERT_EQUAL(n, sh::home_selected());
}

// ---------------------------------------------------------------- Home
void test_home_groups_and_has_one_connect_entry() {
  open_home();
  const char* order[] = {"Now Reading", "Library",  "Browser", "Dock",  "Calendar", "Weather",  "Clock",    "Timer",
                         "Reminders", "Focus",  "Files", "Stats",    "Connect",  "Settings", "Diagnostics"};
  int prev = -1;
  for (const char* l : order) {
    const int p = sh::home_position_of(l);
    TEST_ASSERT_TRUE_MESSAGE(p > prev, l);
    prev = p;
  }
  TEST_ASSERT_EQUAL((int)(sizeof order / sizeof order[0]), sh::home_builtin_count());
  // The connected apps are in the Connect list, not on Home.
  for (const char* l : {"News", "Pages", "Messages", "Companion", "Gmail", "Drive", "Connections", "Wi-Fi", "Transfer", "Harbor"})
    TEST_ASSERT_EQUAL_MESSAGE(-1, sh::home_position_of(l), l);
  check_golden("home_top");
  for (int i = 0; i < 12; i++) key(Key::Next);  // Connect
  draw();
  check_golden("home_connect_row");
}

void test_now_reading_row_is_first_in_reading_and_opens_library() {
  open_home();
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Now Reading"));
  TEST_ASSERT_EQUAL(1, sh::home_position_of("Library"));
  key(Key::Ok);  // no book read yet: the list with a note
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::now_reading_screen);
  TEST_ASSERT_FALSE(sh::library_now_reading());
  TEST_ASSERT_EQUAL_STRING("No book read yet", sh::library_message());
}

void test_news_and_pages_have_different_icons() {
  const gfx::Icon* news = gfx::icon("news");
  const gfx::Icon* pages = gfx::icon("message");
  const gfx::Icon* connect = gfx::icon("connect");
  TEST_ASSERT_NOT_NULL(news);
  TEST_ASSERT_NOT_NULL(pages);
  TEST_ASSERT_NOT_NULL(connect);
  TEST_ASSERT_TRUE(memcmp(news->x1, pages->x1, 72) != 0);
  TEST_ASSERT_TRUE(memcmp(connect->x1, pages->x1, 72) != 0);
}

// ---------------------------------------------------------------- Connect
void test_connect_opens_its_own_list_and_back_returns() {
  open_home();
  next_to("Connect");
  const int sel = sh::home_selected();
  key(Key::Ok);
  const ui::Screen* connect = sh::stack().top();
  TEST_ASSERT_TRUE(connect != &sh::home_screen);
  draw();
  check_golden("connect_list");
  key(Key::Ok);  // the first row: News
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::news::news_screen);
  key(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == connect);  // back lands on the Connect list, not on Home
  key(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  TEST_ASSERT_EQUAL(sel, sh::home_selected());
  // Back on Home is still a no-op.
  key(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

void test_pinning_a_connect_item_puts_it_on_home() {
  open_home();
  next_to("Connect");
  key(Key::Ok);
  key(Key::Next);  // Pages
  key(Key::Right);  // pin
  draw();
  check_golden("connect_pinned");
  char pins[64];
  sys::settings::get_str("home.pins", pins, sizeof pins);
  TEST_ASSERT_EQUAL_STRING("Pages", pins);
  key(Key::Back);
  TEST_ASSERT_EQUAL(1, sh::home_pin_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Pages"));  // pinned: first on Home
  while (sh::home_selected() != 0) key(Key::Prev);
  draw();
  check_golden("home_pinned_connect_item");
  // Unpin again from the list.
  next_to("Connect");
  key(Key::Ok);  // the list remembers its selection (Pages)
  key(Key::Right);
  TEST_ASSERT_EQUAL(0, sh::home_pin_count());
  key(Key::Back);
  TEST_ASSERT_EQUAL(0, sh::home_pin_count());
  TEST_ASSERT_EQUAL(-1, sh::home_position_of("Pages"));
}


// ---------------------------------------------------------------- Frequent (Phase 10, H1)
static bool usage_file_exists() { return hal::fs::exists(sys::usage::PATH); }
static void seed(const char* id, int launches) {
  for (int i = 0; i < launches; i++) TEST_ASSERT_TRUE(sys::usage::record_launch(id));
}
static void launch(const char* label) {  // the user opens an item from Home and comes back
  next_to(label);
  key(Key::Ok);
  TEST_ASSERT_TRUE(sh::stack().top() != &sh::home_screen);
  sh::pop();
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}
static void add_ship(const char* file, const char* name) {
  mkdir((g_tmp + "/sd/ships").c_str(), 0755);
  FILE* f = fopen((g_tmp + "/sd/ships/" + file).c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fprintf(f, "-- @ship %s\nreturn 1\n", name);
  fclose(f);
}

void test_frequent_fresh_install_has_no_section() {
  open_home();
  TEST_ASSERT_EQUAL(0, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Now Reading"));
  TEST_ASSERT_FALSE(usage_file_exists());  // browsing writes nothing
  seed("Clock", 1);  // one launch is under the threshold
  sh::reset();
  open_home();
  TEST_ASSERT_EQUAL(0, sh::home_frequent_count());
}

void test_launch_from_home_counts_once_and_moves_the_item_up_on_return() {
  open_home();
  launch("Timer");
  sys::usage::Table t;
  TEST_ASSERT_TRUE(sys::usage::load(t));
  TEST_ASSERT_EQUAL(1, t.n);
  TEST_ASSERT_EQUAL_STRING("Timer", t.e[0].id);
  TEST_ASSERT_EQUAL_UINT32(1000, t.e[0].score);
  TEST_ASSERT_EQUAL(0, sh::home_frequent_count());  // 1 launch: no section yet
  launch("Timer");
  TEST_ASSERT_TRUE(sys::usage::load(t));
  TEST_ASSERT_EQUAL_UINT32(2000, t.e[0].score);
  TEST_ASSERT_EQUAL(1, sh::home_frequent_count());  // recomputed on return from the app
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Timer"));
  TEST_ASSERT_EQUAL(0, sh::home_selected());  // the selection follows the item that was open (now the first row)
  draw();
  const std::string before = [] {
    std::string x;
    sys::usage::Table u;
    sys::usage::load(u);
    return sys::usage::serialize(u);
  }();
  // Browsing never writes: delete the file, move around, pin and unpin, rescan; it stays absent.
  hal::fs::remove(sys::usage::PATH);
  for (int i = 0; i < 6; i++) key(Key::Next);
  key(Key::Prev);
  key(Key::Right);
  key(Key::Right);
  sh::home_refresh();
  TEST_ASSERT_FALSE(usage_file_exists());
  TEST_ASSERT_TRUE(before.size() > 0);
}

void test_os_initiated_opens_are_not_counted() {
  open_home();
  // An alarm dialog, a wake resume or the lock screen push their screens themselves, never through Home's Ok.
  sh::push(&sh::settings_screen);
  sh::pop();
  sh::push(&sh::diagnostics_screen);
  sh::pop();
  TEST_ASSERT_FALSE(usage_file_exists());
  // A wake restart (sh::reset, then Home again) counts nothing either.
  sh::reset();
  open_home();
  TEST_ASSERT_FALSE(usage_file_exists());
  // The Connect row only opens a list: not a launch. An item inside the list is.
  next_to("Connect");
  key(Key::Ok);
  TEST_ASSERT_FALSE(usage_file_exists());
  key(Key::Ok);  // News (needs the card, which is mounted here)
  TEST_ASSERT_TRUE(usage_file_exists());
  sys::usage::Table t;
  TEST_ASSERT_TRUE(sys::usage::load(t));
  TEST_ASSERT_EQUAL(1, t.n);
  TEST_ASSERT_EQUAL_STRING("News", t.e[0].id);
}

void test_frequent_top_four_in_score_order_and_golden() {
  seed("Clock", 3);
  seed("Files", 2);
  seed("Timer", 2);  // ties with Files: launched later, listed first
  seed("Stats", 1);  // under the threshold
  open_home();
  TEST_ASSERT_EQUAL(3, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Clock"));
  TEST_ASSERT_EQUAL(1, sh::home_position_of("Timer"));
  TEST_ASSERT_EQUAL(2, sh::home_position_of("Files"));
  TEST_ASSERT_EQUAL(0, sh::home_selected());  // selection starts on the first row
  check_golden("home_frequent");
  seed("Stats", 1);
  seed("Library", 4);
  seed("Weather", 5);
  sh::reset();
  open_home();
  TEST_ASSERT_EQUAL(4, sh::home_frequent_count());  // at most four
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Weather"));
  TEST_ASSERT_EQUAL(1, sh::home_position_of("Library"));
  TEST_ASSERT_EQUAL(2, sh::home_position_of("Clock"));
  TEST_ASSERT_TRUE(sh::home_position_of("Files") > 3);  // fifth: back in its normal group
  check_golden("home_frequent_four");
}

void test_frequent_order_is_frozen_while_home_is_in_use() {
  seed("Clock", 3);
  seed("Timer", 2);
  open_home();
  TEST_ASSERT_EQUAL(2, sh::home_frequent_count());
  // Usage changes behind Home's back (something else counted launches): nothing moves while the user browses.
  seed("Files", 6);
  for (int i = 0; i < 5; i++) {
    key(Key::Next);
    TEST_ASSERT_EQUAL(0, sh::home_position_of("Clock"));
    TEST_ASSERT_EQUAL(1, sh::home_position_of("Timer"));
    TEST_ASSERT_TRUE(sh::home_position_of("Files") > 1);
  }
  sh::home_refresh();  // a rescan (Dock install, upload) keeps the order too
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Clock"));
  TEST_ASSERT_EQUAL(2, sh::home_frequent_count());
  // Returning from an app recomputes.
  sh::push(&sh::settings_screen);
  sh::pop();
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Files"));
  TEST_ASSERT_EQUAL(3, sh::home_frequent_count());
}

void test_pinned_items_are_not_in_frequent() {
  seed("Clock", 3);
  seed("Timer", 2);
  sys::settings::set_str("home.pins", "Clock");
  open_home();
  TEST_ASSERT_EQUAL(1, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Timer"));  // Frequent above Pinned
  TEST_ASSERT_EQUAL(1, sh::home_position_of("Clock"));
  // Pinning a Frequent row moves it under Pinned at once; unpinning puts it back (the frozen list is not refilled).
  key(Key::Right);
  TEST_ASSERT_EQUAL(0, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(2, sh::home_pin_count());
  key(Key::Right);  // selection followed Timer: unpin
  TEST_ASSERT_EQUAL(1, sh::home_pin_count());
  TEST_ASSERT_EQUAL(1, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Timer"));
}

void test_removed_ship_skips_frequent() {
  add_ship("mine.lua", "Mine");
  seed("mine.lua", 4);
  seed("Clock", 2);
  open_home();
  TEST_ASSERT_EQUAL(2, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("mine.lua"));  // a ship row looks like any other
  draw();
  check_golden("home_frequent_ship");
  TEST_ASSERT_EQUAL(0, unlink((g_tmp + "/sd/ships/mine.lua").c_str()));
  sh::home_refresh();  // rescan while Home is up: the ship row is gone, the others do not move
  TEST_ASSERT_EQUAL(1, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(-1, sh::home_position_of("mine.lua"));
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Clock"));
  sh::reset();
  open_home();  // and after a restart
  TEST_ASSERT_EQUAL(1, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Clock"));
}

void test_frequent_setting_off_hides_the_section_and_row_toggles_it() {
  seed("Clock", 3);
  sh::push(&sh::settings_screen);
  draw();
  key(Key::Prev);  // the last Settings row is Frequent apps
  draw();
  check_golden("settings_frequent_row");
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("home.frequent", 1));  // default on
  key(Key::Ok);
  TEST_ASSERT_EQUAL(0, sys::settings::get_int("home.frequent", 1));
  sh::pop();  // push() of Home is the root here; open it fresh
  sh::reset();
  open_home();
  TEST_ASSERT_EQUAL(0, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Now Reading"));
  TEST_ASSERT_TRUE(usage_file_exists());  // off hides the section; the counts stay
  sh::push(&sh::settings_screen);
  key(Key::Prev);
  key(Key::Ok);
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("home.frequent", 1));
  sh::pop();
  TEST_ASSERT_EQUAL(1, sh::home_frequent_count());
}

void test_frequent_survives_a_reboot() {
  open_home();
  launch("Clock");
  launch("Clock");
  launch("Clock");
  sh::reset();  // power cycle: only the card file is left
  sys::settings::reset();
  open_home();
  TEST_ASSERT_EQUAL(1, sh::home_frequent_count());
  TEST_ASSERT_EQUAL(0, sh::home_position_of("Clock"));
}

void test_corrupt_usage_file_is_ignored() {
  mkdir((g_tmp + "/sd/data").c_str(), 0755);
  FILE* f = fopen((g_tmp + "/sd/data/usage.json").c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fputs("{\"v\":1,\"q\":3,\"e\":[[\"Clock\",3000,", f);  // cut off mid-write
  fclose(f);
  open_home();
  TEST_ASSERT_EQUAL(0, sh::home_frequent_count());
  launch("Clock");  // and the next launch starts a clean table
  sys::usage::Table t;
  TEST_ASSERT_TRUE(sys::usage::load(t));
  TEST_ASSERT_EQUAL(1, t.n);
}

// ---------------------------------------------------------------- Quiet hours
static void open_quiet_page() {
  sh::push(&sh::settings_screen);
  draw();
  key(Key::Prev);  // the list wraps: the last row is Frequent apps (Phase 10, H1)
  key(Key::Prev);  // then Wi-Fi stays on (session 1)
  key(Key::Prev);  // then Update (Phase 9)
  key(Key::Prev);  // the one before it is Lock screen
  key(Key::Ok);
  key(Key::Next);
  key(Key::Next);  // Quiet hours
  draw();
  check_golden("quiet_lock_row");
  key(Key::Ok);
  draw();
}

void test_quiet_hours_page_toggle_and_defaults() {
  sys::quietwake::set_quiet_hours(true);
  open_quiet_page();
  check_golden("quiet_page");  // On, Starts at 23:00, Ends at 07:00 (the defaults)
  key(Key::Ok);                // the first row toggles
  TEST_ASSERT_FALSE(sys::quietwake::quiet_hours_enabled());
  draw();
  check_golden("quiet_page_off");
  key(Key::Ok);
  TEST_ASSERT_TRUE(sys::quietwake::quiet_hours_enabled());
  key(Key::Back);  // back to Lock screen
  draw();
  check_golden("quiet_lock_row_on");
}

void test_quiet_time_pickers_step_and_save() {
  sys::quietwake::set_quiet_hours(true);
  open_quiet_page();
  TEST_ASSERT_EQUAL(23 * 60, sys::settings::get_int("lock.qfrom", 23 * 60));
  key(Key::Next);  // Starts at
  key(Key::Ok);    // open the picker
  key(Key::Left);  // 22:45
  key(Key::Prev);  // 21:45
  draw();
  check_golden("quiet_picker");
  TEST_ASSERT_FALSE(sys::settings::has("lock.qfrom"));  // nothing is stored until Ok
  key(Key::Ok);
  TEST_ASSERT_EQUAL(21 * 60 + 45, sys::settings::get_int("lock.qfrom"));
  key(Key::Next);  // Ends at
  key(Key::Ok);
  for (int i = 0; i < 4; i++) key(Key::Right);  // 08:00
  key(Key::Ok);
  TEST_ASSERT_EQUAL(8 * 60, sys::settings::get_int("lock.qto"));
  // Back cancels a picker without leaving the page and without saving.
  key(Key::Ok);
  key(Key::Next);  // 09:00
  key(Key::Back);
  TEST_ASSERT_EQUAL(8 * 60, sys::settings::get_int("lock.qto"));
  TEST_ASSERT_TRUE(sh::stack().top() != &sh::home_screen && sh::stack().top() != &sh::settings_screen);
  draw();
  check_golden("quiet_page_custom");
  // The times wrap around midnight.
  key(Key::Prev);  // Starts at
  key(Key::Ok);
  for (int i = 0; i < 4 * 22; i++) key(Key::Right);  // 21:45 + 22 h = 19:45 (wrapped)
  key(Key::Ok);
  TEST_ASSERT_EQUAL(19 * 60 + 45, sys::settings::get_int("lock.qfrom"));
  // Persisted on the card.
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  TEST_ASSERT_EQUAL(19 * 60 + 45, sys::settings::get_int("lock.qfrom"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_home_groups_and_has_one_connect_entry);
  RUN_TEST(test_now_reading_row_is_first_in_reading_and_opens_library);
  RUN_TEST(test_news_and_pages_have_different_icons);
  RUN_TEST(test_connect_opens_its_own_list_and_back_returns);
  RUN_TEST(test_pinning_a_connect_item_puts_it_on_home);
  RUN_TEST(test_frequent_fresh_install_has_no_section);
  RUN_TEST(test_launch_from_home_counts_once_and_moves_the_item_up_on_return);
  RUN_TEST(test_os_initiated_opens_are_not_counted);
  RUN_TEST(test_frequent_top_four_in_score_order_and_golden);
  RUN_TEST(test_frequent_order_is_frozen_while_home_is_in_use);
  RUN_TEST(test_pinned_items_are_not_in_frequent);
  RUN_TEST(test_removed_ship_skips_frequent);
  RUN_TEST(test_frequent_setting_off_hides_the_section_and_row_toggles_it);
  RUN_TEST(test_frequent_survives_a_reboot);
  RUN_TEST(test_corrupt_usage_file_is_ignored);
  RUN_TEST(test_quiet_hours_page_toggle_and_defaults);
  RUN_TEST(test_quiet_time_pickers_step_and_save);
  return UNITY_END();
}
