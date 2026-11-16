#include <climits>
#include "apps/reader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#include <epub/ImageProbe.h>

#include "apps/dictionary.h"
#include "apps/notes.h"
#include "apps/settings.h"
#include "apps/sysui.h"
#include "apps/shell.h"
#include "apps/stats.h"
#include "budget.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/input.h"
#include "hal/net.h"
#include <new>

#include "hal/power.h"
#include "reader/notes.h"
#include "reader/pager.h"
#include "reader/search.h"
#include "reader/select.h"
#include "sys/fsutil.h"
#include "sys/radio.h"
#include "sys/readstats.h"
#include "sys/settings.h"
#include "sys/tilt.h"
#include "sys/timeutil.h"
#include "ui/chrome.h"
#include "ui/layout.h"
#include "ui/widgets.h"

namespace apps {
namespace book_reader {
namespace {

namespace rn = ::reader::notes;

using ::reader::Err;
using ::reader::PagePos;
using ::reader::Position;
using ::reader::Session;

constexpr int MAX_MARKS = 32;
constexpr int LABEL_MAX = 48;

struct Mark {
  uint16_t spine = 0;
  uint32_t ch = 0;
  uint8_t pct = 0;
  int64_t at = 0;
  char label[LABEL_MAX] = "";
};

// /data/books/<id8>/state.json (plan 3.3 schema). ponytail: keys this app does not know are not preserved on
// rewrite, upgrade path: keep the raw object and patch it like sys::settings does.
// The bookmark table (about 2.3 KB) is one shared heap block, not static DRAM (size_gate); there is only one State.
Mark* marks_store() {
  static Mark* m = nullptr;
  if (!m) m = new Mark[MAX_MARKS];
  return m;
}

struct State {
  bool have = false;  // a state file was found (the book was opened before)
  Position pos;
  int pct = 0;
  Mark* marks = marks_store();
  int n = 0;
};

// The session (about 1.9 KB) lives in PSRAM, created on first use: internal RAM is the scarce budget (size gate).
Session& session_obj() {
  static Session* p = nullptr;
  if (!p) {
#ifdef ARDUINO
    void* m = hal::power::psram_alloc(sizeof(Session));
    p = m ? new (m) Session() : new Session();
#else
    p = new Session();  // host: the test HAL frees every PSRAM block on reset, so keep this outside it
#endif
  }
  return *p;
}
#define g_s (session_obj())
State g_st;
char g_path[sys::fsutil::PATH_MAX_LEN + 1] = "";  // the library refuses longer paths with a message
Mode g_mode = Mode::Error;
Position g_cur;       // reading position: first character of the page on screen, survives relayout
PagePos g_pp;         // the page on screen
uint32_t g_pages = 0; // pages in the current chapter
int g_sel = 0;        // selection in the menu / lists
int g_scroll = 0;
char g_err[48] = "";
char g_note[40] = "";
ui::Keyboard* g_kbp = nullptr;  // heap, see ui::lazy_keyboard
ui::Keyboard& kbd() { return ui::lazy_keyboard(g_kbp); }
::reader::search::Search g_search;
char g_query[::reader::search::QUERY_MAX + 1] = "";  // last in-book search text (prefills the keyboard)
void (*g_progress_hook)(int, int) = nullptr;
bool g_search_stopped = false;  // Back cut the search short: the partial results are shown with "Search stopped"
bool g_swallow_back = false;    // the Back that stopped it is still down: its release must not leave the results
MenuEntry g_entries[MAX_MENU_ENTRIES];
int g_nentries = 0;
::reader::select::Selector g_selector;  // Mode::Select: the word cursor on the current page
bool g_cover_up = false;  // the cover is the frame on the panel: it stands in for "Working..." on a first open

// ---------------------------------------------------------------------------------------------- state.json

void state_path(char* out, size_t cap) { snprintf(out, cap, "/data/books/%s/state.json", g_s.id8()); }

void put_str(std::string& o, const char* s) {
  o += '"';
  for (; *s; s++) {
    const unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') {
      o += '\\';
      o += (char)c;
    } else {
      o += c < 0x20 ? ' ' : (char)c;
    }
  }
  o += '"';
}

void save_state() {
  if (!g_s.is_open() || !hal::fs::mounted()) return;
  char path[64];
  state_path(path, sizeof path);
  if (!sys::fsutil::path_ok(path)) return;
  char b[96];
  std::string o = "{\"v\":1,\"path\":";
  put_str(o, g_s.path());
  o += ",\"title\":";
  put_str(o, g_s.title());
  o += ",\"author\":";
  put_str(o, g_s.author());
  snprintf(b, sizeof b, ",\"spine\":%u,\"char\":%lu,\"pct\":%d,\"updated\":%lld,\"marks\":[", (unsigned)g_cur.spine,
           (unsigned long)g_cur.ch, g_st.pct, (long long)hal::clock::now());
  o += b;
  for (int i = 0; i < g_st.n; i++) {
    const Mark& m = g_st.marks[i];
    snprintf(b, sizeof b, "%s{\"spine\":%u,\"char\":%lu,\"pct\":%u,\"label\":", i ? "," : "", (unsigned)m.spine,
             (unsigned long)m.ch, (unsigned)m.pct);
    o += b;
    put_str(o, m.label);
    snprintf(b, sizeof b, ",\"at\":%lld}", (long long)m.at);
    o += b;
  }
  o += "]}\n";
  sys::fsutil::write_atomic(path, o.data(), o.size());
}

struct Cur {
  const char* p;
  const char* e;
};
void ws(Cur& c) {
  while (c.p < c.e && (*c.p == ' ' || *c.p == '\n' || *c.p == '\r' || *c.p == '\t')) c.p++;
}
bool eat(Cur& c, char ch) {
  ws(c);
  if (c.p < c.e && *c.p == ch) {
    c.p++;
    return true;
  }
  return false;
}
// A JSON string (the cursor on the opening quote), truncated to cap-1 bytes.
bool jstr(Cur& c, char* out, size_t cap) {
  if (!eat(c, '"')) return false;
  size_t n = 0;
  while (c.p < c.e && *c.p != '"') {
    char ch = *c.p++;
    if (ch == '\\' && c.p < c.e) {
      ch = *c.p++;
      if (ch == 'n' || ch == 't' || ch == 'r') ch = ' ';
      else if (ch == 'u') {
        c.p = c.e - c.p >= 4 ? c.p + 4 : c.e;
        ch = '?';
      }
    }
    if (n + 1 < cap) out[n++] = ch;
  }
  if (c.p >= c.e) return false;
  c.p++;
  if (cap) out[n] = 0;
  return true;
}
bool skip_value(Cur& c, int depth = 0) {
  ws(c);
  if (c.p >= c.e || depth > 8) return false;
  if (*c.p == '"') {
    char t[8];
    return jstr(c, t, sizeof t);
  }
  if (*c.p == '{' || *c.p == '[') {
    const char close = *c.p == '{' ? '}' : ']';
    c.p++;
    if (eat(c, close)) return true;
    for (;;) {
      if (close == '}') {
        char k[8];
        if (!jstr(c, k, sizeof k) || !eat(c, ':')) return false;
      }
      if (!skip_value(c, depth + 1)) return false;
      if (eat(c, close)) return true;
      if (!eat(c, ',')) return false;
    }
  }
  while (c.p < c.e && *c.p != ',' && *c.p != '}' && *c.p != ']') c.p++;  // number, true, false, null
  return true;
}
bool jnum(Cur& c, double* out) {
  ws(c);
  char* end = nullptr;
  *out = strtod(c.p, &end);
  if (end == c.p) return false;
  c.p = end;
  return true;
}
// Calls fn(key) for every member of the object at the cursor; fn consumes the value and returns false on a parse error.
template <class F>
bool each_member(Cur& c, F fn) {
  if (!eat(c, '{')) return false;
  if (eat(c, '}')) return true;
  for (;;) {
    char key[16];
    if (!jstr(c, key, sizeof key) || !eat(c, ':')) return false;
    if (!fn(key)) return false;
    if (eat(c, '}')) return true;
    if (!eat(c, ',')) return false;
  }
}

bool parse_mark(Cur& c, Mark* m) {
  return each_member(c, [&](const char* k) {
    double v;
    if (!strcmp(k, "label")) return jstr(c, m->label, sizeof m->label);
    if (!strcmp(k, "spine") || !strcmp(k, "char") || !strcmp(k, "pct") || !strcmp(k, "at")) {
      if (!jnum(c, &v)) return false;
      if (!strcmp(k, "spine")) m->spine = v < 0 ? 0 : v > 65534 ? 65534 : (uint16_t)v;
      else if (!strcmp(k, "char")) m->ch = v < 0 ? 0 : (uint32_t)v;
      else if (!strcmp(k, "pct")) m->pct = v < 0 ? 0 : v > 100 ? 100 : (uint8_t)v;
      else m->at = (int64_t)v;
      return true;
    }
    return skip_value(c);
  });
}

bool parse_state(const std::string& s, State* st) {
  Cur c{s.c_str(), s.c_str() + s.size()};
  *st = State();
  const bool ok = each_member(c, [&](const char* k) {
    double v;
    if (!strcmp(k, "spine") || !strcmp(k, "char") || !strcmp(k, "pct")) {
      if (!jnum(c, &v)) return false;
      if (!strcmp(k, "spine")) st->pos.spine = v < 0 ? 0 : v > 65534 ? 65534 : (uint16_t)v;
      else if (!strcmp(k, "char")) st->pos.ch = v < 0 ? 0 : (uint32_t)v;
      else st->pct = (int)v;
      return true;
    }
    if (!strcmp(k, "marks")) {
      if (!eat(c, '[')) return false;
      if (eat(c, ']')) return true;
      for (;;) {
        Mark m;
        if (!parse_mark(c, &m)) return false;
        if (st->n < MAX_MARKS) st->marks[st->n++] = m;
        if (eat(c, ']')) return true;
        if (!eat(c, ',')) return false;
      }
    }
    return skip_value(c);
  });
  st->have = ok;
  return ok;
}

void load_state() {
  g_st = State();
  char path[64];
  state_path(path, sizeof path);
  std::string raw;
  if (!sys::fsutil::path_ok(path) || !sys::fsutil::read_file(path, raw, budget::STATE_JSON_MAX)) return;
  if (!parse_state(raw, &g_st)) g_st = State();  // a corrupt file reads as a book never opened
}

// ---------------------------------------------------------------------------------------------- position

void set_error(const char* text) {
  snprintf(g_err, sizeof g_err, "%s", text);
  g_mode = Mode::Error;
  g_sel = g_scroll = 0;
  shell::mark_dirty();
}

// Progress figure and chapter page count for the page on screen.
void refresh_counts() {
  g_st.pct = (int)(g_s.percent(g_pp) + 0.5f);
  Err e = Err::Ok;
  g_pages = g_s.chapter_pages(g_pp.spine, &e);
}

// A page turn: g_cur becomes the first character of the page on screen.
void sync_cur() {
  Position p;
  if (g_s.position_of(g_pp, &p) == Err::Ok) g_cur = p;
  refresh_counts();
}

// Finds the page that holds g_cur under the current layout. g_cur itself stays exact (not snapped to the page
// start), so a chain of size changes does not drift backwards through the text.
bool relocate() {
  Err e = g_s.locate(g_cur, &g_pp);
  if (e != Err::Ok) {
    set_error(::reader::err_text(e));
    return false;
  }
  refresh_counts();
  return true;
}

void goto_position(Position p) {
  g_cur = p;
  if (!relocate()) return;
  g_mode = Mode::Page;
  save_state();
  shell::mark_dirty();
}

void turn(bool forward) {
  PagePos np = g_pp;
  Err e = Err::Ok;
  if (!(forward ? g_s.next(&np, &e) : g_s.prev(&np, &e))) {
    // A chapter that cannot be laid out: say so (Back leaves) instead of a "Working..." frame that stays.
    if (e != Err::Ok) set_error(::reader::err_text(e));
    else shell::mark_dirty();  // the Working frame (if one was shown) is replaced by the page again
    return;
  }
  g_pp = np;
  sync_cur();
  save_state();  // progress is written on every page turn
  sys::readstats::on_page_turn(g_s.id8(), hal::clock::now());
  shell::mark_dirty();
}

// ---------------------------------------------------------------------------------------------- bookmarks

void make_label(char* out, size_t cap) {
  out[0] = 0;
  freeink::book::Page pg;
  if (g_s.page(g_pp, &pg) == Err::Ok) {
    size_t n = 0;
    for (uint16_t i = 0; i < pg.runCount && n < 44; i++) {
      if (n && n + 1 < cap) out[n++] = ' ';
      for (uint16_t k = 0; k < pg.runs[i].len && n < 44 && n + 1 < cap; k++) {
        const char ch = pg.runs[i].text[k];
        out[n++] = (unsigned char)ch < 0x20 ? ' ' : ch;
      }
    }
    out[n] = 0;
    while (n > 0 && ((unsigned char)out[n - 1] & 0xC0) == 0x80) out[--n] = 0;  // no half UTF-8 sequence
    if (n > 0 && ((unsigned char)out[n - 1] & 0x80)) {
      // a lead byte left alone at the end
      size_t m = n - 1;
      if (((unsigned char)out[m] & 0xC0) == 0xC0) out[m] = 0;
    }
  }
  if (!out[0]) snprintf(out, cap, "%s", g_s.chapter_title(g_pp.spine));
}

void add_mark() {
  for (int i = 0; i < g_st.n; i++)
    if (g_st.marks[i].spine == g_cur.spine && g_st.marks[i].ch == g_cur.ch) {
      snprintf(g_note, sizeof g_note, "Already bookmarked");
      return;
    }
  if (g_st.n >= MAX_MARKS) {
    snprintf(g_note, sizeof g_note, "Bookmarks full");
    return;
  }
  Mark& m = g_st.marks[g_st.n];
  m = Mark();
  m.spine = g_cur.spine;
  m.ch = g_cur.ch;
  m.pct = (uint8_t)(g_st.pct < 0 ? 0 : g_st.pct > 100 ? 100 : g_st.pct);
  m.at = hal::clock::now();
  make_label(m.label, sizeof m.label);
  g_st.n++;
  snprintf(g_note, sizeof g_note, "Bookmark added");
  save_state();
}

void delete_mark(int i) {
  if (i < 0 || i >= g_st.n) return;
  for (int k = i; k + 1 < g_st.n; k++) g_st.marks[k] = g_st.marks[k + 1];
  g_st.n--;
  if (g_sel >= g_st.n) g_sel = g_st.n ? g_st.n - 1 : 0;
  save_state();
}

// ---------------------------------------------------------------------------------------------- menu

enum Act : uint8_t { kResume, kChapters, kSearch, kAddMark, kMarks, kSize, kJustify, kTilt, kClose, kEntry = 100 };
uint8_t g_acts[16 + MAX_MENU_ENTRIES];  // an Act, or kEntry + index into g_entries
int g_nacts = 0;

void build_acts() {
  g_nacts = 0;
  g_acts[g_nacts++] = kResume;
  if (g_s.toc_count() > 0) g_acts[g_nacts++] = kChapters;
  g_acts[g_nacts++] = kSearch;
  g_acts[g_nacts++] = kAddMark;
  g_acts[g_nacts++] = kMarks;
  for (int i = 0; i < g_nentries; i++) g_acts[g_nacts++] = (uint8_t)(kEntry + i);
  g_acts[g_nacts++] = kSize;
  g_acts[g_nacts++] = kJustify;
  g_acts[g_nacts++] = kTilt;
  g_acts[g_nacts++] = kClose;
}

const char* const kSizeNames[::reader::NUM_TEXT_SIZES] = {"Small", "Medium", "Large", "Extra large"};

// Tilt to turn (phase 9.3): the reader holds the IMU only while the option is on and a page is on screen.
bool g_tilt_on = false;
namespace tilt = ::sys::tilt;
void tilt_sync() {
  // ponytail: roll about the long axis only, so portrait only, upgrade path: remap the axis for landscape.
  const bool want = g_tilt_on && g_mode == Mode::Page && g_s.is_open() && !::reader::is_landscape(g_s.orientation());
  if (want == tilt::service::held(tilt::service::Holder::Reader)) return;
  if (want) {
    tilt::service::hold(tilt::service::Holder::Reader);
    (void)tilt::service::take_gesture();  // a gesture from before the page came back is stale
  } else {
    tilt::service::release(tilt::service::Holder::Reader);
  }
}
void tilt_toggle() {
  if (!tilt::service::available()) {
    snprintf(g_note, sizeof g_note, "No tilt sensor");
    shell::mark_dirty();
    return;
  }
  if (::reader::is_landscape(g_s.orientation())) {
    snprintf(g_note, sizeof g_note, "Tilt: portrait only");
    shell::mark_dirty();
    return;
  }
  g_tilt_on = !g_tilt_on;
  sys::settings::set_bool("reader.tilt", g_tilt_on);
  sys::settings::save();
  shell::mark_dirty();
}

void open_menu() {
  build_acts();
  g_mode = Mode::Menu;
  g_sel = g_scroll = 0;
  g_note[0] = 0;
  shell::mark_dirty();
}

void open_chapters() {
  g_mode = Mode::Chapters;
  g_scroll = 0;
  g_sel = 0;
  ::reader::TocRow r;
  for (uint16_t i = 0; i < g_s.toc_count(); i++)
    if (g_s.toc(i, &r) && r.spine != 0xFFFF && r.spine <= g_cur.spine) g_sel = i;
  shell::mark_dirty();
}

void change_layout(int size, bool justify) {
  g_s.set_layout(size, justify);
  sys::settings::set_int("text.size", size);
  sys::settings::set_bool("text.justify", justify);
  sys::settings::save();
  shell::policy().set_config(shell::display_config());  // display settings apply without a reboot
  relocate();  // same {spine, char} under the new layout
  shell::mark_dirty();
}

// ---------------------------------------------------------------------------------------------- search

void working_frame(void*);

void open_search_kb() {
  kbd().open("Search in book", g_query, ::reader::search::QUERY_MAX, false);
  g_note[0] = 0;
  g_mode = Mode::Search;
  shell::mark_dirty();
}

void search_build_hook(void*) {}  // the search paints its own "Searching chapter N of M" frame, not "Laying out"

// The Working frame (plan 2.4). The frame always lands in the framebuffer; it reaches the panel at most every
// kSearchFrameMs so a book of many short chapters does not refresh the panel once per chapter.
constexpr uint32_t kSearchFrameMs = 1500;
void draw_searching(int chapter, int chapters, bool show) {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, g_s.title());
  char l1[40], l2[40];
  snprintf(l1, sizeof l1, "Searching chapter %d of %d", chapter, chapters);
  snprintf(l2, sizeof l2, "%d matches so far", g_search.count());
  sysui::draw_note(p, ui::chrome::Painter::content_rect(), nullptr, "Working...", l1, l2);
  sysui::hint_bar(p, "", "", "", "");
  if (g_progress_hook) g_progress_hook(chapter, chapters);
  if (show) {
    shell::policy().on_key();
    shell::policy().show(hal::display::Mode::Fast);
  }
}

void run_search() {
  snprintf(g_query, sizeof g_query, "%s", kbd().text());
  g_search.release();
  if (!g_search.begin(&g_s, g_query)) {
    snprintf(g_note, sizeof g_note, "Cannot search for that");
    shell::mark_dirty();
    return;
  }
  g_s.set_build_hook(search_build_hook, nullptr);
  g_search_stopped = false;
  uint32_t last = 0;
  bool first = true;
  for (;;) {
    const uint32_t now = hal::clock::millis();
    const bool show = first || now - last >= kSearchFrameMs;
    draw_searching(g_search.chapter() + 1, g_search.chapters(), show);
    if (show) last = now;
    first = false;
    if (!g_search.step()) break;
    // Back between chapters stops the search; what was found so far stays.
    if (hal::input::raw() & hal::input::Back) {
      g_search_stopped = true;
      g_swallow_back = true;
      break;
    }
  }
  g_s.set_build_hook(working_frame, nullptr);
  g_mode = Mode::Results;
  g_sel = g_scroll = 0;
  shell::mark_dirty();
}

void activate_menu() {
  const int idx = g_acts[g_sel] >= kEntry ? g_acts[g_sel] - kEntry : -1;
  if (idx >= 0) {
    g_mode = Mode::Page;
    g_scroll = 0;
    shell::mark_dirty();
    if (idx < g_nentries && g_entries[idx].activate) g_entries[idx].activate();
    return;
  }
  switch ((Act)g_acts[g_sel]) {
    case kSearch: open_search_kb(); return;
    case kResume: g_mode = Mode::Page; break;
    case kChapters: open_chapters(); return;
    case kAddMark: add_mark(); break;
    case kMarks:
      g_mode = Mode::Marks;
      g_sel = g_scroll = 0;
      break;
    case kSize: change_layout((g_s.size_index() + 1) % ::reader::NUM_TEXT_SIZES, g_s.justify()); return;
    case kJustify: change_layout(g_s.size_index(), !g_s.justify()); return;
    case kTilt: tilt_toggle(); return;
    case kClose: shell::pop(); return;
    default: break;
  }
  shell::mark_dirty();
}

void move(int count, input::Key k) {
  if (count <= 0) return;
  if (k == input::Key::Prev || k == input::Key::Left) g_sel = (g_sel + count - 1) % count;
  else g_sel = (g_sel + 1) % count;
  shell::mark_dirty();
}

bool is_up_down(input::Key k) {
  return k == input::Key::Prev || k == input::Key::Left || k == input::Key::Next || k == input::Key::Right;
}

// ---------------------------------------------------------------------------------------------- drawing

// Pagination is about to block (plan 2.4): show "Working..." first, unless the cover is already up.
void working_frame(void*) {
  if (g_cover_up) {
    g_cover_up = false;
    return;
  }
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, g_s.title());
  sysui::draw_note(p, ui::chrome::Painter::content_rect(), nullptr, "Working...", "Laying out the text");
  sysui::hint_bar(p, "", "", "", "");
  shell::policy().on_key();
  shell::policy().show(hal::display::Mode::Fast);
}

