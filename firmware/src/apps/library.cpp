// Library (plan 2.9, Phase 3C): lists the EPUB and TXT files under /books (any depth), recent reads first (from
// /data/books/<id8>/state.json), then the rest A-Z. The scan only lists directories and reads the small state files;
// no book is opened and no metadata parsed (500 books stay cheap). Drawn on the Shipwright chrome (Phase 4.5): top bar
// "Library", two-line rows (bold title; author or file type and progress) with the book icon, a status line and the
// key-hint bar. Portable: hal/* only.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdint.h>

#include <algorithm>
#include <string>

#include "apps/reader.h"
#include "apps/shell.h"
#include "budget.h"
#include "gfx/icons.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "sys/fsutil.h"
#include "sys/watchdog.h"
#include "ui/chrome.h"

namespace apps {
namespace shell {

// Hooks for the Reader app (3D) and for tests. Declared by their users until shell.h grows a header for them.
void library_set_open_handler(bool (*fn)(const char* path));
void library_reset();
int library_count();
const char* library_path(int i);
const char* library_title(int i);
int library_selected();
const char* library_message();
int library_rows_per_page();
extern const ui::Screen library_screen;

namespace {

constexpr int MAX_DEPTH = 8;
constexpr uint32_t NO_AUTHOR = UINT32_MAX;
constexpr int ROW_H = 66;      // two-line row: bold title over a small second line
constexpr int ICON_X = ui::chrome::MARGIN;
constexpr int TEXT_X = ICON_X + gfx::ICON_PX + 12;

// Everything the scan keeps lives in one PSRAM arena (plan 1.6; internal SRAM is never used for per-book data):
// [Rec array of LIBRARY_MAX_BOOKS][string pool]. Strings grow from the front of the pool (paths, titles); the
// directory paths still to visit stack up from the back and are released as each directory finishes.
struct Rec {
  uint32_t path;  // pool offset of the NUL-terminated path
  uint32_t title;  // pool offset of the title (state.json title, else the file name without extension)
  uint32_t author; // pool offset of the author (state.json "author"), NO_AUTHOR when unknown
  uint32_t updated;
  uint32_t size;
  int32_t pct;
};

uint8_t* g_arena = nullptr;
Rec* g_books = nullptr;
size_t g_n = 0;
char* g_pool = nullptr;
size_t g_front = 0, g_back = 0, g_pool_size = 0;
int g_sel = 0, g_top = 0;
bool (*g_open)(const char*) = nullptr;
bool g_ready = false;  // the screen is live (enter() ran)
char g_msg[32] = "";   // one-line notice in the footer until the next key ("Path too long")

// A scan this big shows a Working frame (plan 2.4): by book count, or by time on a slow card.
constexpr size_t WORKING_AFTER_BOOKS = 100;
constexpr uint32_t WORKING_AFTER_MS = 600;
uint32_t g_scan_ms = 0;
bool g_working_shown = false;

const char* pstr(uint32_t off) { return g_pool + off; }

void draw_working() {
  uint8_t* fb = hal::display::fb();
  char line[32];
  snprintf(line, sizeof line, "%u books so far", (unsigned)g_n);
  ui::chrome::Painter pt(fb);
  pt.target().clear();
  ui::chrome::TopBar tb;
  tb.title = "Library";
  book_reader::fill_top_bar(&tb);
  pt.top_bar(tb);
  const ui::chrome::Rect r = ui::chrome::Painter::content_rect();
  pt.text(ui::chrome::MARGIN, r.y + 24, "Scanning...", ui::chrome::Font::LargeBold);
  pt.text(ui::chrome::MARGIN, r.y + 24 + pt.line_h(ui::chrome::Font::LargeBold) + 8, line);
  const char* none[ui::chrome::HINT_SLOTS] = {"", "", "", ""};
  pt.hint_bar(none);
  policy().on_key();
  policy().show(hal::display::Mode::Fast);
}

// Called once per directory and per state file: keeps the 30 s task watchdog fed on a huge card and shows the
// Working frame once the scan turns out to be long. The frame is drawn once; the scan has no cheaper way to report.
void scan_progress() {
  sys::watchdog::feed();
  if (g_working_shown || !g_ready) return;
  if (g_n >= WORKING_AFTER_BOOKS || hal::clock::millis() - g_scan_ms >= WORKING_AFTER_MS) {
    g_working_shown = true;
    draw_working();
  }
}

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

// Copies a (a, optional "/" + b) string to the pool front; returns its offset or UINT32_MAX when full.
uint32_t pool_front(const char* a, const char* b = nullptr, size_t b_len = 0) {
  const size_t al = strlen(a), need = al + (b ? 1 + b_len : 0) + 1;
  if (g_front + need > g_back) return UINT32_MAX;
  char* d = g_pool + g_front;
  memcpy(d, a, al);
  if (b) {
    d[al] = '/';
    memcpy(d + al + 1, b, b_len);
  }
  d[need - 1] = 0;
  const uint32_t off = (uint32_t)g_front;
  g_front += need;
  return off;
}

struct Scan {
  const char* dir;  // pool string
  size_t first;     // first record of this directory
  bool full = false;
};
bool scan_cb(void* ctx, const hal::fs::Ent& e) {
  Scan& s = *(Scan*)ctx;
  if (e.name[0] == '.' || s.full) return true;
  const size_t nl = strlen(e.name);
  if (e.dir) {
    const size_t dl = strlen(s.dir), need = dl + 1 + nl + 1;
    if (g_back < g_front + need) {
      s.full = true;
      return true;
    }
    g_back -= need;
    char* d = g_pool + g_back;
    memcpy(d, s.dir, dl);
    d[dl] = '/';
    memcpy(d + dl + 1, e.name, nl + 1);
  } else if (has_ext(e.name, ".epub") || has_ext(e.name, ".txt")) {
    if (g_n >= budget::LIBRARY_MAX_BOOKS) {
      s.full = true;
      return true;
    }
    Rec r = {};
    r.path = pool_front(s.dir, e.name, nl);
    if (r.path == UINT32_MAX) {
      s.full = true;
      return true;
    }
    const char* stem = e.name;
    const size_t stem_n = nl - (has_ext(e.name, ".epub") ? 5 : 4);
    char* t = g_pool + g_front;
    if (g_front + stem_n + 1 > g_back) {
      s.full = true;
      return true;
    }
    memcpy(t, stem, stem_n);
    t[stem_n] = 0;
    r.title = (uint32_t)g_front;
    g_front += stem_n + 1;
    r.size = e.size;
    r.pct = -1;
    r.author = NO_AUTHOR;
    g_books[g_n++] = r;
  }
  return true;
}

// Value of a top-level number key ("updated":123) in the part of the JSON before "marks".
bool json_num(const char* j, const char* key, long* out) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(j, pat);
  if (!p) return false;
  p += strlen(pat);
  while (*p == ' ') p++;
  char* end;
  const long v = strtol(p, &end, 10);
  if (end == p) return false;
  *out = v;
  return true;
}
bool json_str(const char* j, const char* key, std::string& out) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(j, pat);
  if (!p) return false;
  p += strlen(pat);
  while (*p == ' ') p++;
  if (*p != '"') return false;
  out.clear();
  for (p++; *p && *p != '"'; p++) {
    if (*p == '\\' && p[1]) {
      p++;
      out += (*p == 'n' || *p == 't') ? ' ' : *p;  // \uXXXX stays as written: ponytail, titles are display only
    } else {
      out += *p;
    }
  }
  return true;
}

void read_state(Rec& b) {
  char id[9];
  sys::fsutil::id8(pstr(b.path), b.size, id);
  char sp[64];
  snprintf(sp, sizeof sp, "/data/books/%s/state.json", id);
  std::string j;  // transient (up to budget::STATE_JSON_MAX), freed before the next book
  if (!sys::fsutil::read_file(sp, j, budget::STATE_JSON_MAX)) return;
  const size_t m = j.find("\"marks\"");
  if (m != std::string::npos) j.resize(m);
  long v;
  if (json_num(j.c_str(), "updated", &v) && v > 0) b.updated = (uint32_t)v;
  if (json_num(j.c_str(), "pct", &v) && v >= 0 && v <= 100) b.pct = (int)v;
  std::string t;
  if (json_str(j.c_str(), "title", t) && !t.empty()) {
    const uint32_t off = pool_front(t.c_str());
    if (off != UINT32_MAX) b.title = off;  // pool full: keep the file-name title
  }
  if (json_str(j.c_str(), "author", t) && !t.empty()) {
    const uint32_t off = pool_front(t.c_str());
    if (off != UINT32_MAX) b.author = off;
  }
}

void scan_dir(const char* dir, int depth) {
  Scan s;
  s.dir = dir;
  s.first = g_n;
  const size_t back0 = g_back;
  scan_progress();
  hal::fs::list(dir, scan_cb, &s);
  for (size_t i = s.first; i < g_n; i++) {
    if ((i & 15) == 0) scan_progress();
    read_state(g_books[i]);
  }
  if (depth < MAX_DEPTH) {
    // Subdirectories sit contiguously in [g_back, back0); children push below and pop again, so the region is stable.
    const size_t lo = g_back;
    for (size_t off = back0; off > lo;) {
      // walk backwards over NUL-terminated strings: find the start of the string ending at off - 1
      size_t st = off - 1;
      while (st > lo && g_pool[st - 1] != 0) st--;
      if (g_n >= budget::LIBRARY_MAX_BOOKS) break;
      scan_dir(g_pool + st, depth + 1);
      off = st;
    }
  }
  g_back = back0;
}

// Sort key: lower-cased file name stem, taken from the path.
int stem_cmp(const char* pa, const char* pb) {
  const char* a = strrchr(pa, '/');
  const char* b = strrchr(pb, '/');
  a = a ? a + 1 : pa;
  b = b ? b + 1 : pb;
  const char* ea = strrchr(a, '.');
  const char* eb = strrchr(b, '.');
  const size_t na = ea ? (size_t)(ea - a) : strlen(a), nb = eb ? (size_t)(eb - b) : strlen(b);
  for (size_t i = 0;; i++) {
    if (i == na || i == nb) return i == na ? (i == nb ? 0 : -1) : 1;
    int ca = (unsigned char)a[i], cb = (unsigned char)b[i];
    if (ca >= 'A' && ca <= 'Z') ca += 32;
    if (cb >= 'A' && cb <= 'Z') cb += 32;
    if (ca != cb) return ca < cb ? -1 : 1;
  }
}

void rescan() {
  g_scan_ms = hal::clock::millis();
  g_working_shown = false;
  g_n = 0;
  g_front = 0;
  g_back = g_pool_size;
  if (hal::fs::mounted()) {
    const uint32_t root = pool_front("/books");
    scan_dir(pstr(root), 0);
  }
  std::sort(g_books, g_books + g_n, [](const Rec& a, const Rec& b) {
    if ((a.updated > 0) != (b.updated > 0)) return a.updated > 0;
    if (a.updated != b.updated) return a.updated > b.updated;
    const int c = stem_cmp(pstr(a.path), pstr(b.path));
    if (c) return c < 0;
    return strcmp(pstr(a.path), pstr(b.path)) < 0;
  });
  g_sel = g_top = 0;
}

int rows_per_page() {
  const int n = ui::chrome::Painter::content_rect(true).h / ROW_H;
  return n < 1 ? 1 : n;
}

void clamp_window() {
  const int n = (int)g_n, rows = rows_per_page();
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + rows) g_top = g_sel - rows + 1;
  if (g_top > n - rows) g_top = n - rows;
  if (g_top < 0) g_top = 0;
}

