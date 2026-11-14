// test_layout (Phase 5.5a, task F2): alignment of every system screen against the layout grid (ui/layout.h).
// Each screen is drawn in the host sim with the geometry recorder on (ui::chrome::rec): every text, icon, hint label,
// row, section and divider reports its box, and the checks below assert the grid rules:
//   - icons / labels / second lines of a list share their column's left edge
//   - right-aligned marks (chevrons, trailing values, signal bars) share a right edge
//   - icons and text are vertically centred on their row (+-1 px); rows are stacked with a constant pitch
//   - text meant to be centred is centred on its axis (+-1 px; ink is checked +-2 px for side bearings)
//   - each hint label is centred in its slot; status-bar items are centred in the bar
// Plus the status-bar battery percent ("87%", "?%", charging bolt) and the redraw-on-change rule.
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/browser.h"
#include "apps/reader.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "apps/wifi.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/host/hooks.h"
#include "hal/net.h"
#include "hal/power.h"
#include "input/keys.h"
#include "lua/ship_screen.h"
#include "sys/otadata.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "ui/chrome.h"
#include "ui/layout.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

namespace apps::shell {
extern const ui::Screen wifitransfer_screen;
extern const ui::Screen library_screen;
void library_reset();
int library_count();
int dock_category_count();
void dock_reset();
}
namespace H = hal::host;
namespace sh = apps::shell;
namespace rec = ui::chrome::rec;
namespace L = ui::layout;
namespace br = apps::book_reader;
namespace bw = apps::browser;
using input::Key;
using apps::Flow;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;
static std::vector<rec::Event> g_ev;
static void hook(const rec::Event& e) { g_ev.push_back(e); }