void draw_cover() {
  const char* href = g_s.cover_href();
  if (!href || !g_s.zip()) return;
  const freeink::book::ZipEntry* ze = g_s.zip()->find(href);
  if (!ze) return;
  freeink::book::ImageInfo info;
  const size_t mark = g_s.scratch().mark();
  const freeink::book::BookStatus st = freeink::book::probeImage(g_s.source(), *ze, g_s.scratch(), &info);
  g_s.scratch().release(mark);
  if (st != freeink::book::BookStatus::Ok || info.width == 0 || info.height == 0) return;
  // Fit inside the page body, keeping the aspect ratio (a small cover is scaled up to fit).
  const ::reader::Geometry& geo = ::reader::geometry(g_s.orientation());
  const int maxw = geo.page_w - 2 * geo.margin_x, maxh = geo.body_h() - 2 * geo.margin_top;
  const int top = geo.body_top();
  int w = maxw, h = (int)((long)info.height * w / info.width);
  if (h > maxh) {
    h = maxh;
    w = (int)((long)info.width * h / info.height);
  }
  if (w < 1 || h < 1) return;
  freeink::book::PageImage pi{href, (int16_t)((geo.page_w - w) / 2), (int16_t)(top + (geo.body_h() - h) / 2),
                              (uint16_t)w, (uint16_t)h};
  freeink::book::Page page{};
  page.images = &pi;
  page.imageCount = 1;
  ::reader::Source src{&g_s.source(), g_s.zip(), &g_s.scratch()};
  ::reader::render(hal::display::fb(), page, g_s.fonts(), src, nullptr, g_s.orientation());
  shell::policy().on_key();
  shell::policy().show(hal::display::Mode::Clean);
  g_cover_up = true;
}