void free_arena() {
  if (g_arena) hal::power::psram_free_block(g_arena);
  g_arena = nullptr;
  g_books = nullptr;
  g_pool = nullptr;
  g_n = 0;
}

void enter() {
  g_msg[0] = 0;
  g_ready = true;
  const size_t recs = budget::LIBRARY_MAX_BOOKS * sizeof(Rec);
  g_arena = (uint8_t*)hal::power::psram_alloc(budget::LIBRARY_ARENA);
  if (!g_arena) {  // no PSRAM: an empty list rather than a crash
    g_books = nullptr;
    g_n = 0;
    mark_dirty();
    return;
  }
  g_books = (Rec*)g_arena;
  g_pool = (char*)g_arena + recs;
  g_pool_size = budget::LIBRARY_ARENA - recs;
  rescan();
  mark_dirty();
}
void leave() {
  g_ready = false;
  free_arena();
}

void key(input::Key k, bool held) {
  if (held) return;
  g_msg[0] = 0;
  const int n = (int)g_n;
  switch (k) {
    case input::Key::Back: pop(); return;
    case input::Key::Ok:
      if (n && g_open) {
        const char* path = pstr(g_books[g_sel].path);
        // The one path validator caps card paths at 120 bytes (sys/fsutil.h); say so instead of ignoring Ok.
        if (strlen(path) > sys::fsutil::PATH_MAX_LEN) snprintf(g_msg, sizeof g_msg, "Path too long");
        else if (!g_open(path)) snprintf(g_msg, sizeof g_msg, "Cannot open this book");
        else return;
        mark_dirty();
      }
      return;
    case input::Key::Prev:
    case input::Key::Left:
      if (n) g_sel = (g_sel + n - 1) % n;
      break;
    case input::Key::Next:
    case input::Key::Right:
      if (n) g_sel = (g_sel + 1) % n;
      break;
    default: return;
  }
  clamp_window();
  mark_dirty();
}