// ---------------------------------------------------------------------------------------------- fixtures
static Bytes build_image(int markers) {  // same construction as test_shell / test_boot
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
static void put(const std::string& rel, const std::string& body) {
  std::string path = g_tmp + "/sd" + rel;
  for (size_t i = 1; i < path.size(); i++)
    if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(body.data(), 1, body.size(), f);
  fclose(f);
}
static void setup_banks() {
  write_file(g_tmp + "/app1.bin", build_image(1));
  write_file(g_tmp + "/app0.bin", build_image(0));
  Bytes od(0x2000, 0xFF);
  uint8_t e[32];
  sys::otadata::make_entry(6, sys::otadata::New, e);
  memcpy(od.data() + 0x1000, e, 32);
  write_file(g_tmp + "/otadata.bin", od);
  H::ota_set_running(1);
}
static void use_card(bool yes) {
  if (yes) {
    mkdir((g_tmp + "/sd").c_str(), 0755);
    H::fs_set_root((g_tmp + "/sd").c_str());
    hal::fs::mount();
  } else {
    H::fs_set_root(nullptr);
  }
}

void setUp() {
  H::reset_all();
  sys::settings::reset();
  sys::radio::reset();
  sh::reset();
  sh::dock_reset();
  sh::library_reset();
  apps::wifi::reset();
  br::reset();
  bw::reset();
  lua::ship_screen::reset();
  input::set_layout(input::Layout::Default);
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/layout_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  H::ota_set_dir(g_tmp.c_str());
  hal::clock::set(1794571200);  // 2026-11-13 12:00:00 UTC
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
  setup_banks();
  use_card(true);
  g_ev.clear();
  rec::set_hook(hook);
}
void tearDown() {
  rec::set_hook(nullptr);
  input::set_layout(input::Layout::Default);
  lua::ship_screen::reset();
  br::reset();
  bw::reset();
  sh::dock_reset();
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---------------------------------------------------------------------------------------------- pixels
static bool ink_at(int x, int y) {  // logical pixel of the live frame
  int nx, ny;
  if (!gfx::to_native(x, y, board::UI_ORIENTATION, &nx, &ny)) return false;
  return !((hal::display::fb()[ny * gfx::NATIVE_STRIDE + nx / 8] >> (7 - nx % 8)) & 1);
}
// Ink extent (first and last black column) of box rows, searched over the box widened by `pad`. False when no ink.
static bool ink_span(const rec::Box& b, int pad, int* x0, int* x1) {
  *x0 = *x1 = -1;
  for (int x = b.x - pad; x < b.right() + pad; x++)
    for (int y = b.y; y < b.y + b.h; y++)
      if (x >= 0 && x < gfx::W && ink_at(x, y)) {
        if (*x0 < 0) *x0 = x;
        *x1 = x;
        break;
      }
  return *x0 >= 0;
}

// ---------------------------------------------------------------------------------------------- the grid checks
static int absi(int v) { return v < 0 ? -v : v; }
static std::string msg(const char* what, const rec::Event& e) {
  char b[160];
  snprintf(b, sizeof b, "%s (kind %d, box %d,%d %dx%d, text '%s')", what, (int)e.kind, e.box.x, e.box.y, e.box.w, e.box.h,
           e.text);
  return b;
}
#define CHECK(cond, what, e) TEST_ASSERT_TRUE_MESSAGE((cond), msg(what, e).c_str())

struct Opts {
  bool contiguous = true;      // rows / sections / dividers are stacked with no gaps
  bool notes_on_margin = false; // every left-aligned text in the content area starts at MARGIN
  bool ink_centre = true;      // check centred text by its ink as well
};

static void check_rows(const Opts& o) {
  int icon_x = -1, label_x = -1, chev_right = -1, trail_right_c = -1, trail_right_n = -1, signal_right = -1;
  int next_y = -1, rows = 0;
  const int content_bottom = L::SCREEN_H - L::HINT_H;
  for (const rec::Event& e : g_ev) {
    if (e.kind == rec::Kind::Row || e.kind == rec::Kind::Section || e.kind == rec::Kind::Divider)
      CHECK(e.box.y + e.box.h <= content_bottom, "row / section / divider ends above the hint bar", e);
    if (e.kind == rec::Kind::Row) {
      rows++;
      const int row_mid2 = e.box.mid_y2();
      CHECK(e.box.h == (e.two_line ? L::ROW2_H : L::ROW1_H), "row height is ROW1_H / ROW2_H", e);
      if (o.contiguous && next_y >= 0) CHECK(e.box.y == next_y, "rows are stacked with a constant pitch", e);
      next_y = e.box.y + e.box.h;
      if (e.icon.ok) {
        CHECK(e.icon.x == L::ICON_X, "icon column left edge", e);
        if (icon_x >= 0) CHECK(e.icon.x == icon_x, "icons share a left edge", e);
        icon_x = e.icon.x;
        CHECK(absi(e.icon.mid_y2() - row_mid2) <= 2, "icon centred on its row (+-1 px)", e);
      }
      const int tx = e.icon.ok ? L::TEXT_X : L::MARGIN;
      CHECK(e.label.ok && e.label.x == tx, "label in the text column", e);
      if (e.icon.ok) {
        if (label_x >= 0) CHECK(e.label.x == label_x, "labels share a left edge", e);
        label_x = e.label.x;
      }
      if (e.sub.ok) CHECK(e.sub.x == e.label.x, "second line aligns with the label", e);
      // text block (one line: the label; two lines: label + gap + second line) centred on the row, and on the icon
      const int top = e.label.y, bottom = e.sub.ok ? e.sub.y + e.sub.h : e.label.y + e.label.h;
      CHECK(absi((top + bottom) - row_mid2) <= 2, "text block centred on its row (+-1 px)", e);
      if (e.icon.ok) CHECK(absi((top + bottom) - e.icon.mid_y2()) <= 2, "icon centred on its text (+-1 px)", e);
      if (e.chevron.ok) {
        CHECK(e.chevron.right() == L::RIGHT_X && e.chevron.x == L::CHEVRON_X, "chevron right edge", e);
        if (chev_right >= 0) CHECK(e.chevron.right() == chev_right, "chevrons share a right edge", e);
        chev_right = e.chevron.right();
        CHECK(absi(e.chevron.mid_y2() - row_mid2) <= 2, "chevron centred on its row", e);
      }
      if (e.trail.ok) {
        const int want = e.chevron.ok ? L::CHEVRON_X - L::RIGHT_GAP : L::RIGHT_X;
        CHECK(e.trail.right() == want, "trailing value right edge", e);
        int& ref = e.chevron.ok ? trail_right_c : trail_right_n;
        if (ref >= 0) CHECK(e.trail.right() == ref, "trailing values share a right edge", e);
        ref = e.trail.right();
        CHECK(absi(e.trail.mid_y2() - row_mid2) <= 2, "trailing value centred on its row", e);
      }
      if (e.signal.ok) {
        const int want = e.chevron.ok ? L::CHEVRON_X - L::RIGHT_GAP : L::RIGHT_X;
        CHECK(e.signal.right() == want, "signal bars right edge", e);
        if (signal_right >= 0) CHECK(e.signal.right() == signal_right, "signal bars share a right edge", e);
        signal_right = e.signal.right();
        CHECK(absi(e.signal.mid_y2() - row_mid2) <= 2, "signal bars centred on their row", e);
        CHECK(e.label.right() <= e.signal.x, "label does not run under the signal bars", e);
      }
      if (e.pin.ok) CHECK(absi(e.pin.mid_y2() - row_mid2) <= 2, "pin centred on its row", e);
    } else if (e.kind == rec::Kind::Section) {
      CHECK(e.box.h == L::SECTION_H, "section height", e);
      CHECK(e.label.x == L::ICON_X, "section heading on the icon column", e);
      if (o.contiguous && next_y >= 0) CHECK(e.box.y == next_y, "section stacks on the previous row", e);
      next_y = e.box.y + e.box.h;
    } else if (e.kind == rec::Kind::Divider) {
      if (o.contiguous && next_y >= 0) CHECK(e.box.y == next_y, "divider stacks on the previous row", e);
      next_y = e.box.y + e.box.h;
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(rows > 0, "no rows were drawn");
}

static void check_bars_and_text(const Opts& o) {
  const int axis2 = L::SCREEN_W;  // twice the centre
  for (const rec::Event& e : g_ev) {
    if (e.kind == rec::Kind::Text) {
      if (e.align == rec::Align::Center) {
        CHECK(absi(e.box.mid_x2() - 2 * e.anchor) <= 2, "centred text centred on its axis (+-1 px)", e);
        if (o.ink_centre && e.box.w > 0 && strcmp(e.text, "-- attribution") != 0 &&
            strcmp(e.text, "PIN digits") != 0 /* glyph cells: a narrow digit leaves its cell part empty */) {
          int x0, x1;
          if (ink_span(e.box, 3, &x0, &x1)) CHECK(absi((x0 + x1 + 1) - 2 * e.anchor) <= 4, "centred ink within +-2 px", e);
        }
      } else if (e.align == rec::Align::Right) {
        CHECK(e.box.right() == e.anchor, "right-aligned text right edge", e);
      }
      // status bar items centre in the bar above the hairline
      if (e.box.y + e.box.h <= L::TOP_H) CHECK(absi(e.box.mid_y2() - L::TOP_INNER_H) <= 2, "bar text centred in the bar", e);
      if (o.notes_on_margin && e.align == rec::Align::Left && e.box.y > L::TOP_H && e.box.y < L::SCREEN_H - L::HINT_H &&
          e.box.y + e.box.h <= L::SCREEN_H - L::HINT_H - L::STATUS_LINE_H)
        CHECK(e.box.x == L::MARGIN, "note text on the margin", e);
    } else if (e.kind == rec::Kind::Icon) {
      if (e.box.y + e.box.h <= L::TOP_H) CHECK(absi(e.box.mid_y2() - L::TOP_INNER_H) <= 2, "bar icon centred in the bar", e);
    } else if (e.kind == rec::Kind::Hint) {
      const int slot_x0 = e.anchor * L::HINT_SLOT_W;
      CHECK(absi(e.box.mid_x2() - 2 * L::slot_center_x(e.anchor)) <= 2, "hint label centred in its slot (+-1 px)", e);
      CHECK(e.box.x >= slot_x0 && e.box.right() <= slot_x0 + L::HINT_SLOT_W, "hint label inside its slot", e);
      const int band_mid2 = 2 * (L::SCREEN_H - L::HINT_H + 1) + (L::HINT_H - 1);
      CHECK(absi(e.box.mid_y2() - band_mid2) <= 2, "hint label centred in the hint band", e);
    }
  }
  (void)axis2;
}

// Big icons (notes) all start on the margin; headings and paragraphs under them too.
static void check_notes_icon_x() {
  for (const rec::Event& e : g_ev)
    if (e.kind == rec::Kind::Icon && e.box.w == L::ICON_PX_2X) CHECK(e.box.x == L::MARGIN, "note icon on the margin", e);
}

static int count_kind(rec::Kind k) {
  int n = 0;
  for (const rec::Event& e : g_ev) n += e.kind == k;
  return n;
}
// Events keep the first 31 characters of a text: compare that much.
static bool same(const rec::Event& e, const char* s) { return e.kind == rec::Kind::Text && !strncmp(e.text, s, 31); }
static int count_text(const char* s) {
  int n = 0;
  for (const rec::Event& e : g_ev) n += same(e, s);
  return n;
}
static const rec::Event* find_text(const char* s) {
  for (const rec::Event& e : g_ev)
    if (same(e, s)) return &e;
  return nullptr;
}

static void draw(const ui::Screen& s) {
  g_ev.clear();
  s.draw();
}
static void check_screen(const Opts& o = Opts()) {
  check_bars_and_text(o);
  TEST_ASSERT_TRUE_MESSAGE(count_kind(rec::Kind::Hint) + count_kind(rec::Kind::Row) + count_kind(rec::Kind::Text) > 0,
                           "nothing recorded");
}
static void check_list_screen(const Opts& o = Opts()) {
  check_screen(o);
  check_rows(o);
}

// ---------------------------------------------------------------------------------------------- screens
namespace apps::shell {
int home_builtin_count();  // apps/home.cpp test hook
}
void test_home_with_ships_and_pins() {
  sh::push(&sh::home_screen);  // enter() scans /ships (built-ins are installed by the shell at boot; add one here)
  put("/ships/aaa.lua", "-- @ship Alpha\n-- @api 1\n-- @version 1.0\nship.render = function() end\n");
  sh::home_refresh();
  draw(sh::home_screen);
  check_list_screen();
  // pin two entries: pinned rows keep the same trailing right edge as the others
  sh::home_screen.key(Key::Right, false);
  sh::home_screen.key(Key::Next, false);
  sh::home_screen.key(Key::Right, false);
  draw(sh::home_screen);
  check_list_screen();
  bool saw_pin = false, saw_ships_heading = false;
  for (const rec::Event& e : g_ev) saw_pin |= e.kind == rec::Kind::Row && e.pin.ok;
  for (int i = 0; i < sh::home_builtin_count(); i++) sh::home_screen.key(Key::Next, false);  // scroll to the first ship (the "Ships" heading sits above it)
  draw(sh::home_screen);
  check_list_screen();
  for (const rec::Event& e : g_ev) saw_ships_heading |= e.kind == rec::Kind::Section && !strcmp(e.text, "Ships");
  TEST_ASSERT_TRUE(saw_pin);
  TEST_ASSERT_TRUE(saw_ships_heading);
}

void test_home_without_card_has_trailing_values_on_one_edge() {
  use_card(false);
  sh::push(&sh::home_screen);
  draw(sh::home_screen);
  check_list_screen();
  int trails = 0;
  for (const rec::Event& e : g_ev) trails += e.kind == rec::Kind::Row && e.trail.ok;
  TEST_ASSERT_TRUE_MESSAGE(trails >= 3, "'needs SD' trailing values expected");
  TEST_ASSERT_EQUAL(1, count_text("No SD card: Library and ships need one"));
  const rec::Event* st = find_text("No SD card: Library and ships need one");
  TEST_ASSERT_EQUAL(L::MARGIN, st->box.x);
}

void test_settings_and_time_pages() {
  sh::push(&sh::settings_screen);
  draw(sh::settings_screen);
  check_list_screen();
  int sections = count_kind(rec::Kind::Section);
  TEST_ASSERT_TRUE_MESSAGE(sections >= 2, "General and Reading headings visible at the top");
  for (int i = 0; i < 15; i++) sh::settings_screen.key(Key::Next, false);  // down to About (the last of 16 rows): the list scrolls
  draw(sh::settings_screen);
  check_list_screen();
  TEST_ASSERT_NOT_NULL(find_text("About"));
  for (int i = 0; i < 15; i++) sh::settings_screen.key(Key::Prev, false);
  draw(sh::settings_screen);
  check_list_screen();
  TEST_ASSERT_NOT_NULL(find_text("Time"));
  sh::settings_screen.key(Key::Ok, false);  // Time page
  const ui::Screen* top = sh::stack().top();
  TEST_ASSERT_TRUE(top != &sh::settings_screen);
  draw(*top);
  Opts o;
  o.contiguous = false;  // an intro paragraph precedes the rows
  check_list_screen(o);
}

void test_library_list_and_empty() {
  put("/books/Alpha.epub", "aaa");
  put("/books/Beta Long Title That Needs Cutting To Fit The Row Width.txt", "bbbbbbbb");
  put("/books/Gamma.epub", "g");
  sh::push(&sh::library_screen);  // enter() scans /books
  TEST_ASSERT_EQUAL(3, sh::library_count());
  draw(sh::library_screen);
  check_list_screen();
  int rows = 0, selected = 0;
  for (const rec::Event& e : g_ev) {
    rows += e.kind == rec::Kind::Row;
    selected += e.kind == rec::Kind::Row && e.selected;
  }
  TEST_ASSERT_EQUAL(3, rows);
  TEST_ASSERT_EQUAL(1, selected);
  sh::library_screen.key(Key::Next, false);
  draw(sh::library_screen);
  check_list_screen();
  sh::reset();
  // empty card: the note text sits on the margin
  std::string cmd = "rm -rf '" + g_tmp + "/sd/books'";
  (void)!system(cmd.c_str());
  sh::push(&sh::library_screen);
  TEST_ASSERT_EQUAL(0, sh::library_count());
  draw(sh::library_screen);
  Opts o;
  o.notes_on_margin = true;
  check_screen(o);
  TEST_ASSERT_NOT_NULL(find_text("No books yet"));
  sh::reset();
}

void test_transfer_menu_and_usb_drive() {
  sh::push(&sh::transfer_screen);
  draw(sh::transfer_screen);
  check_list_screen();
  sh::push(&sh::usbdrive_screen);
  Opts o;
  o.notes_on_margin = true;
  draw(sh::usbdrive_screen);
  check_screen(o);
  check_notes_icon_x();
  sh::usbdrive_screen.key(Key::Ok, false);  // start: Active
  draw(sh::usbdrive_screen);
  check_screen(o);
  check_notes_icon_x();
}

void test_wifi_transfer_screens() {
  Opts o;
  o.notes_on_margin = true;
  // no card
  use_card(false);
  sh::wifitransfer_screen.enter();
  draw(sh::wifitransfer_screen);
  check_screen(o);
  check_notes_icon_x();
  sh::wifitransfer_screen.leave();
  // card, no Wi-Fi: the copy points at Wi-Fi on Home (Settings has no Wi-Fi row)
  use_card(true);
  sh::wifitransfer_screen.enter();
  draw(sh::wifitransfer_screen);
  check_screen(o);
  check_notes_icon_x();
  TEST_ASSERT_NOT_NULL(find_text("Connect in Wi-Fi on the Home screen,"));
  for (const rec::Event& e : g_ev) TEST_ASSERT_TRUE_MESSAGE(!strstr(e.text, "Settings"), "no mention of Settings");
  sh::wifitransfer_screen.leave();
  // joined: the PIN / URL screen is centred
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
  sh::wifitransfer_screen.enter();
  draw(sh::wifitransfer_screen);
  check_screen();
  TEST_ASSERT_EQUAL(1, count_text("PIN"));
  TEST_ASSERT_EQUAL(1, count_text("PIN digits"));
  TEST_ASSERT_EQUAL(1, count_text("shipwright.local"));
  int centred = 0;
  for (const rec::Event& e : g_ev) centred += e.kind == rec::Kind::Text && e.align == rec::Align::Center;
  TEST_ASSERT_TRUE_MESSAGE(centred >= 4, "PIN label, digits, intro lines, URL");
  sh::wifitransfer_screen.leave();
}

static hal::net::Ap ap(const char* s, int8_t rssi, bool open = false) {
  hal::net::Ap a{};
  strncpy(a.ssid, s, 32);
  a.rssi = rssi;
  a.open = open;
  return a;
}
static void settle_wifi() {
  for (int i = 0; i < 4; i++) {
    sh::wifi_screen.draw();
    sh::wifi_screen.tick();
  }
}

void test_wifi_screens() {
  H::net_set_aps({ap("Cafe", -80), ap("HomeNet", -45), ap("A Network With A Very Long Name Indeed", -70, true),
                  ap("Neighbour", -62)});
  sh::wifi_screen.enter();
  {  // scanning note
    g_ev.clear();
    sh::wifi_screen.draw();
    Opts o;
    o.notes_on_margin = true;
    check_screen(o);
  }
  settle_wifi();
  draw(sh::wifi_screen);
  check_list_screen();
  int signals = 0;
  for (const rec::Event& e : g_ev) signals += e.kind == rec::Kind::Row && e.signal.ok;
  TEST_ASSERT_TRUE_MESSAGE(signals >= 3, "signal bars on the in-range rows");
  // password screen: prompt on the margin under the bar
  sh::wifi_screen.key(Key::Ok, false);  // HomeNet or Cafe is secured: password phase
  for (int i = 0; i < 3 && apps::wifi::phase() != apps::wifi::Phase::Password; i++) {
    sh::wifi_screen.key(Key::Next, false);
    sh::wifi_screen.key(Key::Ok, false);
  }
  TEST_ASSERT_TRUE_MESSAGE(apps::wifi::phase() == apps::wifi::Phase::Password, "the Wi-Fi flow reaches the password prompt");
  {
    draw(sh::wifi_screen);
    check_screen();
    int prompts = 0;
    for (const rec::Event& e : g_ev)
      if (e.kind == rec::Kind::Text && strncmp(e.text, "Password:", 9) == 0) {
        prompts++;
        TEST_ASSERT_EQUAL(L::MARGIN, e.box.x);
        TEST_ASSERT_EQUAL(L::TOP_H + L::PROMPT_TOP, e.box.y);
      }
    TEST_ASSERT_TRUE_MESSAGE(prompts > 0, "password prompt drawn");
  }
  sh::wifi_screen.leave();
}

void test_dock_screens() {
  // a cached catalogue (served offline): two categories, three items
  const std::string good = std::string("\"size\":10,\"sha256\":\"") + std::string(64, 'a') + "\"";
  put("/cache/dock/catalog.json",
      "{\"dock\":1,\"base\":\"https://dock.test/dock/\",\"items\":["
      "{\"id\":\"snake\",\"kind\":\"ship\",\"title\":\"Snake\",\"version\":\"1.0.0\",\"path\":\"ships/snake.lua\",\"summary\":\"Classic "
      "snake on a dot grid.\",\"author\":\"Shipwright\",\"tags\":[\"game\"]," + good + "},"
      "{\"id\":\"cards\",\"kind\":\"ship\",\"title\":\"Blackjack\",\"version\":\"1.2.0\",\"path\":\"ships/bj.lua\",\"tags\":[\"game\"]," + good + "},"
      "{\"id\":\"clock\",\"kind\":\"ship\",\"title\":\"Pocket Clock\",\"version\":\"0.3.0\",\"path\":\"ships/clock.lua\",\"tags\":[\"tool\"]," + good + "}]}");
  sh::push(&sh::home_screen);
  sh::push(&sh::dock_screen);
  for (int i = 0; i < 3; i++) {
    sh::dock_screen.draw();
    sh::dock_screen.tick();
  }
  draw(sh::dock_screen);
  Opts o;
  TEST_ASSERT_TRUE_MESSAGE(sh::dock_category_count() > 0, "the cached catalogue must load");
  check_list_screen(o);  // categories with counts and the Refresh row
  sh::dock_screen.key(Key::Ok, false);  // open the first category: two-line item rows
  draw(sh::dock_screen);
  check_list_screen();
  sh::dock_screen.key(Key::Ok, false);  // detail
  draw(sh::dock_screen);
  check_screen();
  bool saw_button_label = false;
  for (const rec::Event& e : g_ev)
    if (e.kind == rec::Kind::Text && e.align == rec::Align::Center) saw_button_label = true;
  TEST_ASSERT_TRUE_MESSAGE(saw_button_label, "the install button label is centred text");
}

void test_browser_home() {
  sh::push(&sh::home_screen);
  sh::push(&apps::browser::browser_screen);
  draw(apps::browser::browser_screen);
  Opts o;
  o.contiguous = true;
  check_list_screen(o);
}

// ---------------------------------------------------------------------------------------------- reader, browser, ships
static void copy_fixture(const char* from, const std::string& card_rel) {
  FILE* a = fopen(from, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(a, from);
  std::string body;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, a)) > 0) body.append(buf, n);
  fclose(a);
  put(card_rel, body);
}
static void rkey(Key k, bool held = false) { br::reader_screen.key(k, held); }

void test_reader_menu_chapters_marks_and_error() {
  copy_fixture("test/fixtures/epub3_nav.epub", "/books/nav.epub");
  copy_fixture("test/fixtures/broken.epub", "/books/broken.epub");
  sh::push(&sh::home_screen);
  TEST_ASSERT_TRUE(br::open("/books/nav.epub"));
  TEST_ASSERT_EQUAL((int)br::Mode::Page, (int)br::mode());
  draw(br::reader_screen);
  check_screen();  // the page itself: top bar + hint bar
  TEST_ASSERT_TRUE(count_kind(rec::Kind::Hint) > 0);
  rkey(Key::Ok);
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
  draw(br::reader_screen);
  check_list_screen();
  TEST_ASSERT_NOT_NULL(find_text("Menu"));
  rkey(Key::Next);  // Chapters
  rkey(Key::Ok);
  TEST_ASSERT_EQUAL((int)br::Mode::Chapters, (int)br::mode());
  draw(br::reader_screen);
  check_list_screen();
  rkey(Key::Back);  // back to the menu
  TEST_ASSERT_EQUAL((int)br::Mode::Menu, (int)br::mode());
  rkey(Key::Next);
  rkey(Key::Next);
  rkey(Key::Next);  // Add bookmark (Resume, Chapters, Search, Add)
  rkey(Key::Ok);
  TEST_ASSERT_EQUAL(1, br::mark_count());
  draw(br::reader_screen);
  check_list_screen();
  rkey(Key::Next);  // Bookmarks
  rkey(Key::Ok);
  TEST_ASSERT_EQUAL((int)br::Mode::Marks, (int)br::mode());
  draw(br::reader_screen);
  check_list_screen();  // two-line bookmark rows
  int two_line = 0;
  for (const rec::Event& e : g_ev) two_line += e.kind == rec::Kind::Row && e.two_line;
  TEST_ASSERT_TRUE_MESSAGE(two_line >= 1, "bookmark rows have two lines");
  sh::reset();
  br::reset();
  // a book that cannot be opened: the error note sits on the margin
  sh::push(&sh::home_screen);
  br::open("/books/broken.epub");
  TEST_ASSERT_EQUAL((int)br::Mode::Error, (int)br::mode());
  draw(br::reader_screen);
  Opts o;
  o.notes_on_margin = true;
  check_screen(o);
}

static void settle_browser() {
  for (int i = 0; i < 4; i++) {
    bw::browser_screen.draw();
    bw::browser_screen.tick();
  }
}

void test_browser_page_and_links() {
  TEST_ASSERT_TRUE(H::net_load_fixtures("test/fixtures/web/fixtures.json"));
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "secret", 1000));
  sh::push(&sh::home_screen);
  TEST_ASSERT_TRUE(bw::open_url("https://example.com/news/"));
  settle_browser();
  TEST_ASSERT_EQUAL((int)bw::Mode::Page, (int)bw::mode());
  draw(bw::browser_screen);
  check_screen();
  TEST_ASSERT_TRUE(count_kind(rec::Kind::Hint) == 4);
  bw::browser_screen.key(Key::Ok, false);  // numbered links
  TEST_ASSERT_EQUAL((int)bw::Mode::Links, (int)bw::mode());
  draw(bw::browser_screen);
  check_list_screen();
  TEST_ASSERT_TRUE_MESSAGE(count_kind(rec::Kind::Section) >= 1, "'Links on this page' heading");
  // a cached page carries the status line "cached, updated ..."
  bw::browser_screen.key(Key::Back, false);
  hal::net::wifi_off();
  bw::browser_screen.key(Key::Back, false);  // Home
  TEST_ASSERT_EQUAL((int)bw::Mode::Home, (int)bw::mode());
}