void draw_page() {
  freeink::book::Page pg;
  Err e = g_s.page(g_pp, &pg);
  if (e != Err::Ok) {
    set_error(::reader::err_text(e));
    return;
  }
  ::reader::Footer f;
  fill_top_bar(&f.top);
  f.top.title = g_s.title();
  f.page = (int)g_pp.page + 1;
  f.pages = (int)g_pages;
  ::reader::Source src{&g_s.source(), g_s.zip(), &g_s.scratch()};
  rn::set_view_spine(g_pp.spine);
  if (g_mode == Mode::Select && g_selector.active()) {
    // The selection frame goes between the text and the bars.
    ::reader::render(hal::display::fb(), pg, g_s.fonts(), src, nullptr, g_s.orientation());
    g_selector.draw(hal::display::fb());
    ::reader::draw_chrome(hal::display::fb(), f, g_s.orientation());
    // Select mode has its own hints (selection is portrait only): Left/Right = previous/next word; Up/Down keys move lines.
    ui::chrome::Painter hp(hal::display::fb());
    if (g_selector.extending()) sysui::hint_bar(hp, "cancel", "done", "prev", "next");
    else sysui::hint_bar(hp, "back", "select", "prev", "next");
    return;
  }
  ::reader::render(hal::display::fb(), pg, g_s.fonts(), src, &f, g_s.orientation());
}

