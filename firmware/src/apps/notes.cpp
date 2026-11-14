// Highlights & notes screen (Phase 7.5 R3). See apps/notes.h.
#include "apps/notes.h"

#include <stdio.h>
#include <string.h>

#include "apps/reader.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "budget.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/power.h"
#include "reader/notes.h"
#include "ui/chrome.h"
#include "ui/layout.h"
#include "ui/widgets.h"

namespace apps {
namespace notes {

namespace {

namespace rn = ::reader::notes;
using ui::chrome::Font;
using ui::chrome::Painter;

Phase g_phase = Phase::List;
Phase g_start = Phase::List;  // the phase enter() starts in
int g_sel = 0, g_top = 0;
char g_msg[64] = "";
ui::Dialog g_dialog;
ui::Keyboard* g_kbp = nullptr;  // heap, see ui::lazy_keyboard
ui::Keyboard& kbd() { return ui::lazy_keyboard(g_kbp); }
::reader::select::Range g_range;  // the selection being added (Choose, and Edit when g_edit_new)
bool g_edit_new = false;
bool g_jump = false;
uint16_t g_jump_spine = 0;
uint32_t g_jump_ch = 0;
char g_dlg_msg[96] = "";
// The reader's leave() closes the book's note store before this screen opens; the screen reopens it from these.
char g_book_id[16] = "";
char g_book_title[48] = "";

// Chapter titles per spine, snapshotted while the reader session is still open (its leave() closes it before this
// screen takes over). One PSRAM table (8M: was a 16-entry DRAM array), one entry per note at most, so every note's chapter
// heading is known for the notes.md export. Titles are cut to 63 chars.
struct TitleEnt {
  uint16_t spine;
  char title[64];
};
constexpr int TITLE_CAP = ::reader::notes::MAX_NOTES;
static_assert(sizeof(TitleEnt) * TITLE_CAP <= budget::NOTES_TITLE_TABLE_BYTES, "update budget::NOTES_TITLE_TABLE_BYTES");
TitleEnt* g_titles = nullptr;
int g_ntitles = 0;

void snap_title(uint16_t spine) {
  for (int i = 0; i < g_ntitles; i++)
    if (g_titles[i].spine == spine) return;
  if (g_ntitles >= TITLE_CAP) return;
  if (!g_titles) g_titles = (TitleEnt*)hal::power::psram_alloc(sizeof(TitleEnt) * TITLE_CAP);
  if (!g_titles) return;
  ::reader::Session& s = book_reader::session();
  if (!s.is_open() || strcmp(s.id8(), rn::id8()) != 0) return;
  const char* t = s.chapter_title(spine);
  if (!t) return;
  g_titles[g_ntitles].spine = spine;
  snprintf(g_titles[g_ntitles].title, sizeof g_titles[g_ntitles].title, "%s", t);
  g_ntitles++;
}

void remember_book(const ::reader::select::Range* r = nullptr) {
  if (strcmp(g_book_id, rn::id8()) != 0) g_ntitles = 0;
  snprintf(g_book_id, sizeof g_book_id, "%s", rn::id8());
  snprintf(g_book_title, sizeof g_book_title, "%s", rn::title());
  for (int i = 0; i < rn::count(); i++) snap_title(rn::at(i)->spine);
  if (r) snap_title(r->spine);
}

enum class Act : uint8_t { Jump, Edit, Delete, Export };
Act g_acts[ui::Dialog::MAX_OPTIONS];
const char* g_opts[ui::Dialog::MAX_OPTIONS];
int g_nacts = 0;

void say(const char* s) { snprintf(g_msg, sizeof g_msg, "%s", s); }

const char* chapter_of(uint16_t spine) {
  for (int i = 0; i < g_ntitles; i++)
    if (g_titles[i].spine == spine) return g_titles[i].title;
  return nullptr;
}

int rows_per_page() {
  const int n = Painter::content_rect(true).h / sysui::ROW2_H;
  return n < 1 ? 1 : n;
}

void clamp() {
  const int n = rn::count(), rows = rows_per_page();
  if (g_sel >= n) g_sel = n - 1;
  if (g_sel < 0) g_sel = 0;
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + rows) g_top = g_sel - rows + 1;
  if (g_top > n - rows) g_top = n - rows;
  if (g_top < 0) g_top = 0;
}

// ---------- drawing ----------
void draw_list(Painter& p) {
  sysui::top_bar(p, "Highlights & notes");
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int n = rn::count();
  if (!n) {
    p.text(ui::chrome::MARGIN, r.y + 24, "No highlights yet", Font::LargeBold);
    sysui::draw_para(p, ui::chrome::MARGIN, r.y + 24 + p.line_h(Font::LargeBold) + 10, ui::layout::CONTENT_W,
                     "In the reader menu choose Look up a word, hold Ok on the first word, move to the last and press Ok.");
  } else {
    clamp();
    const int rows = rows_per_page();
    const int text_w = ui::layout::CHEVRON_X - sysui::TEXT_X - 8;
    for (int i = g_top; i < n && i < g_top + rows; i++) {
      const rn::Note& nt = *rn::at(i);
      char quote[rn::QUOTE_CAP + 4], sub[rn::NOTE_CAP + 8], sub_fit[rn::NOTE_CAP + 8];
      p.fit(nt.text, Font::BodyBold, text_w, quote, sizeof quote);
      if (nt.note[0]) snprintf(sub, sizeof sub, "%s", nt.note);
      else snprintf(sub, sizeof sub, "Highlight");
      p.fit(sub, Font::Small, text_w, sub_fit, sizeof sub_fit);
      sysui::Row row;
      row.icon = nt.note[0] ? "chat" : "flag";
      row.label = quote;
      row.sub = sub_fit;
      row.two_line = true;
      row.selected = i == g_sel;
      row.chevron = false;
      row.rule = true;
      sysui::draw_row(p, r.y + (i - g_top) * sysui::ROW2_H, row);
    }
  }
  char st[64];
  if (g_msg[0]) snprintf(st, sizeof st, "%s", g_msg);
  else if (n) snprintf(st, sizeof st, "%d of %d", g_sel + 1, n);
  else snprintf(st, sizeof st, "%s", rn::title());
  p.status_line(st);
  sysui::hint_bar(p, "back", n ? "menu" : "", n ? "prev" : "", n ? "next" : "");
}

void draw() {
  if (g_phase == Phase::Edit) {
    ui::Canvas c(hal::display::fb());
    kbd().draw(c, ui::chrome::TOP_H, false);
    Painter p(hal::display::fb());
    sysui::top_bar(p, g_edit_new ? "Add note" : "Edit note");
    sysui::hint_bar(p, "cancel", "type", "", "");
    return;
  }
  Painter p(hal::display::fb());
  p.target().clear();
  if (g_phase == Phase::Choose) {
    sysui::top_bar(p, "Highlight");
    const ui::chrome::Rect r = Painter::content_rect();
    char quote[::reader::select::RANGE_TEXT_MAX + 4];
    p.fit(g_range.text, Font::Body, ui::layout::CONTENT_W * 3, quote, sizeof quote);
    sysui::draw_para(p, ui::chrome::MARGIN, r.y + 16, ui::layout::CONTENT_W, quote);
    sysui::hint_bar(p, "cancel", "choose", "up", "down");
  } else {
    draw_list(p);
  }
  if (g_phase == Phase::Menu || g_phase == Phase::Confirm || g_phase == Phase::Choose) {
    ui::Canvas c(hal::display::fb());
    g_dialog.draw(c);
  }
}

// ---------- actions ----------
void open_menu() {
  const rn::Note* n = rn::at(g_sel);
  if (!n) return;
  g_nacts = 0;
  g_acts[g_nacts] = Act::Jump;
  g_opts[g_nacts++] = "Jump to";
  g_acts[g_nacts] = Act::Edit;
  g_opts[g_nacts++] = n->note[0] ? "Edit note" : "Add note";
  g_acts[g_nacts] = Act::Delete;
  g_opts[g_nacts++] = "Delete";
  g_acts[g_nacts] = Act::Export;
  g_opts[g_nacts++] = "Export";
  g_dialog.open("Entry", "", g_opts, g_nacts, 0);
  g_phase = Phase::Menu;
}

void open_choose() {
  static const char* const opts[3] = {"Highlight", "Add note", "Cancel"};
  snprintf(g_dlg_msg, sizeof g_dlg_msg, "%s", g_msg[0] ? g_msg : "Keep this passage?");
  g_dialog.open("Selection", g_dlg_msg, opts, 3, 0);
  g_phase = Phase::Choose;
}

void open_edit(bool is_new, const char* initial) {
  g_edit_new = is_new;
  kbd().open(is_new ? "Note (empty = highlight only)" : "Note", initial, rn::NOTE_CAP - 1, false);
  g_phase = Phase::Edit;
}

const char* add_text(rn::AddResult r) {
  switch (r) {
    case rn::AddResult::Full: return "This book has 500 highlights, delete some first";
    case rn::AddResult::NoMemory: return "Not enough memory to add";
    case rn::AddResult::WriteFailed: return "Could not save to the card";
    case rn::AddResult::Invalid: return "Nothing to add";
    default: return "";
  }
}

// Adds g_range (with `note`); leaves the screen on success, shows why on failure.
void finish_add(const char* note) {
  const rn::AddResult r = rn::add(g_range, note, hal::clock::now());
  if (r == rn::AddResult::Added || r == rn::AddResult::Updated) {
    g_msg[0] = 0;
    shell::pop();
    return;
  }
  say(add_text(r));
  open_choose();
}

void key_dialog(input::Key k, bool held) {
  if (held) return;
  const ui::Dialog::Result r = g_dialog.key(k);
  if (r.kind == ui::Dialog::Kind::None) return;
  const Phase was = g_phase;
  g_phase = Phase::List;
  if (was == Phase::Choose) {
    g_msg[0] = 0;
    if (r.kind == ui::Dialog::Kind::Cancel || r.index == 2) {
      shell::pop();
    } else if (r.index == 0) {
      finish_add("");
    } else {
      open_edit(true, "");
    }
    return;
  }
  if (r.kind == ui::Dialog::Kind::Cancel) return;
  if (was == Phase::Menu) {
    const rn::Note* n = rn::at(g_sel);
    if (!n) return;
    switch (g_acts[r.index]) {
      case Act::Jump:
        g_jump = true;
        g_jump_spine = n->spine;
        g_jump_ch = n->cs;
        shell::pop();
        return;
      case Act::Edit: open_edit(false, n->note); return;
      case Act::Delete: {
        static const char* const yn[2] = {"Keep", "Delete"};
        snprintf(g_dlg_msg, sizeof g_dlg_msg, "Delete this %s?", n->note[0] ? "note" : "highlight");
        g_dialog.open("Delete", g_dlg_msg, yn, 2, 0);
        g_phase = Phase::Confirm;
        return;
      }
      case Act::Export:
        say(rn::export_markdown(chapter_of) ? "Saved notes.md on the card" : "Could not write notes.md");
        return;
    }
  } else if (was == Phase::Confirm && r.index == 1) {
    if (rn::remove(g_sel)) say("Deleted");
    else say("Could not save to the card");
    clamp();
  }
}

void key_keyboard(input::Key k, bool held) {
  const ui::Keyboard::Result r = kbd().key(k, held);
  if (r == ui::Keyboard::Result::Cancel) {
    if (g_edit_new) open_choose();
    else g_phase = Phase::List;
  } else if (r == ui::Keyboard::Result::Submit) {
    if (g_edit_new) {
      g_phase = Phase::List;
      finish_add(kbd().text());
    } else {
      say(rn::set_note(g_sel, kbd().text()) ? "Note saved" : "Could not save to the card");
      g_phase = Phase::List;
    }
  }
}

void key_list(input::Key k, bool held) {
  const int n = rn::count();
  if (k == input::Key::Back && !held) {
    shell::pop();
    return;
  }
  if (!n) return;
  g_msg[0] = 0;
  if (k == input::Key::Ok) open_menu();
  else if (held) return;
  else if (k == input::Key::Prev || k == input::Key::Left) g_sel = (g_sel + n - 1) % n;
  else if (k == input::Key::Next || k == input::Key::Right) g_sel = (g_sel + 1) % n;
  clamp();
}

void key(input::Key k, bool held) {
  switch (g_phase) {
    case Phase::List: key_list(k, held); break;
    case Phase::Menu:
    case Phase::Confirm:
    case Phase::Choose: key_dialog(k, held); break;
    case Phase::Edit: key_keyboard(k, held); break;
  }
  shell::mark_dirty();
}

void enter() {
  if (!rn::is_open() && g_book_id[0]) rn::open(g_book_id, g_book_title);
  g_phase = g_start;
  g_start = Phase::List;
  if (g_phase == Phase::Choose) open_choose();
  clamp();
  shell::mark_dirty();
}

}  // namespace

bool show_list() {
  if (!rn::is_open()) return false;
  g_start = Phase::List;
  g_msg[0] = 0;
  g_sel = g_top = 0;
  remember_book();
  shell::push(&screen);
  return shell::stack().top() == &screen;
}

bool choose(const ::reader::select::Range& r) {
  if (!rn::is_open() || !r.valid || r.char_end <= r.char_start || !r.text[0]) return false;
  g_range = r;
  g_start = Phase::Choose;
  g_msg[0] = 0;
  remember_book(&r);
  shell::push(&screen);
  return shell::stack().top() == &screen;
}

bool take_jump(uint16_t* spine, uint32_t* ch) {
  if (!g_jump) return false;
  g_jump = false;
  if (spine) *spine = g_jump_spine;
  if (ch) *ch = g_jump_ch;
  return true;
}

void reset() {
  g_phase = g_start = Phase::List;
  g_sel = g_top = 0;
  g_msg[0] = 0;
  g_jump = false;
  g_book_id[0] = g_book_title[0] = 0;
  g_ntitles = 0;
  if (g_titles) hal::power::psram_free_block(g_titles);
  g_titles = nullptr;
  g_edit_new = false;
  g_range = ::reader::select::Range();
  g_dialog = ui::Dialog();
  kbd() = ui::Keyboard();
}

Phase phase() { return g_phase; }
int selected() { return g_sel; }
const char* message() { return g_msg; }

const ui::Screen screen = {enter, key, nullptr, draw, nullptr};

}  // namespace notes
}  // namespace apps