void test_lua_ship_screen() {
  put("/ships/t.lua",
      "local sel = 1\n"
      "function ship.render(ui)\n"
      "  ui.status('status line')\n"
      "  for i = 1, 40 do ui.item('Row number ' .. i, {selected = (i == sel)}) end\n"
      "  ui.hints({'back', 'ok', 'left', 'right'})\n"
      "end\n"
      "function ship.press(k) if k == 'down' then sel = sel + 1 end end\n");
  sh::push(&sh::home_screen);
  lua::ship_screen::set_ship("/ships/t.lua");
  sh::push(&lua::ship_screen::screen);
  TEST_ASSERT_TRUE(lua::ship_screen::active());
  draw(lua::ship_screen::screen);
  check_screen();
  TEST_ASSERT_TRUE_MESSAGE(count_kind(rec::Kind::Hint) == 4, "the ship's four hints sit in their slots");
  lua::ship_screen::screen.key(Key::Next, false);
  draw(lua::ship_screen::screen);
  check_screen();
  // an erroring ship draws the error screen on the same chrome
  sh::reset();
  lua::ship_screen::reset();
  put("/ships/e.lua", "function ship.render(ui) error('boom') end\n");
  sh::push(&sh::home_screen);
  lua::ship_screen::set_ship("/ships/e.lua");
  sh::push(&lua::ship_screen::screen);
  draw(lua::ship_screen::screen);
  check_screen();
}