// Sub-screens on the chrome (status bar with the book title, section header, rows of sysui's row sizes, key hints).
// Rows are fetched on demand; g_scroll is the index of the first visible row.
using RowFn = void (*)(int i, sysui::Row* r, char* buf, size_t cap);

void draw_list(const char* section, int count, RowFn fn, bool two_line, const char* status, const char* const hints[4]) {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  const ui::chrome::Rect cr = ui::chrome::Painter::content_rect(true);
  int y = cr.y;
  y += sysui::draw_section(p, y, section);
  sysui::Row probe;
  probe.two_line = two_line;
  const int rh = sysui::row_h(probe);
  int vis = (cr.y + cr.h - y) / rh;
  if (vis < 1) vis = 1;
  if (g_sel < g_scroll) g_scroll = g_sel;
  if (g_sel >= g_scroll + vis) g_scroll = g_sel - vis + 1;
  if (g_scroll > count - vis) g_scroll = count > vis ? count - vis : 0;
  if (g_scroll < 0) g_scroll = 0;
  char buf[128];
  for (int i = g_scroll; i < count && i < g_scroll + vis; i++) {
    sysui::Row r;
    r.two_line = two_line;
    r.chevron = false;
    r.rule = true;
    r.selected = i == g_sel;
    buf[0] = 0;
    fn(i, &r, buf, sizeof buf);
    y += sysui::draw_row(p, y, r);
  }
  sysui::top_bar(p, g_s.title());
  p.status_line(status);
  sysui::hint_bar(p, hints[0], hints[1], hints[2], hints[3]);
}

