// Dictionary screen (Phase 7.5, task R2); see apps/dictionary.h. The definition (plain text from reader/dict) is word
// wrapped once per lookup into line offsets, then drawn a page of lines at a time on the chrome. The text and the line
// table live in one PSRAM block while the screen is open.
#include "apps/dictionary.h"

#include <stdio.h>
#include <string.h>

#include "apps/shell.h"
#include "apps/sysui.h"
#include "budget.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "reader/dict.h"
#include "sys/settings.h"
#include "ui/chrome.h"

namespace apps {
namespace dictionary {

namespace {

using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;
namespace rd = ::reader::dict;

constexpr int MAX_LINES = 900;
constexpr int LINE_PAD = 4;
constexpr int TEXT_PAD = 10;
constexpr size_t kLinesOff = (rd::DEF_MAX + 2) & ~(size_t)1;  // text block, then the (aligned) line table

static_assert(kLinesOff + 2 * MAX_LINES * sizeof(uint16_t) <= budget::DICT_SCREEN_BYTES, "dictionary screen block exceeds DICT_SCREEN_BYTES");

const char* const kNoDictMsg = "No dictionary found \xE2\x80\x94 copy a StarDict dictionary to /dict";

char g_word[48] = "";
char g_found[48] = "";
bool g_pending = false;
State g_state = State::Idle;
char g_msg[96] = "";
char g_dname[64] = "";
int g_cur = 0;  // index in g_infos of the dictionary shown
rd::Info g_infos[rd::MAX_DICTS];
int g_ndicts = 0;
rd::Dict g_dict;

uint8_t* g_block = nullptr;  // [text DEF_MAX+1][uint16 {start, length} per line, MAX_LINES lines]
char* g_text = nullptr;
uint16_t* g_lines = nullptr;
int g_nlines = 0;
int g_page = 0;
int g_per_page = 1;

void free_block() {
  if (g_block) hal::power::psram_free_block(g_block);
  g_block = nullptr;
  g_text = nullptr;
  g_lines = nullptr;
  g_nlines = 0;
}

bool alloc_block() {
  if (g_block) return true;
  g_block = (uint8_t*)hal::power::psram_alloc(kLinesOff + 2 * MAX_LINES * sizeof(uint16_t));
  if (!g_block) return false;
  g_text = (char*)g_block;
  g_lines = (uint16_t*)(g_block + kLinesOff);
  g_text[0] = 0;
  return true;
}

int body_width() { return L::SCREEN_W - 2 * L::MARGIN; }

// Word wraps g_text into g_lines: line i = g_text[g_lines[2i], +g_lines[2i+1]).
void wrap() {
  Painter pt(hal::display::fb());
  const int maxw = body_width();
  g_nlines = 0;
  const size_t n = strlen(g_text);
  size_t i = 0;
  char buf[160];
  while (g_nlines < MAX_LINES) {
    size_t j = i, brk = 0;
    bool have_brk = false;
    while (j < n && g_text[j] != '\n') {
      size_t cl = 1;  // whole UTF-8 characters only
      while (j + cl < n && ((unsigned char)g_text[j + cl] & 0xC0) == 0x80) cl++;
      if (g_text[j] == ' ') {
        brk = j;
        have_brk = true;
      }
      const size_t len = j + cl - i;
      bool too_wide = len >= sizeof buf - 1;
      if (!too_wide) {
        memcpy(buf, g_text + i, len);
        buf[len] = 0;
        too_wide = pt.text_width(buf, Font::Body) > maxw;
      }
      if (too_wide) {
        if (have_brk && brk > i) j = brk;  // break at the last space; a word wider than the row breaks mid-word
        else if (j == i) j += cl;
        break;
      }
      j += cl;
    }
    g_lines[2 * g_nlines] = (uint16_t)i;
    g_lines[2 * g_nlines + 1] = (uint16_t)(j - i);
    g_nlines++;
    if (j >= n) break;
    if (g_text[j] == '\n') i = j + 1;
    else if (g_text[j] == ' ') {
      i = j;
      while (i < n && g_text[i] == ' ') i++;
    } else {
      i = j;
    }
  }
}

int line_h() {
  Painter pt(hal::display::fb());
  return pt.line_h(Font::Body) + LINE_PAD;
}

void paginate() {
  const ui::chrome::Rect r = Painter::content_rect(true);
  g_per_page = (r.h - TEXT_PAD) / line_h();
  if (g_per_page < 1) g_per_page = 1;
  if (g_page >= pages()) g_page = pages() > 0 ? pages() - 1 : 0;
}

void set_msg(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m); }

// Looks the word up in one dictionary with all candidate keys. Found fills g_text and g_found.
rd::Status try_dict(int di) {
  if (strcmp(g_dict.dir(), g_infos[di].dir) != 0 || !g_dict.is_open()) {
    const rd::Status s = g_dict.open(g_infos[di].dir);
    if (s != rd::Status::Ok) return s;
  }
  char cand[10][48];
  const int nc = rd::candidates(g_word, cand, 10);
  rd::Status last = rd::Status::NotFound;
  for (int i = 0; i < nc; i++) {
    const rd::Status s = g_dict.lookup(cand[i], g_text, rd::DEF_MAX + 1);
    if (s == rd::Status::Ok) {
      snprintf(g_found, sizeof g_found, "%s", cand[i]);
      return s;
    }
    if (s != rd::Status::NotFound) last = s;
  }
  return last;
}

void finish_found(int di) {
  g_cur = di;
  snprintf(g_dname, sizeof g_dname, "%s", g_infos[di].name);
  g_state = State::Found;
  g_msg[0] = 0;
  g_page = 0;
  wrap();
  paginate();
}

// Runs the lookup. `only` >= 0 restricts it to that dictionary (Ok cycling); otherwise the selected one goes first,
// then the others.
void run(int only) {
  g_found[0] = 0;
  g_dname[0] = 0;
  g_state = State::Idle;
  g_nlines = 0;
  if (g_text) g_text[0] = 0;
  g_ndicts = hal::fs::mounted() ? rd::list(g_infos, rd::MAX_DICTS) : 0;
  if (g_ndicts == 0) {
    g_state = State::NoDict;
    set_msg(kNoDictMsg);
    return;
  }
  if (!alloc_block()) {
    g_state = State::Error;
    set_msg(rd::status_text(rd::Status::NoMemory));
    return;
  }
  int sel = 0;
  char want[48];
  sys::settings::get_str("dict.name", want, sizeof want);
  for (int i = 0; i < g_ndicts; i++)
    if (!strcmp(g_infos[i].dir, want)) sel = i;
  int order[rd::MAX_DICTS], no = 0;
  if (only >= 0 && only < g_ndicts) {
    order[no++] = only;
  } else {
    order[no++] = sel;
    for (int i = 0; i < g_ndicts; i++)
      if (i != sel) order[no++] = i;
  }
  rd::Status worst = rd::Status::NotFound;
  int shown = order[0];
  for (int k = 0; k < no; k++) {
    const rd::Status s = try_dict(order[k]);
    if (s == rd::Status::Ok) {
      finish_found(order[k]);
      return;
    }
    if (s != rd::Status::NotFound) {
      worst = s;
      shown = order[k];
    }
  }
  g_cur = shown;
  snprintf(g_dname, sizeof g_dname, "%s", g_infos[shown].name);
  if (worst == rd::Status::NotFound) {
    g_state = State::NotFound;
    snprintf(g_msg, sizeof g_msg, "No entry for \"%s\"", g_word);
  } else {
    g_state = State::Error;
    set_msg(rd::status_text(worst));
  }
}

void enter() {
  if (g_pending) {
    g_pending = false;
    g_page = 0;
    run(-1);
  }
  shell::mark_dirty();
}

void leave() {
  g_dict.close();
  free_block();
}

void key(input::Key k, bool held) {
  if (held) return;
  using input::Key;
  if (k == Key::Back) {
    shell::pop();
    return;
  }
  if ((k == Key::Left || k == Key::Prev) && g_page > 0) {
    g_page--;
    shell::mark_dirty();
  } else if ((k == Key::Right || k == Key::Next) && g_page + 1 < pages()) {
    g_page++;
    shell::mark_dirty();
  } else if (k == Key::Ok && g_ndicts > 1) {
    const int to = (g_cur + 1) % g_ndicts;
    sys::settings::set_str("dict.name", g_infos[to].dir);
    sys::settings::save();
    g_page = 0;
    run(to);
    shell::mark_dirty();
  }
}

void draw() {
  Painter pt(hal::display::fb());
  pt.target().clear();
  sysui::top_bar(pt, g_word);
  const ui::chrome::Rect r = Painter::content_rect(true);
  char st[96] = "";
  const char* ok = g_ndicts > 1 ? "next dict" : "";
  bool paged = false;
  if (g_state == State::NoDict) {
    sysui::draw_note(pt, r, "book", "No dictionary found", "Copy a StarDict dictionary", "to /dict on the card.");
    ok = "";
  } else if (g_state == State::NotFound) {
    sysui::draw_note(pt, r, "book", "Word not found", g_msg, g_ndicts > 1 ? "Press OK to try the next dictionary." : nullptr);
    snprintf(st, sizeof st, "%s", g_dname);
  } else if (g_state == State::Error) {
    sysui::draw_note(pt, r, "book", "Dictionary problem", g_msg, g_dname[0] ? g_dname : nullptr);
  } else if (g_state == State::Found) {
    const int lh = line_h();
    int y = r.y + TEXT_PAD;
    char buf[160];
    for (int i = g_page * g_per_page; i < g_nlines && i < (g_page + 1) * g_per_page; i++) {
      const size_t a = g_lines[2 * i];
      size_t len = g_lines[2 * i + 1];
      if (len > sizeof buf - 1) len = sizeof buf - 1;
      memcpy(buf, g_text + a, len);
      buf[len] = 0;
      pt.text(L::MARGIN, y, buf, Font::Body);
      y += lh;
    }
    paged = true;
    if (pages() > 1) snprintf(st, sizeof st, "%s \xC2\xB7 page %d/%d", g_dname, g_page + 1, pages());
    else snprintf(st, sizeof st, "%s", g_dname);
  }
  pt.status_line(st);
  const bool multi = paged && pages() > 1;
  sysui::hint_bar(pt, "back", ok, multi ? "prev" : "", multi ? "next" : "");
}

}  // namespace

bool lookup(const char* w) {
  char cand[2][48];
  if (!w || rd::candidates(w, cand, 2) == 0) return false;
  snprintf(g_word, sizeof g_word, "%s", cand[0]);  // trimmed of punctuation, case as asked
  g_pending = true;
  shell::push(&screen);
  if (shell::stack().top() != &screen) {  // the stack was full
    g_pending = false;
    return false;
  }
  return true;
}

void reset() {
  g_dict.close();
  free_block();
  g_word[0] = g_found[0] = g_dname[0] = g_msg[0] = 0;
  g_pending = false;
  g_state = State::Idle;
  g_ndicts = g_cur = g_page = 0;
}

State state() { return g_state; }
const char* word() { return g_word; }
const char* found_as() { return g_found; }
const char* dict_name() { return g_dname; }
const char* message() { return g_msg; }
const char* text() { return g_text ? g_text : ""; }
int page() { return g_page; }
int pages() { return g_nlines > 0 ? (g_nlines + g_per_page - 1) / g_per_page : 0; }
int dict_count() { return g_ndicts; }

const ui::Screen screen = {enter, key, nullptr, draw, leave};

}  // namespace dictionary
}  // namespace apps