// ---------------------------------------------------------------------------------------------- hint bar under remaps
// The label of logical key K is drawn above the physical button that produces K (input::slot_for), so the hints stay
// truthful under SwapSides (Prev/Next swapped: the four hint slots are Back/Ok/Left/Right, none moves) and LeftHanded
// (Left/Right swapped as well: slots 2 and 3 trade labels).
static void hint_bar_for(input::Layout lay, int want_slot_of[4] /* back, ok, left, right */) {
  input::set_layout(lay);
  g_ev.clear();
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  apps::sysui::hint_bar(p, "back", "ok", "left", "right");
  TEST_ASSERT_EQUAL(4, count_kind(rec::Kind::Hint));
  const char* names[4] = {"back", "ok", "left", "right"};
  bool seen[4] = {false, false, false, false};
  for (const rec::Event& e : g_ev) {
    if (e.kind != rec::Kind::Hint) continue;
    TEST_ASSERT_TRUE(e.anchor >= 0 && e.anchor < 4);
    TEST_ASSERT_FALSE_MESSAGE(seen[e.anchor], "two labels in one slot");
    seen[e.anchor] = true;
    int k = -1;
    for (int i = 0; i < 4; i++)
      if (!strcmp(e.text, names[i])) k = i;
    TEST_ASSERT_TRUE(k >= 0);
    CHECK(e.anchor == want_slot_of[k], "label is above the button that produces its key", e);
    // geometry: centred in its slot, inside it, centred in the band (same rules as every hint bar)
    CHECK(absi(e.box.mid_x2() - 2 * L::slot_center_x(e.anchor)) <= 2, "hint label centred in its slot (+-1 px)", e);
    CHECK(e.box.x >= e.anchor * L::HINT_SLOT_W && e.box.right() <= (e.anchor + 1) * L::HINT_SLOT_W, "hint inside its slot", e);
  }
  for (int i = 0; i < 4; i++) TEST_ASSERT_TRUE_MESSAGE(seen[i], "every slot carries a label");
}