char g_val[24];

void menu_row(int i, sysui::Row* r, char*, size_t) {
  if (g_acts[i] >= kEntry) {
    const MenuEntry& e = g_entries[g_acts[i] - kEntry];
    r->label = e.label;
    r->trail = e.trail ? e.trail() : nullptr;
    return;
  }
  switch ((Act)g_acts[i]) {
    case kSearch: r->label = "Search"; break;
    case kResume: r->label = "Resume reading"; break;
    case kChapters: r->label = "Chapters"; break;
    case kAddMark: r->label = "Add bookmark"; break;
    case kMarks:
      snprintf(g_val, sizeof g_val, "%d", g_st.n);
      r->label = "Bookmarks";
      r->trail = g_val;
      break;
    case kSize:
      r->label = "Text size";
      r->trail = kSizeNames[g_s.size_index()];
      break;
    case kJustify:
      r->label = "Justify text";
      r->trail = g_s.justify() ? "on" : "off";
      break;
    case kTilt:
      r->label = "Tilt to turn";
      r->trail = !tilt::service::available() ? "no sensor" : ::reader::is_landscape(g_s.orientation()) ? "portrait" : g_tilt_on ? "on" : "off";
      break;
    case kClose: r->label = "Back to library"; break;
    default: break;
  }
}

