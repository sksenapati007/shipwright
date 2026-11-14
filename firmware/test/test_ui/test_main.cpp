// test_ui (Phase 2, task 2B): display list limits, wrapping, scroll-into-view, screen stack, keyboard navigation and
// the five widget goldens. Goldens: test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png;
// UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>

#include "hal/host/hooks.h"
#include <vector>

#include "gfx/png_out.h"
#include "gfx/target.h"
#include "ui/dl.h"
#include "ui/dl_render.h"
#include "ui/screen.h"
#include "ui/widgets.h"

using input::Key;

static uint8_t g_fb[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
alignas(8) static uint8_t g_arena[ui::DisplayList::ARENA_BYTES];
static ui::DisplayList dl;

void setUp() {
  memset(g_fb, 0xFF, sizeof g_fb);
  TEST_ASSERT_TRUE(dl.bind(g_arena, sizeof g_arena));
}
void tearDown() {}

// ---------------- goldens ----------------
typedef std::vector<uint8_t> Bytes;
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
static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(g_fb, logical);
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
  Bytes want;
  if (!read_file(path, want)) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

// ---------------- display list limits ----------------
void test_dl_entry_overflow_at_257() {
  for (int i = 0; i < 256; i++) TEST_ASSERT_TRUE_MESSAGE(dl.note("x"), "entries 1..256 are accepted");
  TEST_ASSERT_EQUAL(256, (int)dl.count());
  TEST_ASSERT_FALSE(dl.overflowed());
  TEST_ASSERT_FALSE_MESSAGE(dl.note("x"), "entry 257 is refused");
  TEST_ASSERT_TRUE(dl.overflowed());
  TEST_ASSERT_EQUAL(256, (int)dl.count());
  TEST_ASSERT_FALSE_MESSAGE(dl.divider(), "the frame stays invalid after an overflow");
  dl.clear();
  TEST_ASSERT_FALSE(dl.overflowed());
  TEST_ASSERT_TRUE(dl.divider());
}

void test_dl_string_overflow_at_32kb() {
  static char big[32769];
  memset(big, 'a', sizeof big - 1);
  big[32768] = 0;
  big[32767] = 0;  // 32767 chars + NUL = exactly 32768 bytes
  TEST_ASSERT_TRUE_MESSAGE(dl.para(big), "32,768 bytes of strings fit exactly");
  TEST_ASSERT_EQUAL(32768, (int)dl.string_bytes());
  TEST_ASSERT_FALSE_MESSAGE(dl.note(""), "even an empty string needs its NUL");
  TEST_ASSERT_TRUE(dl.overflowed());

  dl.clear();
  big[32767] = 'a';  // 32768 chars: 32,769 bytes with the NUL
  TEST_ASSERT_FALSE(dl.para(big));
  TEST_ASSERT_EQUAL(0, (int)dl.count());
  TEST_ASSERT_EQUAL(0, (int)dl.string_bytes());

  dl.clear();
  big[16382] = 0;  // two strings of 16,382 + NUL = 32,766 bytes, then one more that cannot fit
  TEST_ASSERT_TRUE(dl.para(big));
  TEST_ASSERT_TRUE(dl.para(big));
  TEST_ASSERT_TRUE(dl.note("a"));  // 2 bytes: total exactly 32,768
  TEST_ASSERT_FALSE(dl.note("b"));
}

void test_dl_argument_validation() {
  TEST_ASSERT_FALSE(dl.space(-1));
  TEST_ASSERT_FALSE(dl.space(201));
  TEST_ASSERT_TRUE(dl.space(200));
  TEST_ASSERT_FALSE(dl.grid(33, 1, "x", nullptr));
  TEST_ASSERT_FALSE(dl.grid(2, 2, "abc", nullptr));  // cells must be cols*rows long
  TEST_ASSERT_TRUE(dl.grid(32, 32, std::string(1024, ' ').c_str()));
  static char qr[302];
  memset(qr, 'q', 301);
  qr[301] = 0;
  TEST_ASSERT_FALSE(dl.qr(qr));
  qr[300] = 0;
  TEST_ASSERT_TRUE(dl.qr(qr));
  const char* bad[] = {"AS", "1"};
  TEST_ASSERT_FALSE(dl.hand(bad, 2));
  const char* ok[] = {"AS", "10H", "??"};
  TEST_ASSERT_TRUE(dl.hand(ok, 3, "You"));
  TEST_ASSERT_FALSE(dl.overflowed());  // invalid arguments never latch the overflow
}

void test_dl_arena_fits_budget() {
  TEST_ASSERT_TRUE(ui::DisplayList::ARENA_BYTES <= budget::UI_DISPLAY_LIST_ARENA);
  ui::DisplayList other;
  static uint8_t tiny[100];
  TEST_ASSERT_FALSE(other.bind(tiny, sizeof tiny));
}

// ---------------- wrapping ----------------
void test_wrap_line_counts() {
  gfx::Target t(g_fb);
  using gfx::Font;
  TEST_ASSERT_EQUAL(1, ui::wrap_lines(t, "", Font::Body, 448));
  TEST_ASSERT_EQUAL(1, ui::wrap_lines(t, "Hello world", Font::Body, 448));
  TEST_ASSERT_EQUAL(4, ui::wrap_lines(t, "one\ntwo\n\nx", Font::Body, 448));  // four paragraphs, one empty
  const char* text =
      "The quick brown fox jumps over the lazy dog and keeps running across the field until the sun goes down.";
  const int wide = ui::wrap_lines(t, text, Font::Body, 448);
  const int narrow = ui::wrap_lines(t, text, Font::Body, 200);
  TEST_ASSERT_TRUE(wide >= 2);
  TEST_ASSERT_TRUE(narrow > wide);
  // Every wrapped line fits: re-measure by counting lines per word budget (a width as wide as the whole text is one line).
  TEST_ASSERT_EQUAL(1, ui::wrap_lines(t, text, Font::Body, t.text_width(text, Font::Body) + 4));
  // One unbreakable word wider than the line breaks by character.
  TEST_ASSERT_TRUE(ui::wrap_lines(t, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", Font::Body, 200) >= 3);
}

void test_wrapped_paragraph_height_grows() {
  dl.para("short");
  ui::RenderInfo a = ui::render(dl, g_fb);
  dl.clear();
  dl.para("The quick brown fox jumps over the lazy dog and keeps running across the field until the sun goes down.");
  ui::RenderInfo b = ui::render(dl, g_fb);
  gfx::Target t(g_fb);
  TEST_ASSERT_TRUE(b.content_h > a.content_h);
  const int lines = ui::wrap_lines(t, "The quick brown fox jumps over the lazy dog and keeps running across the field until the sun goes down.",
                                   gfx::Font::Body, 448);
  TEST_ASSERT_EQUAL((lines - 1) * (t.line_h(gfx::Font::Body) + 2), b.content_h - a.content_h);
}

// ---------------- scrolling ----------------
static void build_items(int n, int selected) {
  dl.clear();
  dl.status("Status");
  dl.heading("Items");
  char buf[24];
  for (int i = 0; i < n; i++) {
    snprintf(buf, sizeof buf, "Item %d", i);
    dl.item(buf, i == selected, i % 3 == 0 ? "value" : nullptr);
  }
  dl.footer("Ok select");
}

void test_selected_item_scrolls_into_view() {
  build_items(40, 0);
  ui::RenderInfo r = ui::render(dl, g_fb, 0);
  TEST_ASSERT_TRUE(r.has_selected);
  TEST_ASSERT_TRUE(r.selected_visible);
  TEST_ASSERT_EQUAL(0, r.scroll);
  TEST_ASSERT_TRUE(r.content_h > r.view_h);  // genuinely longer than the screen

  build_items(40, 35);
  r = ui::render(dl, g_fb, 0);
  TEST_ASSERT_TRUE(r.scroll > 0);
  TEST_ASSERT_TRUE(r.selected_visible);
  TEST_ASSERT_TRUE(r.sel_bottom <= r.scroll + r.view_h);
  TEST_ASSERT_EQUAL(r.sel_bottom - r.view_h, r.scroll);  // minimal scroll: the row sits at the bottom edge
  const int at35 = r.scroll;

  build_items(40, 36);  // one row further: the window moves by exactly one row
  r = ui::render(dl, g_fb, at35);
  TEST_ASSERT_TRUE(r.selected_visible);
  TEST_ASSERT_TRUE(r.scroll > at35);
  TEST_ASSERT_EQUAL(r.sel_bottom - r.view_h, r.scroll);

  build_items(40, 34);  // moving back up inside the window does not scroll
  r = ui::render(dl, g_fb, at35);
  TEST_ASSERT_EQUAL(at35, r.scroll);

  build_items(40, 20);  // selection above the window: it scrolls up to the row
  r = ui::render(dl, g_fb, at35);
  TEST_ASSERT_TRUE(r.selected_visible);
  TEST_ASSERT_EQUAL(r.sel_top, r.scroll);

  build_items(40, 1);  // near the top: shown from the very top
  r = ui::render(dl, g_fb, at35);
  TEST_ASSERT_EQUAL(0, r.scroll);
}

void test_status_and_footer_stay_fixed() {
  build_items(40, 39);
  ui::render(dl, g_fb, 0);
  // The status band is white except for its own text and rule; content must not have drawn black over rows 0..1 at x=0.
  gfx::Target probe(g_fb);
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(g_fb, logical);
  // Row just under the status rule is the top of the scrolling band: the rule itself is at STATUS_H-2.
  const int rule_y = ui::widgets::STATUS_H - 2;
  TEST_ASSERT_EQUAL_HEX8(0x00, logical[rule_y * gfx::LOGICAL_STRIDE + 3]);  // x=24..31 is inside the rule (16..463)
  const int foot_y = gfx::H - ui::widgets::FOOTER_H;
  TEST_ASSERT_EQUAL_HEX8(0x00, logical[foot_y * gfx::LOGICAL_STRIDE + 3]);
}

// ---------------- screen stack ----------------
static std::vector<std::string> g_log;
#define MK(NAME)                                                   \
  static void NAME##_enter() { g_log.push_back(#NAME ".enter"); }  \
  static void NAME##_leave() { g_log.push_back(#NAME ".leave"); }  \
  static void NAME##_key(Key k, bool h) { g_log.push_back(std::string(#NAME ".key") + (h ? "H" : "") + std::to_string((int)k)); } \
  static void NAME##_tick() { g_log.push_back(#NAME ".tick"); }    \
  static void NAME##_draw() { g_log.push_back(#NAME ".draw"); }    \
  static const ui::Screen NAME = {NAME##_enter, NAME##_key, NAME##_tick, NAME##_draw, NAME##_leave};
MK(A)
MK(B)
MK(C)
static const ui::Screen kEmpty = {nullptr, nullptr, nullptr, nullptr, nullptr};

static std::string joined() {
  std::string s;
  for (auto& e : g_log) s += (s.empty() ? "" : " ") + e;
  return s;
}

void test_screen_stack_push_pop() {
  g_log.clear();
  ui::ScreenStack st;
  TEST_ASSERT_TRUE(st.push(&A));
  TEST_ASSERT_EQUAL_STRING("A.enter", joined().c_str());
  g_log.clear();
  TEST_ASSERT_TRUE(st.push(&B));
  TEST_ASSERT_EQUAL_STRING("A.leave B.enter", joined().c_str());
  g_log.clear();
  st.key(Key::Ok, false);
  st.key(Key::Back, true);
  st.tick();
  st.draw();
  TEST_ASSERT_EQUAL_STRING("B.key2 B.keyH1 B.tick B.draw", joined().c_str());
  g_log.clear();
  TEST_ASSERT_TRUE(st.pop());
  TEST_ASSERT_EQUAL_STRING("B.leave A.enter", joined().c_str());
  TEST_ASSERT_EQUAL(1, st.depth());
  TEST_ASSERT_EQUAL_PTR(&A, st.top());
  TEST_ASSERT_FALSE_MESSAGE(st.pop(), "the root screen cannot be popped");
  g_log.clear();
  TEST_ASSERT_TRUE(st.replace(&C));
  TEST_ASSERT_EQUAL_STRING("A.leave C.enter", joined().c_str());
  TEST_ASSERT_EQUAL(1, st.depth());
}

void test_screen_stack_depth_and_dirty() {
  ui::ScreenStack st;
  TEST_ASSERT_FALSE(st.dirty());
  for (int i = 0; i < ui::ScreenStack::DEPTH; i++) TEST_ASSERT_TRUE(st.push(&kEmpty));  // null callbacks are fine
  TEST_ASSERT_EQUAL(6, st.depth());
  TEST_ASSERT_FALSE_MESSAGE(st.push(&kEmpty), "the stack holds 6");
  TEST_ASSERT_FALSE(st.push(nullptr));
  TEST_ASSERT_TRUE(st.dirty());
  st.draw();
  TEST_ASSERT_FALSE(st.dirty());
  st.mark_dirty();
  TEST_ASSERT_TRUE(st.dirty());
  g_log.clear();
  ui::ScreenStack s2;
  s2.push(&A);
  s2.push(&B);
  s2.push(&C);
  g_log.clear();
  TEST_ASSERT_TRUE(s2.pop_to_root());
  TEST_ASSERT_EQUAL_STRING("C.leave B.leave A.enter", joined().c_str());
  TEST_ASSERT_EQUAL(1, s2.depth());
}

// ---------------- keyboard ----------------
static uint32_t press(ui::Keyboard& kb, Key k, bool held = false) { return (uint32_t)kb.key(k, held); }

// Moves the focus to a key matching the predicate using only key presses: sweep the row with Right, then step down.
template <class P>
static bool focus(ui::Keyboard& kb, P pred) {
  for (int row = 0; row < 8; row++) {
    for (int c = 0; c < 14; c++) {
      const freeink::ui::KeyboardKey* k = kb.focused_key();
      if (k && pred(*k)) return true;
      press(kb, Key::Right);
    }
    press(kb, Key::Next);
  }
  return false;
}
static bool type_char(ui::Keyboard& kb, char ch) {
  const bool found = focus(kb, [ch](const freeink::ui::KeyboardKey& k) {
    return k.kind == freeink::ui::KeyKind::Normal && k.output && k.output[0] == ch && k.output[1] == 0;
  });
  if (found) press(kb, Key::Ok);
  return found;
}

void test_keyboard_navigation_types_string() {
  ui::Keyboard kb;
  kb.open("Name", "");
  TEST_ASSERT_EQUAL_STRING("", kb.text());
  TEST_ASSERT_TRUE(type_char(kb, 'h'));
  TEST_ASSERT_TRUE(type_char(kb, 'i'));
  TEST_ASSERT_EQUAL_STRING("hi", kb.text());
  TEST_ASSERT_TRUE(type_char(kb, '7'));  // number row is on
  TEST_ASSERT_EQUAL_STRING("hi7", kb.text());
  // Delete removes the last character.
  TEST_ASSERT_TRUE(focus(kb, [](const freeink::ui::KeyboardKey& k) { return k.kind == freeink::ui::KeyKind::Delete; }));
  press(kb, Key::Ok);
  TEST_ASSERT_EQUAL_STRING("hi", kb.text());
  // Back cancels, Ok on the Ok key submits.
  TEST_ASSERT_TRUE(focus(kb, [](const freeink::ui::KeyboardKey& k) { return k.kind == freeink::ui::KeyKind::Ok; }));
  TEST_ASSERT_EQUAL((int)ui::Keyboard::Result::Submit, (int)kb.key(Key::Ok, false));
  TEST_ASSERT_EQUAL((int)ui::Keyboard::Result::Cancel, (int)kb.key(Key::Back, false));
  TEST_ASSERT_EQUAL_STRING("hi", kb.text());
}

// Masked mode (Wi-Fi password): dots for every character, the last typed one visible for ~1 s or until the next key.
void test_keyboard_masked_shows_last_character_for_a_second() {
  ui::Keyboard kb;
  kb.open("Pw", "", 63, true);
  TEST_ASSERT_FALSE(kb.masked());
  kb.set_masked(true);
  TEST_ASSERT_TRUE(kb.masked());
  ui::Keyboard::MaskedView v = kb.masked_view();
  TEST_ASSERT_EQUAL(0, v.chars);
  TEST_ASSERT_EQUAL_STRING("", v.last);
  TEST_ASSERT_TRUE(type_char(kb, 'a'));
  v = kb.masked_view();
  TEST_ASSERT_EQUAL(1, v.chars);
  TEST_ASSERT_EQUAL_STRING("a", v.last);
  TEST_ASSERT_TRUE(type_char(kb, 'b'));  // the next key: 'a' is a dot now, 'b' shows
  v = kb.masked_view();
  TEST_ASSERT_EQUAL(2, v.chars);
  TEST_ASSERT_EQUAL_STRING("b", v.last);
  TEST_ASSERT_EQUAL_STRING("ab", kb.text());  // the real text is untouched
  // Not yet a second: tick changes nothing. After a second the last character is hidden and tick asks for a redraw once.
  hal::host::advance_ms(900);
  TEST_ASSERT_EQUAL((int)ui::Keyboard::Result::None, (int)kb.tick());
  TEST_ASSERT_EQUAL_STRING("b", kb.masked_view().last);
  hal::host::advance_ms(200);
  TEST_ASSERT_EQUAL((int)ui::Keyboard::Result::Changed, (int)kb.tick());
  TEST_ASSERT_EQUAL_STRING("", kb.masked_view().last);
  TEST_ASSERT_EQUAL(2, kb.masked_view().chars);
  TEST_ASSERT_EQUAL((int)ui::Keyboard::Result::None, (int)kb.tick());
  // Delete hides the character that is left; an unmasked keyboard never masks or ticks.
  TEST_ASSERT_TRUE(type_char(kb, 'c'));
  TEST_ASSERT_TRUE(focus(kb, [](const freeink::ui::KeyboardKey& k) { return k.kind == freeink::ui::KeyKind::Delete; }));
  press(kb, Key::Ok);
  TEST_ASSERT_EQUAL(2, kb.masked_view().chars);
  TEST_ASSERT_EQUAL_STRING("", kb.masked_view().last);
  kb.open("Plain", "xyz");  // open() resets the mode
  TEST_ASSERT_FALSE(kb.masked());
  TEST_ASSERT_EQUAL((int)ui::Keyboard::Result::None, (int)kb.tick());
}

void test_keyboard_masked_multibyte_counts_characters() {
  ui::Keyboard kb;
  kb.open("Pw", "pa\xC3\xA9", 63, true);  // "paé": 3 characters, 4 bytes
  kb.set_masked(true);
  const ui::Keyboard::MaskedView v = kb.masked_view();
  TEST_ASSERT_EQUAL(3, v.chars);
  TEST_ASSERT_EQUAL_STRING("", v.last);  // nothing was typed yet: no reveal for the initial text
}

void test_keyboard_shift_is_one_shot_and_symbols() {
  ui::Keyboard kb;
  kb.open("Pw", "", 127, false);
  TEST_ASSERT_TRUE(focus(kb, [](const freeink::ui::KeyboardKey& k) { return k.kind == freeink::ui::KeyKind::Shift; }));
  press(kb, Key::Ok);
  TEST_ASSERT_TRUE(type_char(kb, 'Q'));
  TEST_ASSERT_TRUE_MESSAGE(type_char(kb, 'w'), "shift applied to one character only");
  TEST_ASSERT_EQUAL_STRING("Qw", kb.text());
  TEST_ASSERT_TRUE(focus(kb, [](const freeink::ui::KeyboardKey& k) { return k.kind == freeink::ui::KeyKind::Mode; }));
  press(kb, Key::Ok);
  TEST_ASSERT_TRUE(type_char(kb, '@'));
  TEST_ASSERT_EQUAL_STRING("Qw@", kb.text());
}

void test_keyboard_length_cap_and_clear() {
  ui::Keyboard kb;
  kb.open("PIN", "", 2, true);
  TEST_ASSERT_TRUE(type_char(kb, '1'));
  TEST_ASSERT_TRUE(type_char(kb, '2'));
  TEST_ASSERT_TRUE(type_char(kb, '3'));
  TEST_ASSERT_EQUAL_STRING("12", kb.text());
  TEST_ASSERT_TRUE(focus(kb, [](const freeink::ui::KeyboardKey& k) { return k.kind == freeink::ui::KeyKind::Delete; }));
  kb.key(Key::Ok, true);  // held delete clears
  TEST_ASSERT_EQUAL_STRING("", kb.text());
}

// ---------------- list view and dialog ----------------
static void row_fn(void*, int i, ui::ListView::Row* r) {
  static char buf[8][24];
  static int n = 0;
  char* b = buf[n++ & 7];
  snprintf(b, 24, "Row number %d", i);
  r->label = b;
  r->value = (i % 2) ? "on" : nullptr;
}

void test_listview_selection_and_scroll() {
  ui::Canvas c(g_fb);
  c.clear();
  ui::ListView lv;
  lv.set(30, row_fn, nullptr);
  TEST_ASSERT_FALSE(lv.key(Key::Ok));
  TEST_ASSERT_TRUE(lv.key(Key::Prev));  // wraps to the last row
  TEST_ASSERT_EQUAL(29, lv.selected());
  TEST_ASSERT_TRUE(lv.key(Key::Next));
  TEST_ASSERT_EQUAL(0, lv.selected());
  const int rows = lv.visible_rows(500, c);
  TEST_ASSERT_TRUE(rows > 3 && rows < 30);
  lv.select(rows + 4);
  lv.draw(c, 0, 100, gfx::W, 500);
  TEST_ASSERT_TRUE(lv.top() > 0);
  TEST_ASSERT_TRUE(lv.selected() >= lv.top() && lv.selected() < lv.top() + rows);
  TEST_ASSERT_EQUAL(rows + 4 - rows + 1, lv.top());  // minimal scroll: selection on the last visible row
  lv.select(0);
  lv.draw(c, 0, 100, gfx::W, 500);
  TEST_ASSERT_EQUAL(0, lv.top());
}

void test_dialog_keys() {
  ui::Dialog d;
  const char* o[] = {"Cancel", "Delete"};
  d.open("Delete file?", "This cannot be undone.", o, 2, 0);
  TEST_ASSERT_EQUAL((int)ui::Dialog::Kind::None, (int)d.key(Key::Right).kind);
  TEST_ASSERT_EQUAL(1, d.selected());
  ui::Dialog::Result r = d.key(Key::Ok);
  TEST_ASSERT_EQUAL((int)ui::Dialog::Kind::Chosen, (int)r.kind);
  TEST_ASSERT_EQUAL(1, r.index);
  TEST_ASSERT_EQUAL((int)ui::Dialog::Kind::Cancel, (int)d.key(Key::Back).kind);
  d.key(Key::Right);  // wraps
  TEST_ASSERT_EQUAL(0, d.selected());
}

// ---------------- goldens ----------------
void test_golden_list() {
  dl.status("Settings                                  87%");
  dl.heading("Settings");
  dl.item("Display", false, "Fast");
  dl.item("Sleep timer", false, "10 min");
  dl.item("Wi-Fi", false, "Home");
  dl.item("Clock", true, "UTC+2", "clock");
  dl.item("Diagnostics");
  dl.item("A label that is much too long to fit on one row of the list at all", false, "x");
  dl.divider();
  dl.note("Hold Ok on an item for more.");
  dl.footer("Prev/Next move   Ok select   Back leave");
  ui::render(dl, g_fb);
  check_golden("ui_list");
}

void test_golden_list_scrolled() {
  build_items(40, 35);
  ui::render(dl, g_fb);
  check_golden("ui_list_scrolled");
}

void test_golden_listview() {
  ui::Canvas c(g_fb);
  c.clear();
  ui::ListView lv;
  lv.set(30, row_fn, nullptr);
  lv.select(5);
  lv.draw(c, 0, 60, gfx::W, 640);
  check_golden("ui_listview");
}

void test_golden_dialog() {
  dl.heading("Files");
  for (int i = 0; i < 8; i++) {
    char b[24];
    snprintf(b, sizeof b, "book_%d.epub", i);
    dl.item(b, i == 2);
  }
  ui::render(dl, g_fb);
  ui::Canvas c(g_fb);
  ui::Dialog d;
  const char* o[] = {"Cancel", "Delete"};
  d.open("Delete file?", "book_2.epub will be removed from the card. This cannot be undone.", o, 2, 1);
  d.draw(c);
  check_golden("ui_dialog");
}

void test_golden_keyboard() {
  ui::Canvas c(g_fb);
  ui::Keyboard kb;
  kb.open("Wi-Fi password", "");
  TEST_ASSERT_TRUE(type_char(kb, 'h'));
  TEST_ASSERT_TRUE(type_char(kb, 'i'));
  TEST_ASSERT_TRUE(type_char(kb, '4'));
  kb.draw(c);
  check_golden("ui_keyboard");
}

void test_golden_grid() {
  // A 12 x 14 board: walls, dots, a snake, a star and some digits.
  const char* cells =
      "############"
      "#o   o    o#"
      "#  @@@@    #"
      "#     @    #"
      "#  o  @@@  #"
      "#         @#"
      "#    *    @#"
      "#  0 1 2 3 #"
      "#  4 5 6 7 #"
      "#  8 9     #"
      "#o   o   o #"
      "#          #"
      "#    ##    #"
      "############";
  dl.status("Snake");
  dl.align(ui::Align::Center);
  dl.grid(12, 14, cells, "Score 140");
  dl.note("Eat the dots");
  dl.footer("Prev/Next/Left/Right steer   Back quit");
  ui::render(dl, g_fb);
  check_golden("ui_grid");
}

void test_golden_hand() {
  dl.status("Blackjack");
  dl.heading("Dealer");
  const char* dealer[] = {"KH", "??"};
  dl.hand(dealer, 2, "Dealer shows 10");
  dl.divider();
  dl.heading("You");
  const char* you[] = {"AS", "10H", "7D", "QC", "2S", "9H", "5C"};
  dl.hand(you, 7, "Total 44");
  dl.align(ui::Align::Center);
  dl.para("Bust! Press Ok to deal again.");
  dl.footer("Ok deal   Back quit");
  ui::render(dl, g_fb);
  check_golden("ui_hand");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_dl_entry_overflow_at_257);
  RUN_TEST(test_dl_string_overflow_at_32kb);
  RUN_TEST(test_dl_argument_validation);
  RUN_TEST(test_dl_arena_fits_budget);
  RUN_TEST(test_wrap_line_counts);
  RUN_TEST(test_wrapped_paragraph_height_grows);
  RUN_TEST(test_selected_item_scrolls_into_view);
  RUN_TEST(test_status_and_footer_stay_fixed);
  RUN_TEST(test_screen_stack_push_pop);
  RUN_TEST(test_screen_stack_depth_and_dirty);
  RUN_TEST(test_keyboard_navigation_types_string);
  RUN_TEST(test_keyboard_masked_shows_last_character_for_a_second);
  RUN_TEST(test_keyboard_masked_multibyte_counts_characters);
  RUN_TEST(test_keyboard_shift_is_one_shot_and_symbols);
  RUN_TEST(test_keyboard_length_cap_and_clear);
  RUN_TEST(test_listview_selection_and_scroll);
  RUN_TEST(test_dialog_keys);
  RUN_TEST(test_golden_list);
  RUN_TEST(test_golden_list_scrolled);
  RUN_TEST(test_golden_listview);
  RUN_TEST(test_golden_dialog);
  RUN_TEST(test_golden_keyboard);
  RUN_TEST(test_golden_grid);
  RUN_TEST(test_golden_hand);
  return UNITY_END();
}