void test_hint_bar_geometry_under_remaps() {
  int def[4] = {0, 1, 2, 3};
  hint_bar_for(input::Layout::Default, def);
  int swap[4] = {0, 1, 2, 3};  // the side keys are not in the hint bar: nothing moves
  hint_bar_for(input::Layout::SwapSides, swap);
  int lefty[4] = {0, 1, 3, 2};  // Left and Right trade places
  hint_bar_for(input::Layout::LeftHanded, lefty);
  // the same through a full screen (the status-bar and hint recorder checks apply on the remapped bar)
  input::set_layout(input::Layout::LeftHanded);
  sh::push(&sh::home_screen);
  draw(sh::home_screen);
  check_screen();
  input::set_layout(input::Layout::SwapSides);
  draw(sh::home_screen);
  check_screen();
}

void test_diagnostics_chrome() {
  sh::push(&sh::diagnostics_screen);
  draw(sh::diagnostics_screen);
  check_screen();  // top bar + hint bar; the body is plain label / value text
  TEST_ASSERT_EQUAL(2, count_kind(rec::Kind::Hint));  // "back" and "hold: power"
}

// Sleep (lock) screen: quote lines, attribution, tagline and the status line are centred on the screen axis.
static jmp_buf g_jmp;
static bool g_slept = false;
static void on_deep_sleep() {
  g_slept = true;
  longjmp(g_jmp, 1);
}
static bool run_until_sleep(int max_steps) {
  g_slept = false;
  H::power_set_deep_sleep_hook(on_deep_sleep);
  if (setjmp(g_jmp) == 0) {
    for (int i = 0; i < max_steps; i++) {
      sh::loop_once();
      hal::power::idle(10);
    }
  }
  H::power_set_deep_sleep_hook(nullptr);
  return g_slept;
}