void chapter_row(int i, sysui::Row* r, char* buf, size_t cap) {
  ::reader::TocRow t;
  if (!g_s.toc((uint16_t)i, &t)) return;
  snprintf(buf, cap, "%s%s", t.depth ? "  " : "", t.title);
  r->label = buf;
}

void mark_row(int i, sysui::Row* r, char* buf, size_t cap) {
  snprintf(buf, cap, "%u%% through the book", (unsigned)g_st.marks[i].pct);
  r->label = g_st.marks[i].label;
  r->sub = buf;
}

void result_row(int i, sysui::Row* r, char* buf, size_t cap) {
  const ::reader::search::Hit* h = g_search.hit(i);
  if (!h) return;
  snprintf(buf, cap, "%s", h->snippet);
  r->label = g_s.chapter_title(h->spine);
  r->sub = buf;
}

void draw_results() {
  const int n = g_search.count();
  const char* const hints[4] = {"edit", n ? "jump" : "", "up", "down"};
  char st[48];
  if (n > 0) {
    if (g_search_stopped) snprintf(st, sizeof st, "Search stopped, %d found", n);
    else if (g_search.capped()) snprintf(st, sizeof st, "First %d matches", n);
    else snprintf(st, sizeof st, "%d of %d matches", g_sel + 1, n);
    char head[64];
    snprintf(head, sizeof head, "Search: %.40s", g_query);
    draw_list(head, n, result_row, true, st, hints);
    return;
  }
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  char l1[64];
  snprintf(l1, sizeof l1, "Nothing found for \"%.40s\"", g_query);
  sysui::draw_note(p, ui::chrome::Painter::content_rect(), nullptr, "No matches",
                   g_search_stopped ? "Search stopped" : g_search.err() != Err::Ok ? "The search stopped early." : l1);
  sysui::top_bar(p, g_s.title());
  sysui::hint_bar(p, hints[0], "", "", "");
}

void draw_search_kb() {
  ui::Canvas c(hal::display::fb());
  kbd().draw(c, ui::chrome::TOP_H, false);
  ui::chrome::Painter p(hal::display::fb());
  sysui::top_bar(p, g_s.title());
  sysui::hint_bar(p, "cancel", "type", "", "");
  if (g_note[0]) p.text(ui::layout::MARGIN, ui::layout::TOP_H + ui::layout::PROMPT_MSG_TOP + 64, g_note, ui::chrome::Font::SmallBold);
}

void draw_menu() {
  const char* const hints[4] = {"book", "select", "up", "down"};
  draw_list("Menu", g_nacts, menu_row, false, g_note, hints);
}

void draw_chapters() {
  const char* const hints[4] = {"menu", "jump", "up", "down"};
  draw_list("Chapters", (int)g_s.toc_count(), chapter_row, false, nullptr, hints);
}

void draw_marks() {
  const char* const hints[4] = {"menu", g_st.n ? "jump" : "", "up", "down"};
  if (g_st.n > 0) {
    draw_list("Bookmarks", g_st.n, mark_row, true, "hold Ok to delete", hints);
    return;
  }
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::draw_note(p, ui::chrome::Painter::content_rect(), nullptr, "No bookmarks yet", "Add one from the menu.");
  sysui::top_bar(p, g_s.title());
  sysui::hint_bar(p, hints[0], hints[1], hints[2], hints[3]);
}

void draw_error() {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Reader");
  char path[96];  // one line: a long path (no spaces to wrap at) is cut with "..."
  p.fit(g_path, ui::chrome::Font::Small, ui::layout::CONTENT_W, path, sizeof path);
  sysui::draw_note(p, ui::chrome::Painter::content_rect(), nullptr, g_err[0] ? g_err : "Cannot open book", path);
  sysui::hint_bar(p, "library", "", "", "");
}

// ---------------------------------------------------------------------------------------------- screen

void release_all() {
  tilt::service::release(tilt::service::Holder::Reader);
  rn::close();
  g_selector.end();
  g_search.release();
  g_search_stopped = g_swallow_back = false;
  g_s.close();
  g_pages = 0;
}

