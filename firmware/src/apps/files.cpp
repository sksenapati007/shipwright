// Files (Phase 7.5 R6): browse the SD card, two-line rows (name over size or item count) with folder and file-type
// icons, sort by name / size / type, free space in the status line. Actions on the selected file or folder: delete
// (confirm; folders show what goes with them; /data entries are system files, shown with a lock badge, and need a
// second confirm), rename (keyboard), move (folder picker), new folder. Every action goes through sys::fileops, which
// puts each path through sys::fsutil::path_ok and never deletes the card root or /data itself.
// Keys: Back = up one folder (at the card root: leave), Ok = open a folder / menu on a file, hold Ok = menu on
// anything, Left/Prev and Right/Next = move.
// ponytail: no date column or date sort, hal::fs::Ent carries no timestamp (HAL frozen), upgrade path: add mtime to
// Ent in the next HAL revision and a Date sort mode here.
// ponytail: at most FILES_MAX entries per folder are listed (the rest is said in the status line), upgrade path:
// paged listing.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

#include "apps/files.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "budget.h"
#include "gfx/icons.h"
#include "gfx/target.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "sys/cardcheck.h"
#include "sys/fileops.h"
#include "sys/fsutil.h"
#include "sys/watchdog.h"
#include "ui/chrome.h"
#include "ui/widgets.h"