static void sleep_screen_checks(int min_centred) {
  Opts o;
  check_screen(o);
  int centred = 0;
  for (const rec::Event& e : g_ev) centred += e.kind == rec::Kind::Text && e.align == rec::Align::Center;
  TEST_ASSERT_TRUE_MESSAGE(centred >= min_centred, "quote lines, attribution, tagline, status line / flat message");
}

void test_sleep_screen_is_centred() {
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  for (int i = 0; i < 3; i++) sh::loop_once();
  g_ev.clear();
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE_MESSAGE(run_until_sleep(700), "Power never slept");
  sleep_screen_checks(5);  // 2+ quote lines, attribution, tagline, status line
  TEST_ASSERT_NOT_NULL(find_text("just ship it!"));
}

void test_battery_flat_screen_is_centred() {
  H::power_set_battery({true, 2, 3300, false});
  g_ev.clear();
  TEST_ASSERT_EQUAL((int)Flow::Run, (int)sh::boot());
  sleep_screen_checks(3);
  TEST_ASSERT_NOT_NULL(find_text("Battery flat"));
}

// ---------------------------------------------------------------------------------------------- status bar battery
static void draw_bar(const char* title = "Test") {
  g_ev.clear();
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  apps::sysui::top_bar(p, title);
}

void test_battery_percent_sits_left_of_the_icon() {
  draw_bar();
  const rec::Event* pct = find_text("87%");
  TEST_ASSERT_NOT_NULL(pct);
  TEST_ASSERT_EQUAL((int)rec::Align::Right, (int)pct->align);
  // the battery icon is the Icon event nearest the right edge that is 26+3 wide
  const rec::Event* batt = nullptr;
  for (const rec::Event& e : g_ev)
    if (e.kind == rec::Kind::Icon && e.box.w == L::BATT_W + L::BATT_NUB_W) batt = &e;
  TEST_ASSERT_NOT_NULL(batt);
  TEST_ASSERT_EQUAL(batt->box.x - L::BATT_TEXT_GAP, pct->box.right());
  // nothing overlaps: title < wifi < percent < icon < clock
  const rec::Event* title = find_text("Test");
  TEST_ASSERT_NOT_NULL(title);
  TEST_ASSERT_TRUE(title->box.right() < pct->box.x);
  const rec::Event* clk = nullptr;
  for (const rec::Event& e : g_ev)
    if (e.kind == rec::Kind::Text && e.align == rec::Align::Right && e.anchor == L::RIGHT_X) clk = &e;
  TEST_ASSERT_NOT_NULL(clk);
  TEST_ASSERT_TRUE(batt->box.right() < clk->box.x);
  check_bars_and_text(Opts());
}