// ---------------------------------------------------------------------------------------------- menu entries
// Reader+ features that live in the reader menu (between Bookmarks and Text size). Registered once; duplicates refused.
const char* lookup_trail() { return ::reader::is_landscape(g_s.orientation()) ? "portrait" : "hold Ok = highlight"; }
char g_notes_trail[12];
const char* notes_trail() {
  snprintf(g_notes_trail, sizeof g_notes_trail, "%d", rn::count());
  return g_notes_trail;
}
void notes_activate() { apps::notes::show_list(); }
void lookup_activate() {
  // ponytail: the selector replays the portrait page, so a lookup is portrait only, upgrade path: orientation-aware boxes.
  if (::reader::is_landscape(g_s.orientation())) return;
  freeink::book::Page pg;
  if (g_s.page(g_pp, &pg) != Err::Ok) return;
  if (!g_selector.begin(pg, g_s.fonts(), g_pp.spine)) return;
  g_mode = Mode::Select;
  shell::mark_dirty();
}
void stats_activate() { shell::push(&apps::shell::stats_screen); }
const char* landscape_trail() { return ::reader::is_landscape(g_s.orientation()) ? "on" : "off"; }
void landscape_activate() {
  const ::reader::Orient o = ::reader::is_landscape(g_s.orientation()) ? ::reader::Orient::Portrait
                                                                       : ::reader::Orient::Landscape;
  g_s.set_orientation(o);
  sys::settings::set_str("reader.orientation", o == ::reader::Orient::Portrait ? "portrait" : "landscape");
  sys::settings::save();
  relocate();  // same {spine, char} under the new geometry
  shell::mark_dirty();
}
}  // namespace

void register_builtin_entries() {
  add_menu_entry({"Look up a word", lookup_trail, lookup_activate});
  add_menu_entry({"Highlights & notes", notes_trail, notes_activate});
  add_menu_entry({"Reading stats", nullptr, stats_activate});
  add_menu_entry({"Landscape", landscape_trail, landscape_activate});
}

namespace {

void enter() {
  release_all();
  g_st = State();
  g_note[0] = g_err[0] = 0;
  g_query[0] = 0;
  g_sel = g_scroll = 0;
  g_mode = Mode::Error;
  shell::policy().set_config(shell::display_config());  // settings changed since boot apply now
  g_cover_up = false;
  g_s.set_build_hook(working_frame, nullptr);
  const Err e = g_s.open(g_path);
  if (e != Err::Ok) {
    set_error(::reader::err_text(e));
    return;
  }
  g_tilt_on = sys::settings::get_bool("reader.tilt");
  rn::open(g_s.id8(), g_s.title());  // overlay hook is only active while a store is open
  load_state();
  sys::readstats::set_tz(shell::load_tz());
  sys::readstats::set_title(g_s.id8(), g_s.title());
  g_cur = g_st.pos;
  if (g_cur.spine >= g_s.spine_count()) g_cur = Position();
  {
    uint16_t js = 0;
    uint32_t jc = 0;
    if (apps::notes::take_jump(&js, &jc) && js < g_s.spine_count()) {
      g_cur = Position();
      g_cur.spine = js;
      g_cur.ch = jc;
    }
  }
  // First open of a book: its cover is shown while the first chapter paginates.
  if (!g_st.have) draw_cover();
  g_mode = Mode::Page;
  const bool located = relocate();
  g_cover_up = false;
  tilt_sync();
  if (!located) return;
  save_state();
  shell::mark_dirty();
}

void tick() {
  tilt_sync();
  if (g_mode != Mode::Page) return;
  const tilt::Gesture g = tilt::service::take_gesture();
  if (g == tilt::Gesture::Next) turn(true);
  else if (g == tilt::Gesture::Prev) turn(false);
  tilt_sync();  // a turn can end in the error screen
}

void leave() {
  g_selector.end();
  sys::readstats::on_leave(hal::clock::now());
  if (g_s.is_open()) save_state();
  release_all();
  g_mode = Mode::Error;
}

void key_inner(input::Key k, bool held);
void key(input::Key k, bool held) {
  key_inner(k, held);
  tilt_sync();
}
void key_inner(input::Key k, bool held) {
  switch (g_mode) {
    case Mode::Page:
      if (held) return;
      if (k == input::Key::Next || k == input::Key::Right) turn(true);
      else if (k == input::Key::Prev || k == input::Key::Left) turn(false);
      else if (k == input::Key::Ok) open_menu();
      else if (k == input::Key::Back) shell::pop();
      return;
    case Mode::Select: {
      if (held && k != input::Key::Ok) return;
      const ::reader::select::Event ev = g_selector.key(k, held);
      if (ev == ::reader::select::Event::RangeDone) {
        const ::reader::select::Range range = g_selector.range();
        g_selector.end();
        g_mode = Mode::Page;
        shell::mark_dirty();
        apps::notes::choose(range);
        return;
      }
      if (ev == ::reader::select::Event::Selected) {
        char w[::reader::select::WORD_TEXT_MAX + 1];
        snprintf(w, sizeof w, "%s", g_selector.current_word());
        g_selector.end();
        g_mode = Mode::Page;
        shell::mark_dirty();
        apps::dictionary::lookup(w);
        return;
      }
      if (ev == ::reader::select::Event::None && k == input::Key::Back) {
        g_selector.end();
        g_mode = Mode::Page;
      }
      shell::mark_dirty();
      return;
    }
    case Mode::Menu:
      if (held) return;
      if (k == input::Key::Back) g_mode = Mode::Page, g_scroll = 0, shell::mark_dirty();
      else if (k == input::Key::Ok) activate_menu();
      else if (is_up_down(k)) move(g_nacts, k);
      return;
    case Mode::Chapters:
      if (held) return;
      if (k == input::Key::Back) {
        open_menu();
      } else if (k == input::Key::Ok) {
        Position p;
        if (g_s.toc_position((uint16_t)g_sel, &p) == Err::Ok) goto_position(p);
      } else if (is_up_down(k)) {
        move((int)g_s.toc_count(), k);
      }
      return;
    case Mode::Marks:
      if (k == input::Key::Back && !held) {
        open_menu();
      } else if (k == input::Key::Ok && g_sel < g_st.n) {
        if (held) {
          delete_mark(g_sel);
          shell::mark_dirty();
        } else {
          goto_position(Position{g_st.marks[g_sel].spine, g_st.marks[g_sel].ch});
        }
      } else if (!held && is_up_down(k)) {
        move(g_st.n, k);
      }
      return;
    case Mode::Search: {
      const ui::Keyboard::Result r = kbd().key(k, held);
      if (r == ui::Keyboard::Result::Cancel) {
        open_menu();
        return;
      }
      if (r == ui::Keyboard::Result::Submit) {
        if (!kbd().text()[0]) {
          snprintf(g_note, sizeof g_note, "Type a phrase first");
          shell::mark_dirty();
        } else {
          run_search();
        }
        return;
      }
      if (r == ui::Keyboard::Result::Changed) g_note[0] = 0;
      shell::mark_dirty();
      return;
    }
    case Mode::Results:
      if (g_swallow_back) {
        g_swallow_back = false;
        if (k == input::Key::Back) return;
      }
      if (held) return;
      if (k == input::Key::Back) {
        open_search_kb();
      } else if (k == input::Key::Ok) {
        const ::reader::search::Hit* h = g_search.hit(g_sel);
        if (h) goto_position(Position{h->spine, h->ch});
      } else if (is_up_down(k)) {
        move(g_search.count(), k);
      }
      return;
    case Mode::Error:
      if (k == input::Key::Back && !held) shell::pop();
      return;
  }
}

void draw() {
  if (g_mode == Mode::Page || g_mode == Mode::Select) {
    draw_page();
    if (g_mode == Mode::Page || g_mode == Mode::Select) return;  // draw_page may have switched to the error screen
  }
  switch (g_mode) {
    case Mode::Menu: draw_menu(); break;
    case Mode::Chapters: draw_chapters(); break;
    case Mode::Marks: draw_marks(); break;
    case Mode::Search: draw_search_kb(); break;
    case Mode::Results: draw_results(); break;
    default: draw_error(); break;
  }
}

}  // namespace