// "EPUB 1.2 MB" style file description for a row without a known author.
void file_desc(const Rec& b, char* out, size_t cap) {
  const char* p = pstr(b.path);
  const char* kind = has_ext(p, ".epub") ? "EPUB" : "TXT";
  if (b.size >= 1024 * 1024) snprintf(out, cap, "%s  %u.%u MB", kind, (unsigned)(b.size >> 20), (unsigned)((b.size >> 10) % 1024 * 10 / 1024));
  else snprintf(out, cap, "%s  %u KB", kind, (unsigned)((b.size + 1023) >> 10));
}

void draw_row(ui::chrome::Painter& pt, const Rec& b, int y, bool sel) {
  using ui::chrome::Font;
  const int right = gfx::W - ui::chrome::MARGIN;
  if (sel) pt.target().frame(ui::chrome::MARGIN / 2, y + 1, gfx::W - ui::chrome::MARGIN, ROW_H - 2, 2);
  gfx::draw_icon(pt.target(), ICON_X, y + (ROW_H - gfx::ICON_PX) / 2, "book");
  const int h1 = pt.line_h(Font::BodyBold), h2 = pt.line_h(Font::Small);
  const int ty = y + (ROW_H - (h1 + h2 + 2)) / 2;
  char buf[160];
  pt.fit(pstr(b.title), Font::BodyBold, right - TEXT_X, buf, sizeof buf);
  pt.text(TEXT_X, ty, buf, Font::BodyBold);
  char who[96];
  if (b.author != NO_AUTHOR) snprintf(who, sizeof who, "%s", pstr(b.author));
  else file_desc(b, who, sizeof who);
  char prog[12];
  if (b.pct >= 0) snprintf(prog, sizeof prog, "%d%%", b.pct);
  else snprintf(prog, sizeof prog, "new");
  const int pw = pt.text_width(prog, Font::Small);
  pt.text(right - pw, ty + h1 + 2, prog, Font::Small);
  pt.fit(who, Font::Small, right - TEXT_X - pw - 16, buf, sizeof buf);
  pt.text(TEXT_X, ty + h1 + 2, buf, Font::Small);
}