void test_battery_unknown_shows_question_mark() {
  H::power_set_battery({false, 0, 0, false});
  draw_bar();
  TEST_ASSERT_NOT_NULL(find_text("?%"));
  H::power_set_battery({true, 100, 4200, false});
  draw_bar();
  TEST_ASSERT_NOT_NULL(find_text("100%"));
  const rec::Event* title = find_text("Test");
  const rec::Event* pct = find_text("100%");
  TEST_ASSERT_TRUE(title->box.right() < pct->box.x);
  H::power_set_battery({true, 0, 3000, false});
  draw_bar();
  TEST_ASSERT_NOT_NULL(find_text("0%"));
}

void test_charging_bolt_is_part_of_the_icon() {
  draw_bar();
  const rec::Event* plain = nullptr;
  for (const rec::Event& e : g_ev)
    if (e.kind == rec::Kind::Icon && e.box.w == L::BATT_W + L::BATT_NUB_W) plain = &e;
  TEST_ASSERT_NOT_NULL(plain);
  const int body_x = plain->box.x;
  H::power_set_battery({true, 87, 4012, true});
  draw_bar();
  const rec::Event* bolt = nullptr;
  for (const rec::Event& e : g_ev)
    if (e.kind == rec::Kind::Icon && e.box.w == L::BATT_BOLT_W + L::BATT_W + L::BATT_NUB_W) bolt = &e;
  TEST_ASSERT_NOT_NULL(bolt);
  TEST_ASSERT_EQUAL(body_x, bolt->box.x + L::BATT_BOLT_W);  // the body stays where it was; the bolt grows leftwards
  int ink = 0;
  for (int y = bolt->box.y; y < bolt->box.y + L::BATT_H; y++)
    for (int x = bolt->box.x; x < bolt->box.x + L::BATT_BOLT_W - 1; x++) ink += ink_at(x, y);
  TEST_ASSERT_TRUE_MESSAGE(ink > 20, "bolt pixels");
  TEST_ASSERT_NOT_NULL(find_text("87%"));
}