namespace apps {
namespace shell {
namespace {

namespace fo = sys::fileops;
using ui::chrome::Font;
using ui::chrome::Painter;

constexpr size_t FILES_MAX = budget::FILES_MAX;  // entries per folder
constexpr size_t NAME_CAP = 112;        // longer names are shown cut and cannot be acted on
constexpr uint32_t NO_COUNT = UINT32_MAX;
constexpr int COUNT_FOLDERS_MAX = 60;   // folders whose item count is looked up per listing
constexpr size_t DIR_CAP = 128;

struct Rec {
  char name[NAME_CAP];
  uint32_t size;
  uint32_t count;  // folders: items inside, NO_COUNT when not looked up
  uint8_t dir;
  uint8_t cut;     // name did not fit
};

static_assert(FILES_MAX * sizeof(Rec) <= budget::FILES_ARENA, "file records exceed budget::FILES_ARENA");

struct Listing {
  char dir[DIR_CAP] = "/";
  Rec* recs = nullptr;  // PSRAM block of FILES_MAX records
  size_t n = 0;
  int sel = 0, top = 0;
  bool dirs_only = false;
  bool more = false;    // the folder holds more than FILES_MAX entries
  const char* skip = nullptr;  // picker: full path of the folder being moved, not listed
};

Listing g_main, g_pick;
FilesPhase g_phase = FilesPhase::List;
FilesSort g_sort = FilesSort::Name;
bool g_ready = false;
char g_msg[48] = "";
int64_t g_free_override = -1;
ui::Dialog g_dialog;
ui::Keyboard* g_kbp = nullptr;  // heap, see ui::lazy_keyboard
ui::Keyboard& kbd() { return ui::lazy_keyboard(g_kbp); }
char g_dlg_title[48] = "";
char g_dlg_msg[200] = "";
char g_sort_label[16] = "";
char g_target[DIR_CAP + NAME_CAP + 2] = "";  // full path the open menu / confirm / rename acts on
char g_target_name[NAME_CAP] = "";
bool g_target_dir = false;
// menu: which action each dialog option stands for
enum class Act : uint8_t { Delete, Rename, Move, More, NewFolder, Sort };
Act g_acts[ui::Dialog::MAX_OPTIONS];
bool g_confirm_move = false;  // the ConfirmSystem dialog on screen asks about moving out of /data, not deleting
// "/books", "/ships", "/cache", "/update", "/dict", "/backup" ...: a folder directly under the card root.
bool top_level_dir(const char* path, bool is_dir) { return is_dir && path[0] == '/' && path[1] && !strchr(path + 1, '/'); }
const char* g_opts[ui::Dialog::MAX_OPTIONS];
int g_nacts = 0;
fo::Tally g_tally;

void say(const char* s) { snprintf(g_msg, sizeof g_msg, "%s", s); }

// ---------- listing ----------
bool has_ext(const char* name, const char* ext) {
  const size_t n = strlen(name), e = strlen(ext);
  if (n <= e) return false;
  for (size_t i = 0; i < e; i++) {
    char c = name[n - e + i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    if (c != ext[i]) return false;
  }
  return true;
}
const char* ext_of(const char* name) {
  const char* d = strrchr(name, '.');
  return d && d != name ? d + 1 : "";
}
int ci_cmp(const char* a, const char* b) {
  for (;; a++, b++) {
    int ca = (unsigned char)*a, cb = (unsigned char)*b;
    if (ca >= 'A' && ca <= 'Z') ca += 32;
    if (cb >= 'A' && cb <= 'Z') cb += 32;
    if (ca != cb) return ca < cb ? -1 : 1;
    if (!ca) return 0;
  }
}

struct LoadCtx {
  Listing* l;
};
bool load_cb(void* ctx, const hal::fs::Ent& e) {
  Listing& l = *((LoadCtx*)ctx)->l;
  if (e.name[0] == '.') return true;
  if (l.dirs_only && !e.dir) return true;
  if (l.skip && e.dir) {
    char full[DIR_CAP + NAME_CAP + 2];
    if (fo::join(l.dir, e.name, full, sizeof full) && strcmp(full, l.skip) == 0) return true;
  }
  if (l.n >= FILES_MAX) {
    l.more = true;
    return false;
  }
  Rec& r = l.recs[l.n++];
  memset(&r, 0, sizeof r);
  const size_t nl = strlen(e.name);
  r.cut = nl >= NAME_CAP;
  memcpy(r.name, e.name, r.cut ? NAME_CAP - 1 : nl + 1);
  r.name[NAME_CAP - 1] = 0;
  r.size = e.size;
  r.dir = e.dir;
  r.count = NO_COUNT;
  return true;
}
bool count_cb(void* ctx, const hal::fs::Ent& e) {
  if (e.name[0] != '.') ++*(uint32_t*)ctx;
  return true;
}

bool before(const Rec& a, const Rec& b) {
  if (a.dir != b.dir) return a.dir > b.dir;
  if (!a.dir) {
    if (g_sort == FilesSort::Size && a.size != b.size) return a.size > b.size;
    if (g_sort == FilesSort::Type) {
      const int c = ci_cmp(ext_of(a.name), ext_of(b.name));
      if (c) return c < 0;
    }
  }
  const int c = ci_cmp(a.name, b.name);
  if (c) return c < 0;
  return strcmp(a.name, b.name) < 0;
}

void sort_list(Listing& l) { std::sort(l.recs, l.recs + l.n, before); }

bool alloc_recs(Listing& l) {
  if (l.recs) return true;
  l.recs = (Rec*)hal::power::psram_alloc(FILES_MAX * sizeof(Rec));
  return l.recs != nullptr;
}
void free_recs(Listing& l) {
  if (l.recs) hal::power::psram_free_block(l.recs);
  l.recs = nullptr;
  l.n = 0;
}

void load(Listing& l, bool counts) {
  l.n = 0;
  l.more = false;
  if (!l.recs || !hal::fs::mounted()) return;
  sys::watchdog::feed();
  LoadCtx c{&l};
  hal::fs::list(l.dir, load_cb, &c);
  sort_list(l);
  if (counts) {
    int looked = 0;
    for (size_t i = 0; i < l.n && looked < COUNT_FOLDERS_MAX; i++) {
      if (!l.recs[i].dir) continue;
      char p[DIR_CAP + NAME_CAP + 2];
      if (!fo::join(l.dir, l.recs[i].name, p, sizeof p)) continue;
      uint32_t k = 0;
      sys::watchdog::feed();
      if (hal::fs::list(p, count_cb, &k) >= 0) l.recs[i].count = k;
      looked++;
    }
  }
  if (l.sel >= (int)l.n) l.sel = l.n ? (int)l.n - 1 : 0;
}

int rows_per_page(bool status) {
  const int n = Painter::content_rect(status).h / sysui::ROW2_H;
  return n < 1 ? 1 : n;
}
void clamp_window(Listing& l, int rows) {
  const int n = (int)l.n;
  if (l.sel < l.top) l.top = l.sel;
  if (l.sel >= l.top + rows) l.top = l.sel - rows + 1;
  if (l.top > n - rows) l.top = n - rows;
  if (l.top < 0) l.top = 0;
}

void select_name(Listing& l, const char* name) {
  for (size_t i = 0; i < l.n; i++)
    if (strcmp(l.recs[i].name, name) == 0) {
      l.sel = (int)i;
      return;
    }
}

// Parent of l.dir into out; returns the last component copied to `leaf` (for re-selecting where we came from).
bool go_up(Listing& l, char* leaf, size_t cap) {
  if (strcmp(l.dir, "/") == 0) return false;
  char* s = strrchr(l.dir, '/');
  snprintf(leaf, cap, "%s", s + 1);
  if (s == l.dir) l.dir[1] = 0;
  else *s = 0;
  return true;
}
bool go_down(Listing& l, const char* name) {
  char p[DIR_CAP + NAME_CAP + 2];
  if (!fo::join(l.dir, name, p, sizeof p) || strlen(p) >= DIR_CAP) return false;
  snprintf(l.dir, sizeof l.dir, "%s", p);
  return true;
}

// ---------- descriptions ----------
void fmt_size(uint64_t b, char* out, size_t cap) {
  if (b >= (1ull << 30)) snprintf(out, cap, "%u.%u GB", (unsigned)(b >> 30), (unsigned)((b >> 20) % 1024 * 10 / 1024));
  else if (b >= (1u << 20)) snprintf(out, cap, "%u.%u MB", (unsigned)(b >> 20), (unsigned)((b >> 10) % 1024 * 10 / 1024));
  else snprintf(out, cap, "%u KB", (unsigned)((b + 1023) >> 10));
}

const char* icon_for(const Rec& r) {
  if (r.dir) return "folder";
  if (has_ext(r.name, ".epub") || has_ext(r.name, ".txt") || has_ext(r.name, ".pdf") || has_ext(r.name, ".mobi")) return "book";
  if (has_ext(r.name, ".lua") || has_ext(r.name, ".json") || has_ext(r.name, ".js") || has_ext(r.name, ".html") ||
      has_ext(r.name, ".md") || has_ext(r.name, ".css"))
    return "code";
  return "message";  // generic page
}

void path_of(const Listing& l, const Rec& r, char* out, size_t cap) {
  if (!fo::join(l.dir, r.name, out, cap)) out[0] = 0;
}

void describe(const Rec& r, char* out, size_t cap) {
  if (r.dir) {
    if (r.count == NO_COUNT) snprintf(out, cap, "Folder");
    else if (r.count == 0) snprintf(out, cap, "Empty folder");
    else snprintf(out, cap, "%u item%s", (unsigned)r.count, r.count == 1 ? "" : "s");
  } else {
    char s[16];
    fmt_size(r.size, s, sizeof s);
    const char* e = ext_of(r.name);
    if (*e && strlen(e) <= 5) {
      char up[8];
      size_t i = 0;
      for (; e[i]; i++) up[i] = (e[i] >= 'a' && e[i] <= 'z') ? (char)(e[i] - 32) : e[i];
      up[i] = 0;
      snprintf(out, cap, "%s  %s", up, s);
    } else {
      snprintf(out, cap, "%s", s);
    }
  }
}

// Small padlock (10 x 13), ink or white on an inverted row.
void draw_lock(gfx::Target& t, int x, int y, bool white) {
  const gfx::Ink fg = white ? gfx::Ink::White : gfx::Ink::Black;
  const gfx::Ink bg = white ? gfx::Ink::Black : gfx::Ink::White;
  t.fill(x + 2, y, 6, 2, fg);      // shackle top
  t.fill(x + 2, y, 2, 6, fg);      // shackle left
  t.fill(x + 6, y, 2, 6, fg);      // shackle right
  t.fill(x, y + 5, 10, 8, fg);     // body
  t.fill(x + 4, y + 8, 2, 3, bg);  // keyhole
}

// ---------- drawing ----------
void draw_working(const char* what, uint32_t items) {
  uint8_t* fb = hal::display::fb();
  char line[48];
  if (items) snprintf(line, sizeof line, "%u item%s", (unsigned)items, items == 1 ? "" : "s");
  else line[0] = 0;
  Painter pt(fb);
  pt.target().clear();
  sysui::top_bar(pt, "Files");
  const ui::chrome::Rect r = Painter::content_rect();
  pt.text(ui::chrome::MARGIN, r.y + 24, "Working...", Font::LargeBold);
  pt.text(ui::chrome::MARGIN, r.y + 24 + pt.line_h(Font::LargeBold) + 8, what);
  if (line[0]) pt.text(ui::chrome::MARGIN, r.y + 24 + pt.line_h(Font::LargeBold) + 8 + pt.line_h() + 4, line);
  sysui::hint_bar(pt, "", "", "", "");
  policy().on_key();
  policy().show(hal::display::Mode::Fast);
}

void draw_rows(Painter& p, Listing& l, const ui::chrome::Rect& r, bool with_lock, int first_y_skip) {
  const int rows = rows_per_page(true) - first_y_skip;
  clamp_window(l, rows);
  for (int i = l.top; i < (int)l.n && i < l.top + rows; i++) {
    const Rec& rec = l.recs[i];
    char sub[48], path[DIR_CAP + NAME_CAP + 2];
    describe(rec, sub, sizeof sub);
    path_of(l, rec, path, sizeof path);
    const bool locked = with_lock && fo::is_system(path);
    sysui::Row row;
    row.icon = icon_for(rec);
    row.label = rec.name;
    row.sub = sub;
    row.two_line = true;
    row.selected = i == l.sel;
    row.chevron = rec.dir;
    row.rule = true;
    const int y = r.y + (first_y_skip + i - l.top) * sysui::ROW2_H;
    sysui::draw_row(p, y, row);
    if (locked) draw_lock(p.target(), ui::layout::CHEVRON_X - 22, y + (sysui::ROW2_H - 13) / 2, i == l.sel);
  }
}

const char* sort_name() {
  return g_sort == FilesSort::Name ? "name" : g_sort == FilesSort::Size ? "size" : "type";
}

void draw_list(Painter& p) {
  const bool root = strcmp(g_main.dir, "/") == 0;
  const char* title = root ? "Files" : strrchr(g_main.dir, '/') + 1;
  sysui::top_bar(p, title);
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int n = (int)g_main.n;
  if (!n && !hal::fs::mounted()) {
    sysui::draw_card_state(p, r, sys::cardcheck::state());
  } else if (!n) {
    p.text(ui::chrome::MARGIN, r.y + 24, "Empty folder", Font::LargeBold);
    p.text(ui::chrome::MARGIN, r.y + 24 + p.line_h(Font::LargeBold) + 10, "Hold Ok for new folder.", Font::Body);
  } else {
    draw_rows(p, g_main, r, true, 0);
  }
  char st[64];
  if (g_msg[0]) {
    snprintf(st, sizeof st, "%s", g_msg);
  } else {
    char fr[16];
    fmt_size(g_free_override >= 0 ? (uint64_t)g_free_override : hal::fs::mounted() ? hal::fs::free_bytes() : 0, fr, sizeof fr);
    if (n) snprintf(st, sizeof st, "%d of %d%s  %s free  by %s", g_main.sel + 1, n, g_main.more ? "+" : "", fr, sort_name());
    else snprintf(st, sizeof st, "%s free  by %s", fr, sort_name());
  }
  p.status_line(st);
  const bool dir = n && g_main.recs[g_main.sel].dir;
  sysui::hint_bar(p, root ? "home" : "up", n ? (dir ? "open" : "menu") : "menu", "prev", "next");
}

void draw_picker(Painter& p) {
  sysui::top_bar(p, "Move to");
  const ui::chrome::Rect r = Painter::content_rect(true);
  // row 0 is "Move here"; the subfolders follow, g_pick.sel counts both (0 = Move here)
  const int rows = rows_per_page(true);
  const int total = (int)g_pick.n + 1;
  if (g_pick.sel < g_pick.top) g_pick.top = g_pick.sel;
  if (g_pick.sel >= g_pick.top + rows) g_pick.top = g_pick.sel - rows + 1;
  if (g_pick.top > total - rows) g_pick.top = total - rows;
  if (g_pick.top < 0) g_pick.top = 0;
  for (int i = g_pick.top; i < total && i < g_pick.top + rows; i++) {
    const int y = r.y + (i - g_pick.top) * sysui::ROW2_H;
    sysui::Row row;
    row.two_line = true;
    row.selected = i == g_pick.sel;
    row.rule = true;
    row.icon = "folder";
    char sub[DIR_CAP];
    if (i == 0) {
      row.label = "Move here";
      snprintf(sub, sizeof sub, "%s", g_pick.dir);
      row.sub = sub;
      row.chevron = false;
    } else {
      const Rec& rec = g_pick.recs[i - 1];
      row.label = rec.name;
      row.sub = "Folder";
      row.chevron = true;
    }
    sysui::draw_row(p, y, row);
  }
  p.status_line(g_msg[0] ? g_msg : g_pick.dir);
  sysui::hint_bar(p, strcmp(g_pick.dir, "/") == 0 ? "cancel" : "up", g_pick.sel == 0 ? "here" : "open", "prev", "next");
}

void draw() {
  if (!g_ready) return;
  if (g_phase == FilesPhase::Rename || g_phase == FilesPhase::NewFolder) {
    ui::Canvas c(hal::display::fb());
    kbd().draw(c, ui::chrome::TOP_H, false);
    Painter p(hal::display::fb());
    sysui::top_bar(p, g_phase == FilesPhase::Rename ? "Rename" : "New folder");
    sysui::hint_bar(p, "cancel", "type", "", "");
    if (g_msg[0]) p.text(ui::layout::MARGIN, ui::layout::TOP_H + ui::layout::PROMPT_MSG_TOP + 64, g_msg, Font::SmallBold);
    return;
  }
  Painter p(hal::display::fb());
  p.target().clear();
  if (g_phase == FilesPhase::Picker) {
    draw_picker(p);
    return;
  }
  draw_list(p);
  if (g_phase == FilesPhase::Menu || g_phase == FilesPhase::More || g_phase == FilesPhase::Confirm ||
      g_phase == FilesPhase::ConfirmSystem) {
    ui::Canvas c(hal::display::fb());
    g_dialog.draw(c);
  }
}

// ---------- actions ----------
const Rec* current() { return g_main.n ? &g_main.recs[g_main.sel] : nullptr; }

void reload_main() { load(g_main, true); }

void open_dialog(const char* title, const char* msg, const char* const* opts, int n, int initial) {
  snprintf(g_dlg_title, sizeof g_dlg_title, "%s", title);
  snprintf(g_dlg_msg, sizeof g_dlg_msg, "%s", msg);
  g_dialog.open(g_dlg_title, g_dlg_msg, opts, n, initial);
}

void open_more() {
  g_nacts = 0;
  if (sys::fsutil::path_ok(g_main.dir)) {  // new folders only where path_ok allows them
    g_acts[g_nacts] = Act::NewFolder;
    g_opts[g_nacts++] = "New folder";
  }
  snprintf(g_sort_label, sizeof g_sort_label, "Sort: %s", sort_name());
  g_acts[g_nacts] = Act::Sort;
  g_opts[g_nacts++] = g_sort_label;
  open_dialog("Folder", g_main.dir, g_opts, g_nacts, 0);
  g_phase = FilesPhase::More;
}

void open_menu() {
  const Rec* r = current();
  if (!r) {
    open_more();
    return;
  }
  path_of(g_main, *r, g_target, sizeof g_target);
  snprintf(g_target_name, sizeof g_target_name, "%s", r->name);
  g_target_dir = r->dir;
  const bool managed = !r->cut && g_target[0] && sys::fsutil::path_ok(g_target);
  g_nacts = 0;
  if (managed && strcmp(g_target, "/data") != 0) {
    g_acts[g_nacts] = Act::Delete;
    g_opts[g_nacts++] = "Delete";
  }
  if (managed && strchr(g_target + 1, '/')) {  // the fixed top-level folders cannot be renamed or moved
    g_acts[g_nacts] = Act::Rename;
    g_opts[g_nacts++] = "Rename";
    g_acts[g_nacts] = Act::Move;
    g_opts[g_nacts++] = "Move";
  }
  g_acts[g_nacts] = Act::More;
  g_opts[g_nacts++] = "More...";
  if (!managed) {
    say("Not managed by Shipwright");
  }
  char sub[48];
  describe(*r, sub, sizeof sub);
  open_dialog(g_target_name, fo::is_system(g_target) ? "System file (locked)" : sub, g_opts, g_nacts, 0);
  g_phase = FilesPhase::Menu;
}

void ask_delete() {
  g_tally = fo::Tally();
  char sz[16];
  if (g_target_dir) {
    // listing the tree is the "Working" part for a big folder
    const fo::Err e = fo::tally(g_target, g_tally);
    if (e != fo::Err::Ok) {
      say(fo::err_text(e));
      g_phase = FilesPhase::List;
      return;
    }
    fmt_size(g_tally.bytes, sz, sizeof sz);
    snprintf(g_dlg_msg, sizeof g_dlg_msg, "The folder and its %u file%s and %u folder%s (%s) will be deleted.",
             (unsigned)g_tally.files, g_tally.files == 1 ? "" : "s", (unsigned)g_tally.dirs, g_tally.dirs == 1 ? "" : "s", sz);
  } else {
    const Rec* r = current();
    fmt_size(r ? r->size : 0, sz, sizeof sz);
    snprintf(g_dlg_msg, sizeof g_dlg_msg, "This file (%s) will be deleted.", sz);
  }
  static const char* const opts[2] = {"Cancel", "Delete"};
  open_dialog(g_target_name, g_dlg_msg, opts, 2, 0);
  g_phase = FilesPhase::Confirm;
}

void do_delete() {
  uint32_t items = g_target_dir ? g_tally.files + g_tally.dirs + 1 : 1;
  if (g_target_dir) draw_working("Deleting folder", items);
  const fo::Err e = fo::remove_path(g_target);  // feeds the watchdog per entry
  if (e == fo::Err::Ok) snprintf(g_msg, sizeof g_msg, "Deleted %s", g_target_dir ? "folder" : "file");
  else say(fo::err_text(e));
  reload_main();
  g_phase = FilesPhase::List;
}

void pick_load() {
  load(g_pick, false);
  g_pick.sel = g_pick.top = 0;
}

void open_picker() {
  if (!alloc_recs(g_pick)) {
    say("Out of memory");
    g_phase = FilesPhase::List;
    return;
  }
  g_pick.dirs_only = true;
  g_pick.skip = g_target_dir ? g_target : nullptr;
  snprintf(g_pick.dir, sizeof g_pick.dir, "%s", g_main.dir);
  pick_load();
  g_msg[0] = 0;
  g_phase = FilesPhase::Picker;
}
void close_picker() {
  free_recs(g_pick);
  g_pick.skip = nullptr;
  g_phase = FilesPhase::List;
}

void do_move_now();
void do_move() {
  char to[DIR_CAP + NAME_CAP + 2];
  if (!fo::join(g_pick.dir, g_target_name, to, sizeof to)) {
    say("Path too long");
    return;
  }
  if (strcmp(g_pick.dir, g_main.dir) == 0) {
    say("Already in this folder");
    return;
  }
  // Moving out of /data or moving a main folder asks a second time (main folders are refused by fileops today; the
  // check stays so a future change cannot skip the question).
  if ((fo::is_system(g_target) && !fo::is_system(g_pick.dir)) || top_level_dir(g_target, g_target_dir)) {
    static const char* const o[2] = {"Cancel", "Continue"};
    snprintf(g_dlg_msg, sizeof g_dlg_msg, "%s is a Shipwright system item. Moving it out of /data can break settings or saved places.",
             g_target_name);
    open_dialog("Move system item", g_dlg_msg, o, 2, 0);
    g_confirm_move = true;
    g_phase = FilesPhase::ConfirmSystem;
    return;
  }
  do_move_now();
}

void do_move_now() {
  char to[DIR_CAP + NAME_CAP + 2];
  if (!fo::join(g_pick.dir, g_target_name, to, sizeof to)) {
    say("Path too long");
    return;
  }
  draw_working("Moving", 1);
  const fo::Err e = fo::move_path(g_target, to);
  if (e != fo::Err::Ok) {  // stay in the picker so another folder can be tried
    say(fo::err_text(e));
    policy().show(hal::display::Mode::Fast);
    return;
  }
  close_picker();
  reload_main();
  snprintf(g_msg, sizeof g_msg, "Moved to %s", strlen(g_pick.dir) <= 30 ? g_pick.dir : "folder");
  g_phase = FilesPhase::List;
}

void key_list(input::Key k, bool held) {
  if (held) {
    if (k == input::Key::Ok) {
      g_msg[0] = 0;
      open_menu();
      mark_dirty();
    }
    return;
  }
  g_msg[0] = 0;
  const int n = (int)g_main.n;
  switch (k) {
    case input::Key::Back: {
      char leaf[NAME_CAP];
      if (!go_up(g_main, leaf, sizeof leaf)) {
        pop();
        return;
      }
      g_main.sel = g_main.top = 0;
      reload_main();
      select_name(g_main, leaf);
      break;
    }
    case input::Key::Ok: {
      const Rec* r = current();
      if (r && r->dir) {
        if (r->cut || !go_down(g_main, r->name)) {
          say("Path too long");
          break;
        }
        g_main.sel = g_main.top = 0;
        reload_main();
      } else {
        open_menu();
      }
      break;
    }
    case input::Key::Prev:
    case input::Key::Left:
      if (n) g_main.sel = (g_main.sel + n - 1) % n;
      break;
    case input::Key::Next:
    case input::Key::Right:
      if (n) g_main.sel = (g_main.sel + 1) % n;
      break;
    default: return;
  }
  clamp_window(g_main, rows_per_page(true));
  mark_dirty();
}

void key_dialog(input::Key k, bool held) {
  if (held) return;
  const ui::Dialog::Result r = g_dialog.key(k);
  if (r.kind == ui::Dialog::Kind::None) {
    mark_dirty();
    return;
  }
  const FilesPhase was = g_phase;
  g_phase = FilesPhase::List;
  if (r.kind == ui::Dialog::Kind::Cancel) {
    if (was == FilesPhase::ConfirmSystem && g_confirm_move) close_picker();
    g_confirm_move = false;
    mark_dirty();
    return;
  }
  if (was == FilesPhase::Menu || was == FilesPhase::More) {
    switch (g_acts[r.index]) {
      case Act::Delete:
        g_confirm_move = false;
        if (fo::is_system(g_target)) {
          static const char* const o[2] = {"Cancel", "Continue"};
          snprintf(g_dlg_msg, sizeof g_dlg_msg,
                   "%s belongs to Shipwright. Deleting it can lose settings, saved places or reading progress.", g_target_name);
          open_dialog("System file", g_dlg_msg, o, 2, 0);
          g_phase = FilesPhase::ConfirmSystem;
        } else if (top_level_dir(g_target, g_target_dir)) {
          static const char* const o[2] = {"Cancel", "Continue"};
          snprintf(g_dlg_msg, sizeof g_dlg_msg, "%s is one of Shipwright's main folders. Deleting it removes everything in it.",
                   g_target_name);
          open_dialog("Main folder", g_dlg_msg, o, 2, 0);
          g_phase = FilesPhase::ConfirmSystem;
        } else {
          ask_delete();
        }
        break;
      case Act::Rename:
        kbd().open("Rename", g_target_name, 100, false);
        g_msg[0] = 0;
        g_phase = FilesPhase::Rename;
        break;
      case Act::Move: open_picker(); break;
      case Act::More: open_more(); break;
      case Act::NewFolder:
        kbd().open("New folder name", "", 60, false);
        g_msg[0] = 0;
        g_phase = FilesPhase::NewFolder;
        break;
      case Act::Sort:
        g_sort = g_sort == FilesSort::Name ? FilesSort::Size : g_sort == FilesSort::Size ? FilesSort::Type : FilesSort::Name;
        sort_list(g_main);
        g_main.sel = g_main.top = 0;
        break;
    }
  } else if (was == FilesPhase::ConfirmSystem) {
    if (g_confirm_move) {
      g_confirm_move = false;
      if (r.index == 1) {
        g_phase = FilesPhase::Picker;  // an error keeps the picker open, as before
        do_move_now();
      } else {
        close_picker();
      }
    } else if (r.index == 1) {
      ask_delete();  // second confirm: the normal one (with the folder counts)
    }
  } else if (was == FilesPhase::Confirm) {
    if (r.index == 1) do_delete();
  }
  mark_dirty();
}

void key_keyboard(input::Key k, bool held) {
  const ui::Keyboard::Result r = kbd().key(k, held);
  if (r == ui::Keyboard::Result::Cancel) {
    g_phase = FilesPhase::List;
    g_msg[0] = 0;
  } else if (r == ui::Keyboard::Result::Changed) {
    g_msg[0] = 0;
  } else if (r == ui::Keyboard::Result::Submit) {
    const char* name = kbd().text();
    if (!name[0]) {
      say("Type a name first");
    } else if (g_phase == FilesPhase::Rename) {
      const fo::Err e = fo::rename_path(g_target, name);
      if (e != fo::Err::Ok) {
        say(fo::err_text(e));  // stay in the keyboard so the name can be fixed
      } else {
        char keep[NAME_CAP];
        snprintf(keep, sizeof keep, "%s", name);
        reload_main();
        select_name(g_main, keep);
        say("Renamed");
        g_phase = FilesPhase::List;
      }
    } else {
      const fo::Err e = fo::make_dir(g_main.dir, name);
      if (e != fo::Err::Ok) {
        say(fo::err_text(e));
      } else {
        char keep[NAME_CAP];
        snprintf(keep, sizeof keep, "%s", name);
        reload_main();
        select_name(g_main, keep);
        say("Folder created");
        g_phase = FilesPhase::List;
      }
    }
  }
  mark_dirty();
}

void key_picker(input::Key k, bool held) {
  if (held) return;
  g_msg[0] = 0;
  const int total = (int)g_pick.n + 1;
  switch (k) {
    case input::Key::Back: {
      char leaf[NAME_CAP];
      if (!go_up(g_pick, leaf, sizeof leaf)) {
        close_picker();
        break;
      }
      pick_load();
      for (size_t i = 0; i < g_pick.n; i++)
        if (strcmp(g_pick.recs[i].name, leaf) == 0) g_pick.sel = (int)i + 1;
      break;
    }
    case input::Key::Ok:
      if (g_pick.sel == 0) {
        do_move();
      } else if (!go_down(g_pick, g_pick.recs[g_pick.sel - 1].name)) {
        say("Path too long");
      } else {
        pick_load();
      }
      break;
    case input::Key::Prev:
    case input::Key::Left: g_pick.sel = (g_pick.sel + total - 1) % total; break;
    case input::Key::Next:
    case input::Key::Right: g_pick.sel = (g_pick.sel + 1) % total; break;
    default: return;
  }
  mark_dirty();
}

void key(input::Key k, bool held) {
  switch (g_phase) {
    case FilesPhase::List: key_list(k, held); break;
    case FilesPhase::Menu:
    case FilesPhase::More:
    case FilesPhase::Confirm:
    case FilesPhase::ConfirmSystem: key_dialog(k, held); break;
    case FilesPhase::Rename:
    case FilesPhase::NewFolder: key_keyboard(k, held); break;
    case FilesPhase::Picker: key_picker(k, held); break;
  }
}

void enter() {
  g_ready = true;
  g_msg[0] = 0;
  g_phase = FilesPhase::List;
  snprintf(g_main.dir, sizeof g_main.dir, "/");
  g_main.sel = g_main.top = 0;
  if (!alloc_recs(g_main)) {  // no PSRAM: an empty list rather than a crash
    g_main.n = 0;
  } else {
    reload_main();
  }
  mark_dirty();
}
void leave() {
  g_ready = false;
  free_recs(g_main);
  free_recs(g_pick);
}

}  // namespace

void files_reset() {
  free_recs(g_main);
  free_recs(g_pick);
  g_phase = FilesPhase::List;
  g_sort = FilesSort::Name;
  g_ready = false;
  g_msg[0] = 0;
  g_free_override = -1;
  snprintf(g_main.dir, sizeof g_main.dir, "/");
  g_main.sel = g_main.top = 0;
  g_dialog = ui::Dialog();
  kbd() = ui::Keyboard();
}
FilesPhase files_phase() { return g_phase; }
const char* files_dir() { return g_main.dir; }
int files_count() { return (int)g_main.n; }
const char* files_name(int i) { return i >= 0 && i < (int)g_main.n ? g_main.recs[i].name : nullptr; }
bool files_is_dir(int i) { return i >= 0 && i < (int)g_main.n && g_main.recs[i].dir; }
int files_selected() { return g_main.sel; }
const char* files_message() { return g_msg; }
FilesSort files_sort() { return g_sort; }
const char* files_picker_dir() { return g_pick.dir; }
int files_picker_count() { return (int)g_pick.n; }
void files_set_free_override(int64_t bytes) { g_free_override = bytes; }

const ui::Screen files_screen = {enter, key, nullptr, draw, leave};

}  // namespace shell
}  // namespace apps