void draw() {
  if (!g_ready) return;
  using ui::chrome::Font;
  uint8_t* fb = hal::display::fb();
  ui::chrome::Painter pt(fb);
  pt.target().clear();
  const int n = (int)g_n;
  ui::chrome::TopBar tb;
  tb.title = "Library";
  book_reader::fill_top_bar(&tb);
  pt.top_bar(tb);
  const ui::chrome::Rect r = ui::chrome::Painter::content_rect(true);
  if (!n) {
    const bool card = hal::fs::mounted();
    const char* l1 = card ? "No books yet" : "No SD card";
    const char* l2 = card ? "Put EPUB or TXT files in /books," : "Insert a card to read.";
    const char* l3 = card ? "or use Transfer from Home." : "";
    pt.text(ui::chrome::MARGIN, r.y + 24, l1, Font::LargeBold);
    pt.text(ui::chrome::MARGIN, r.y + 24 + pt.line_h(Font::LargeBold) + 10, l2, Font::Body);
    pt.text(ui::chrome::MARGIN, r.y + 24 + pt.line_h(Font::LargeBold) + 10 + pt.line_h(Font::Body) + 4, l3, Font::Body);
  } else {
    clamp_window();
    const int rows = rows_per_page();
    for (int i = g_top; i < n && i < g_top + rows; i++) draw_row(pt, g_books[i], r.y + (i - g_top) * ROW_H, i == g_sel);
  }
  char st[48] = "";
  if (g_msg[0]) snprintf(st, sizeof st, "%s", g_msg);
  else if (n) snprintf(st, sizeof st, "%d of %d", g_sel + 1, n);
  pt.status_line(st);
  const char* hints[ui::chrome::HINT_SLOTS] = {"home", n ? "open" : "", "prev", "next"};
  pt.hint_bar(hints);
}

}  // namespace

void library_set_open_handler(bool (*fn)(const char* path)) { g_open = fn; }
void library_reset() {
  free_arena();
  g_sel = g_top = 0;
}
int library_count() { return (int)g_n; }
const char* library_path(int i) { return i >= 0 && i < (int)g_n ? pstr(g_books[i].path) : nullptr; }
const char* library_title(int i) { return i >= 0 && i < (int)g_n ? pstr(g_books[i].title) : nullptr; }
int library_selected() { return g_sel; }
const char* library_message() { return g_msg; }
int library_rows_per_page() { return rows_per_page(); }

const ui::Screen library_screen = {enter, key, nullptr, draw, leave};

}  // namespace shell
}  // namespace apps