void fill_top_bar(ui::chrome::TopBar* tb) {
  const hal::power::Batt b = hal::power::battery();
  tb->battery_pct = b.ok ? (int)b.pct : -1;
  tb->charging = b.ok && b.charging;
  tb->wifi_bars = sys::radio::wifi_bars();
  const int64_t t = timeutil::local_time(shell::load_tz(), hal::clock::now());
  const timeutil::Civil c = timeutil::civil_from_unix(t);
  tb->hour = c.hour;
  tb->minute = c.minute;
  tb->clock_24h = sys::settings::get_bool("clock.24h");
  tb->show_clock = hal::clock::rtc_ok();
}

const ui::Screen reader_screen = {enter, key, tick, draw, leave};

int32_t resume_arg() {
  if (!g_s.is_open()) return 0;
  return (int32_t)(uint32_t)strtoul(g_s.id8(), nullptr, 16);
}

bool resume_open(int32_t arg) {
  char id[9];
  snprintf(id, sizeof id, "%08lx", (unsigned long)(uint32_t)arg);
  char sp[64];
  snprintf(sp, sizeof sp, "/data/books/%s/state.json", id);
  std::string raw;
  if (!sys::fsutil::path_ok(sp) || !sys::fsutil::read_file(sp, raw, budget::STATE_JSON_MAX)) return false;
  // The first "path" key is the one save_state() wrote ahead of the title (whose quotes are escaped).
  const size_t k = raw.find("\"path\":\"");
  if (k == std::string::npos) return false;
  std::string path;
  for (size_t i = k + 8; i < raw.size() && raw[i] != '"'; i++) {
    if (raw[i] == '\\' && i + 1 < raw.size()) i++;
    path += raw[i];
  }
  if (!sys::fsutil::path_ok(path.c_str())) return false;
  return open(path.c_str());
}

bool open(const char* path) {
  if (!path || !*path || strlen(path) >= sizeof g_path) return false;
  strcpy(g_path, path);
  if (!shell::stack().push(&reader_screen)) return false;
  shell::mark_dirty();
  return true;
}

bool add_menu_entry(const MenuEntry& e) {
  if (!e.label || !e.activate || g_nentries >= MAX_MENU_ENTRIES) return false;
  for (int i = 0; i < g_nentries; i++)
    if (!strcmp(g_entries[i].label, e.label)) return false;
  g_entries[g_nentries++] = e;
  return true;
}
void clear_menu_entries() { g_nentries = 0; }
void set_search_progress_hook(void (*fn)(int, int)) { g_progress_hook = fn; }

void reset() {
  release_all();
  g_st = State();
  g_path[0] = g_err[0] = g_note[0] = g_query[0] = 0;
  g_mode = Mode::Error;
  g_cur = Position();
  g_pp = PagePos();
  g_sel = g_scroll = 0;
}
Mode mode() { return g_mode; }
Session& session() { return g_s; }
PagePos page_at() { return g_pp; }
int mark_count() { return g_st.n; }

}  // namespace book_reader
}  // namespace apps