void test_status_bar_redraws_only_when_the_integer_percent_changes() {
  TEST_ASSERT_FALSE_MESSAGE(apps::sysui::battery_changed(), "false before any top bar was drawn");
  draw_bar();
  TEST_ASSERT_FALSE(apps::sysui::battery_changed());
  H::power_set_battery({true, 87, 3990, false});  // millivolts move, the percent does not
  TEST_ASSERT_FALSE(apps::sysui::battery_changed());
  H::power_set_battery({true, 87, 4012, true});   // charging flag alone: same percent
  TEST_ASSERT_FALSE(apps::sysui::battery_changed());
  H::power_set_battery({true, 86, 3980, false});
  TEST_ASSERT_TRUE(apps::sysui::battery_changed());
  draw_bar();
  TEST_ASSERT_FALSE(apps::sysui::battery_changed());
  H::power_set_battery({false, 0, 0, false});
  TEST_ASSERT_TRUE(apps::sysui::battery_changed());
  draw_bar();
  TEST_ASSERT_FALSE(apps::sysui::battery_changed());
}

void test_grid_constants_are_consistent() {
  TEST_ASSERT_EQUAL(L::MARGIN + L::ICON_PX + L::ICON_GAP, L::TEXT_X);
  TEST_ASSERT_EQUAL(L::SCREEN_W - L::MARGIN, L::RIGHT_X);
  TEST_ASSERT_EQUAL(4 * L::HINT_SLOT_W, L::SCREEN_W);
  TEST_ASSERT_EQUAL(L::TOP_H, ui::chrome::TOP_H);
  TEST_ASSERT_EQUAL(L::HINT_H, ui::chrome::HINT_H);
  TEST_ASSERT_EQUAL(L::MARGIN, ui::chrome::MARGIN);
  for (int i = 0; i < 4; i++) TEST_ASSERT_EQUAL(L::slot_center_x(i), ui::chrome::slot_center_x(i));
  TEST_ASSERT_EQUAL(L::ROW1_H, apps::sysui::ROW1_H);
  TEST_ASSERT_EQUAL(L::ROW2_H, apps::sysui::ROW2_H);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_grid_constants_are_consistent);
  RUN_TEST(test_home_with_ships_and_pins);
  RUN_TEST(test_home_without_card_has_trailing_values_on_one_edge);
  RUN_TEST(test_settings_and_time_pages);
  RUN_TEST(test_library_list_and_empty);
  RUN_TEST(test_transfer_menu_and_usb_drive);
  RUN_TEST(test_wifi_transfer_screens);
  RUN_TEST(test_wifi_screens);
  RUN_TEST(test_dock_screens);
  RUN_TEST(test_browser_home);
  RUN_TEST(test_reader_menu_chapters_marks_and_error);
  RUN_TEST(test_browser_page_and_links);
  RUN_TEST(test_lua_ship_screen);
  RUN_TEST(test_hint_bar_geometry_under_remaps);
  RUN_TEST(test_diagnostics_chrome);
  RUN_TEST(test_sleep_screen_is_centred);
  RUN_TEST(test_battery_flat_screen_is_centred);
  RUN_TEST(test_battery_percent_sits_left_of_the_icon);
  RUN_TEST(test_battery_unknown_shows_question_mark);
  RUN_TEST(test_charging_bolt_is_part_of_the_icon);
  RUN_TEST(test_status_bar_redraws_only_when_the_integer_percent_changes);
  return UNITY_END();
}
