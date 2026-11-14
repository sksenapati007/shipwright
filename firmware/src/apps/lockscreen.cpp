#include "apps/lockscreen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <string>

#include <epub/ImageProbe.h>

#include "apps/settings.h"
#include "budget.h"
#include "gfx/icons.h"
#include "gfx/sbm.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "net/feeds.h"
#include "net/openmeteo.h"
#include "reader/pager.h"
#include "reader/session.h"
#include "sys/focuslog.h"
#include "sys/fsutil.h"
#include "sys/quietwake.h"
#include "sys/reminders.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "ui/chrome.h"
#include "ui/layout.h"

namespace apps {
namespace lockscreen {
namespace {

namespace L = ui::layout;
namespace Q = sys::quietwake;
using ui::chrome::Font;
using ui::chrome::Painter;

// ponytail: the lock page geometry lives here (ui/layout.h is not this task's); upgrade path: move into ui/layout.h.
constexpr int kTitleY = 30;          // top of the page title
constexpr int kAfterRule = 14;       // rule to the first block
constexpr int kItemGap = 16;         // between list items
constexpr int kFooterRuleGap = 14;   // footer rule above the footer text
constexpr int kBottomPad = 22;       // last content to the footer rule
constexpr int kCoverW = 300, kCoverH = 400, kCoverTop = 40;  // book cover box
constexpr int kBarH = 22;            // progress bar
constexpr const char* kDot = " \xC2\xB7 ";  // U+00B7 MIDDLE DOT

int footer_y(Painter& p) { return L::SCREEN_H - L::SLEEP_BOTTOM - p.line_h(Font::Small); }
int content_bottom(Painter& p) { return footer_y(p) - kFooterRuleGap - kBottomPad; }

// Page title and a rule; returns the y of the first block.
int header(Painter& p, const char* title) {
  char t[64];
  p.fit(title, Font::LargeBold, L::CONTENT_W, t, sizeof t);
  p.text(L::MARGIN, kTitleY, t, Font::LargeBold);
  const int y = kTitleY + p.line_h(Font::LargeBold) + 8;
  p.target().hline(L::MARGIN, y, L::CONTENT_W, 2);
  return y + kAfterRule;
}

// Word-wrapped text of at most `max_lines` lines in [x, x + w) (the last line is cut with "..."); returns the y below it.
int wrap(Painter& p, int x, int y, int w, const char* text, Font f, int max_lines) {
  const int step = p.line_h(f) + 2;
  const char* r = text;
  for (int ln = 0; ln < max_lines; ln++) {
    while (*r == ' ') r++;
    if (!*r) break;
    const char* start = r;
    char line[200] = "";
    size_t ll = 0;
    const char* q = r;
    for (;;) {
      const char* e = strchr(q, ' ');
      const size_t wl = e ? (size_t)(e - q) : strlen(q);
      char cand[200];
      const int n = snprintf(cand, sizeof cand, "%.*s", (int)((size_t)(q - r) + wl), r);
      if (n <= 0 || (size_t)n >= sizeof cand) break;
      if (ll && p.text_width(cand, f) > w) break;
      memcpy(line, cand, (size_t)n + 1);
      ll = (size_t)n;
      q += wl;
      if (!e) break;
      while (*q == ' ') q++;
    }
    r = start + ll;
    char out[200];
    if (*r && ln == max_lines - 1) p.fit(start, f, w, out, sizeof out);  // more text than lines: cut with "..."
    else if (p.text_width(line, f) > w) p.fit(line, f, w, out, sizeof out);  // one word wider than the column
    else snprintf(out, sizeof out, "%s", line);
    p.text(x, y, out, f);
    y += step;
  }
  return y;
}

// One list item: bold primary text (up to two lines) and a small second line. Returns the next y.
int item(Painter& p, int y, const char* primary, const char* secondary) {
  y = wrap(p, L::MARGIN, y, L::CONTENT_W, primary, Font::BodyBold, 2);
  if (secondary && secondary[0]) {
    char s[120];
    p.fit(secondary, Font::Small, L::CONTENT_W, s, sizeof s);
    p.text(L::MARGIN, y, s, Font::Small);
    y += p.line_h(Font::Small) + 2;
  }
  return y + kItemGap;
}

void more_line(Painter& p, int y, int n) {
  char s[40];
  snprintf(s, sizeof s, "+%d more", n);
  p.text(L::MARGIN, y, s, Font::SmallBold);
}

// Centred message for a page with nothing to show.
void empty_page(Painter& p, int y, const char* l1, const char* l2) {
  y = wrap(p, L::MARGIN, y + 40, L::CONTENT_W, l1, Font::BodyBold, 3);
  if (l2) wrap(p, L::MARGIN, y + 6, L::CONTENT_W, l2, Font::Body, 4);
}

const char* const kDays[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* const kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// "Today 6:12 PM", "Tomorrow 8:00 AM", "Sat 15 Nov 9:30 AM".
void when_text(int64_t due, int64_t now, char* out, size_t cap) {
  const timeutil::Tz tz = shell::load_tz();
  const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(tz, due));
  char hm[16];
  ui::chrome::format_clock(hm, sizeof hm, c.hour, c.minute, sys::settings::get_bool("clock.24h"));
  if (now <= 0) {
    snprintf(out, cap, "%s %d %s %s", kDays[c.weekday % 7], c.day, kMonths[(c.month + 11) % 12], hm);
    return;
  }
  const timeutil::Civil t = timeutil::civil_from_unix(timeutil::local_time(tz, now));
  const timeutil::Civil tm = timeutil::civil_from_unix(timeutil::local_time(tz, now + 86400));
  if (c.year == t.year && c.month == t.month && c.day == t.day) snprintf(out, cap, "Today %s", hm);
  else if (c.year == tm.year && c.month == tm.month && c.day == tm.day) snprintf(out, cap, "Tomorrow %s", hm);
  else snprintf(out, cap, "%s %d %s %s", kDays[c.weekday % 7], c.day, kMonths[(c.month + 11) % 12], hm);
}

// ---------------------------------------------------------------- pages. Each returns the data's own timestamp
// (0 = none yet; `now` for pages with no network).

int64_t page_todo(Painter& p, int64_t now) {
  int y = header(p, "To do");
  sys::focuslog::todo_load();
  int open = 0;
  for (int i = 0; i < sys::focuslog::todo_count(); i++) {
    const sys::focuslog::Task* t = sys::focuslog::todo_at(i);
    if (t && !t->done) open++;
  }
  int total_min = 0;
  if (now > 0) {
    sys::focuslog::Total rows[1];
    sys::focuslog::summarize(sys::focuslog::Range::Today, now, shell::load_tz(), rows, 1, &total_min);
  }
  char sub[64];
  if (total_min > 0) snprintf(sub, sizeof sub, "Focus today: %d min", total_min);
  else snprintf(sub, sizeof sub, "Focus today: none yet");
  p.text(L::MARGIN, y, sub, Font::SmallBold);
  y += p.line_h(Font::SmallBold) + kItemGap;
  if (!open) {
    empty_page(p, y, "Nothing to do", "Add tasks in the Focus app.");
    return now;
  }
  const int bottom = content_bottom(p);
  const int box = 22;
  int shown = 0;
  for (int i = 0; i < sys::focuslog::todo_count(); i++) {
    const sys::focuslog::Task* t = sys::focuslog::todo_at(i);
    if (!t || t->done) continue;
    const int h = p.line_h(Font::Body) + kItemGap;
    if (y + h > bottom - (open - shown > 1 ? p.line_h(Font::SmallBold) : 0)) break;
    p.target().frame(L::MARGIN, y + (p.line_h(Font::Body) - box) / 2, box, box, 2);
    char s[64];
    p.fit(t->title, Font::Body, L::CONTENT_W - box - 14, s, sizeof s);
    p.text(L::MARGIN + box + 14, y, s, Font::Body);
    y += h;
    shown++;
  }
  if (shown < open) more_line(p, y, open - shown);
  return now;
}

int64_t page_reminders(Painter& p, int64_t now) {
  int y = header(p, "Reminders");
  sys::reminders::ensure_loaded();
  const int bottom = content_bottom(p);
  int up = 0, shown = 0;
  for (int i = 0; i < sys::reminders::count(); i++) {
    const sys::reminders::Item* it = sys::reminders::at(i);
    if (!it || it->done) continue;
    if (now > 0 && sys::reminders::effective_due(*it) < now - 3600) continue;  // long overdue ones are not "upcoming"
    up++;
  }
  if (!up) {
    empty_page(p, y, "No reminders coming up", "Add one in the Reminders app.");
    return now;
  }
  for (int i = 0; i < sys::reminders::count(); i++) {
    const sys::reminders::Item* it = sys::reminders::at(i);
    if (!it || it->done) continue;
    const int64_t due = sys::reminders::effective_due(*it);
    if (now > 0 && due < now - 3600) continue;
    if (y + 2 * p.line_h(Font::BodyBold) + p.line_h(Font::Small) + kItemGap > bottom - (up - shown > 1 ? 30 : 0)) break;
    char w[48];
    when_text(due, now, w, sizeof w);
    y = item(p, y, it->title, w);
    shown++;
  }
  if (shown < up) more_line(p, y, up - shown);
  return now;
}

int64_t page_github(Painter& p, int64_t now) {
  int y = header(p, "GitHub issues");
  Q::GhItem items[Q::kGhMax];
  int n = 0;
  int64_t fetched = 0;
  if (!Q::github_load(items, Q::kGhMax, &n, &fetched)) {
    empty_page(p, y, "Not updated yet", "Link GitHub in Settings > Connections. The first update comes with the next wake.");
    return 0;
  }
  if (!n) {
    empty_page(p, y, "No open issues assigned to you", nullptr);
    return fetched;
  }
  const int bottom = content_bottom(p);
  int shown = 0;
  for (int i = 0; i < n; i++) {
    if (y + 2 * p.line_h(Font::BodyBold) + p.line_h(Font::Small) + kItemGap > bottom - (n - shown > 1 ? 30 : 0)) break;
    y = item(p, y, items[i].title, items[i].meta);
    shown++;
  }
  if (shown < n) more_line(p, y, n - shown);
  (void)now;
  return fetched;
}

int64_t page_weather(Painter& p, int64_t now) {
  net::openmeteo::Weather w;
  if (!net::openmeteo::load_weather(w)) {
    const int y = header(p, "Weather");
    empty_page(p, y, "Not updated yet", "Pick a place in the Weather app. The first update comes with the next wake.");
    return 0;
  }
  char u[8];
  sys::settings::get_str("weather.units", u, sizeof u);
  w = net::openmeteo::convert(w, !strcmp(u, "us"));
  int y = header(p, w.place.name[0] ? w.place.name : "Weather");
  gfx::draw_icon(p.target(), L::MARGIN, y + 6, net::openmeteo::wmo_icon(w.now_code), 2);
  char t[24];
  snprintf(t, sizeof t, "%d\xC2\xB0%s", (int)(w.t + (w.t < 0 ? -0.5 : 0.5)), w.us ? "F" : "C");
  p.text(L::MARGIN + 48 + 20, y, t, Font::LargeBold);
  p.text(L::MARGIN + 48 + 20, y + p.line_h(Font::LargeBold), net::openmeteo::wmo_label(w.now_code), Font::Body);
  y += 48 + 28;
  p.target().hline(L::MARGIN, y, L::CONTENT_W, 1);
  y += 12;
  const int bottom = content_bottom(p);
  const int row_h = 52;
  for (int i = 0; i < w.n && i < 5; i++) {
    if (y + row_h > bottom) break;
    const net::openmeteo::Day& d = w.days[i];
    int yy = 0, mm = 0, dd = 0;
    char lab[24] = "";
    if (sscanf(d.d, "%d-%d-%d", &yy, &mm, &dd) == 3) {
      // weekday of a calendar date (Sakamoto)
      static const int tt[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
      int ay = yy - (mm < 3);
      const int wd = (ay + ay / 4 - ay / 100 + ay / 400 + tt[(mm + 11) % 12] + dd) % 7;
      snprintf(lab, sizeof lab, "%s %d", i == 0 ? "Today" : kDays[wd], dd);
    }
    p.text(L::MARGIN, y + 4, lab, Font::BodyBold);
    gfx::draw_icon(p.target(), L::MARGIN + 150, y + 2, net::openmeteo::wmo_icon(d.code), 1);
    char hl[24];
    snprintf(hl, sizeof hl, "%d / %d\xC2\xB0", d.hi, d.lo);
    p.text_right(L::SCREEN_W - L::MARGIN, y + 4, hl, Font::Body);
    char lbl[32];
    p.fit(net::openmeteo::wmo_label(d.code), Font::Small, 150, lbl, sizeof lbl);
    p.text(L::MARGIN + 150 + 32, y + 8, lbl, Font::Small);
    y += row_h;
  }
  (void)now;
  return w.fetched;
}

int64_t page_news(Painter& p, int64_t now) {
  int y = header(p, "News");
  using net::feeds::Headline;
  constexpr int kCap = 8;
  void* m = hal::power::psram_alloc(sizeof(Headline) * kCap);
  Headline* h = m ? new (m) Headline[kCap] : nullptr;
  int n = 0;
  int64_t fetched = 0;
  const bool ok = h && net::feeds::load_news(h, kCap, &n, &fetched);
  if (!ok) {
    empty_page(p, y, "Not updated yet", "Add feeds in the News app. The first update comes with the next wake.");
    if (m) hal::power::psram_free_block(m);
    return 0;
  }
  if (!n) {
    empty_page(p, y, "No headlines", nullptr);
  } else {
    const int bottom = content_bottom(p);
    for (int i = 0; i < n; i++) {
      if (y + 2 * p.line_h(Font::BodyBold) + p.line_h(Font::Small) + kItemGap > bottom) break;
      char src[80], age[32];
      if (h[i].time > 0 && now > 0) {
        timeutil::format_age(now, h[i].time, age, sizeof age);
        snprintf(src, sizeof src, "%s%s%s", h[i].source, kDot, age);
      } else {
        snprintf(src, sizeof src, "%s", h[i].source);
      }
      y = item(p, y, h[i].title, src);
    }
  }
  hal::power::psram_free_block(m);
  return fetched;
}

// ---------------------------------------------------------------- current book
struct Book {
  char id[9];
  char title[96];
  char author[64];
  int pct;
  int64_t updated;
  char path[128];
};

bool json_num(const char* j, const char* key, long* out) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(j, pat);
  if (!p) return false;
  char* end;
  const long v = strtol(p + strlen(pat), &end, 10);
  if (end == p + strlen(pat)) return false;
  *out = v;
  return true;
}
bool json_str(const char* j, const char* key, char* out, size_t cap) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(j, pat);
  if (!p) return false;
  p += strlen(pat);
  if (*p != '"') return false;
  size_t n = 0;
  for (p++; *p && *p != '"'; p++) {
    char c = *p;
    if (c == '\\' && p[1]) {
      p++;
      c = (*p == 'n' || *p == 't') ? ' ' : *p;
    }
    if (n + 1 < cap) out[n++] = c;
  }
  out[n] = 0;
  return true;
}

struct Scan {
  Book best;
  bool have = false;
};
bool scan_cb(void* ctx, const hal::fs::Ent& e) {
  Scan* s = static_cast<Scan*>(ctx);
  if (!e.dir || strlen(e.name) != 8) return true;
  char sp[64];
  snprintf(sp, sizeof sp, "/data/books/%s/state.json", e.name);
  std::string j;
  if (!sys::fsutil::read_file(sp, j, budget::STATE_JSON_MAX)) return true;
  const size_t mk = j.find("\"marks\"");
  if (mk != std::string::npos) j.resize(mk);
  long up = 0, pct = 0;
  if (!json_num(j.c_str(), "updated", &up) || up <= 0) return true;
  if (s->have && up <= s->best.updated) return true;
  Book& b = s->best;
  memset(&b, 0, sizeof b);
  snprintf(b.id, sizeof b.id, "%s", e.name);
  b.updated = up;
  if (json_num(j.c_str(), "pct", &pct)) b.pct = pct < 0 ? 0 : pct > 100 ? 100 : (int)pct;
  json_str(j.c_str(), "title", b.title, sizeof b.title);
  json_str(j.c_str(), "author", b.author, sizeof b.author);
  json_str(j.c_str(), "path", b.path, sizeof b.path);
  s->have = true;
  return true;
}
// The most recently read book (state.json "updated"); false when none was opened yet.
bool latest_book(Book* out) {
  if (!hal::fs::mounted()) return false;
  static_assert(sizeof(Book) < 400, "stack only");
  Scan s;
  hal::fs::list("/data/books", scan_cb, &s);
  if (!s.have) return false;
  *out = s.best;
  return true;
}

void cover_path(const char* id, char* out, size_t cap) { snprintf(out, cap, "/cache/lock_cover_%s.sbm", id); }

bool drop_other_covers_cb(void* ctx, const hal::fs::Ent& e) {
  const char* keep = static_cast<const char*>(ctx);
  if (e.dir || strncmp(e.name, "lock_cover_", 11) != 0 || strcmp(e.name, keep) == 0) return true;
  char path[96];
  snprintf(path, sizeof path, "/cache/%s", e.name);
  hal::fs::remove(path);
  return true;
}

// Renders the book's cover into the framebuffer (the same ::reader::render the reader's cover uses), crops the image to a
// thumbnail and caches it as an .sbm. False when the book has no cover or anything fails.
bool build_cover(const Book& b) {
  if (!b.path[0] || !sys::fsutil::path_ok(b.path)) return false;
  if (hal::power::psram_free() < budget::READER_BOOK_ARENA + budget::READER_SCRATCH_ARENA + budget::READER_GLYPH_CACHE +
                                     budget::READER_PAGE_INDEX_ARENA + budget::PSRAM_FREE_FLOOR)
    return false;
  void* mem = hal::power::psram_alloc(sizeof(::reader::Session));
  if (!mem) return false;
  ::reader::Session* s = new (mem) ::reader::Session();
  bool ok = false;
  uint8_t* logical = nullptr;
  uint8_t* crop = nullptr;
  do {
    if (s->open(b.path) != ::reader::Err::Ok) break;
    const char* href = s->cover_href();
    if (!href || !s->zip()) break;
    const freeink::book::ZipEntry* ze = s->zip()->find(href);
    if (!ze) break;
    freeink::book::ImageInfo info;
    const size_t mark = s->scratch().mark();
    const freeink::book::BookStatus st = freeink::book::probeImage(s->source(), *ze, s->scratch(), &info);
    s->scratch().release(mark);
    if (st != freeink::book::BookStatus::Ok || info.width == 0 || info.height == 0) break;
    int w = kCoverW, h = (int)((long)info.height * w / info.width);
    if (h > kCoverH) {
      h = kCoverH;
      w = (int)((long)info.width * h / info.height);
    }
    if (w < 8 || h < 8) break;
    const int x = L::center_x(w), y = kCoverTop;
    freeink::book::PageImage pi{href, (int16_t)x, (int16_t)y, (uint16_t)w, (uint16_t)h};
    freeink::book::Page page{};
    page.images = &pi;
    page.imageCount = 1;
    ::reader::Source src{&s->source(), s->zip(), &s->scratch()};
    ::reader::render(hal::display::fb(), page, s->fonts(), src, nullptr, ::reader::Orient::Portrait);
    logical = static_cast<uint8_t*>(hal::power::psram_alloc(gfx::LOGICAL_STRIDE * gfx::H));
    const size_t sbm_n = gfx::sbm_size(w, h);
    crop = static_cast<uint8_t*>(hal::power::psram_alloc(sbm_n + (size_t)((w + 7) / 8) * h));
    if (!logical || !crop) break;
    gfx::to_logical(hal::display::fb(), logical);
    uint8_t* rows = crop + sbm_n;
    const int stride = (w + 7) / 8;
    memset(rows, 0, (size_t)stride * h);
    for (int yy = 0; yy < h; yy++)
      for (int xx = 0; xx < w; xx++) {
        const int sx = x + xx, sy = y + yy;
        if (logical[sy * gfx::LOGICAL_STRIDE + sx / 8] & (0x80 >> (sx & 7))) rows[yy * stride + xx / 8] |= (uint8_t)(0x80 >> (xx & 7));
      }
    const size_t n = gfx::sbm_encode(rows, w, h, crop, sbm_n);
    if (!n) break;
    char path[64];
    cover_path(b.id, path, sizeof path);
    ok = sys::fsutil::write_atomic(path, crop, n);
  } while (false);
  if (logical) hal::power::psram_free_block(logical);
  if (crop) hal::power::psram_free_block(crop);
  s->~Session();
  hal::power::psram_free_block(mem);
  return ok;
}

int64_t page_book(Painter& p, int64_t now) {
  Book b;
  if (!latest_book(&b)) {
    const int y = header(p, "Reading");
    empty_page(p, y, "No book yet", "Open one from the Library.");
    return now;
  }
  int y = kCoverTop;
  char cp[64];
  cover_path(b.id, cp, sizeof cp);
  std::string sbm;
  gfx::Sbm cover;
  if (hal::fs::mounted() && sys::fsutil::read_file(cp, sbm, 1u << 18) &&
      gfx::sbm_parse(reinterpret_cast<const uint8_t*>(sbm.data()), sbm.size(), &cover)) {
    const int x = L::center_x(cover.w);
    gfx::sbm_draw(p.target(), x, y, cover);
    p.target().frame(x - 2, y - 2, cover.w + 4, cover.h + 4, 2);
    y += cover.h + 36;
  } else {
    y = 120;
  }
  const int axis = L::SCREEN_W / 2;
  const int w = L::CONTENT_W - 40;
  const char* title = b.title[0] ? b.title : "Untitled";
  // centred wrapped title, up to two lines
  {
    const int step = p.line_h(Font::LargeBold) + 2;
    char l1[200];
    const char* r = title;
    for (int ln = 0; ln < 2 && *r; ln++) {
      char line[200] = "";
      size_t ll = 0;
      const char* q = r;
      for (;;) {
        const char* e = strchr(q, ' ');
        const size_t wl = e ? (size_t)(e - q) : strlen(q);
        char cand[200];
        const int n = snprintf(cand, sizeof cand, "%.*s", (int)((size_t)(q - r) + wl), r);
        if (n <= 0 || (size_t)n >= sizeof cand) break;
        if (ll && p.text_width(cand, Font::LargeBold) > w) break;
        memcpy(line, cand, (size_t)n + 1);
        ll = (size_t)n;
        q += wl;
        if (!e) break;
        while (*q == ' ') q++;
      }
      const char* start = r;
      r += ll;
      while (*r == ' ') r++;
      if ((*r && ln == 1) || p.text_width(line, Font::LargeBold) > w) p.fit(start, Font::LargeBold, w, l1, sizeof l1);
      else snprintf(l1, sizeof l1, "%s", line);
      p.text_centered(axis, y, l1, Font::LargeBold);
      y += step;
    }
  }
  if (b.author[0]) {
    char a[96];
    p.fit(b.author, Font::Body, w, a, sizeof a);
    p.text_centered(axis, y + 4, a, Font::Body);
    y += p.line_h(Font::Body) + 10;
  }
  y += 18;
  const int bx = L::MARGIN + 20, bw = L::CONTENT_W - 40;
  p.target().frame(bx, y, bw, kBarH, 2);
  p.target().fill(bx + 3, y + 3, (bw - 6) * b.pct / 100, kBarH - 6, gfx::Ink::Black);
  char pc[16];
  snprintf(pc, sizeof pc, "%d%% read", b.pct);
  p.text_centered(axis, y + kBarH + 8, pc, Font::Small);
  return now;
}

}  // namespace

bool custom() { return Q::mode() != Q::Mode::Ship; }

void prepare_for_sleep() {
  if (Q::mode() != Q::Mode::Book || !hal::fs::mounted()) return;
  Book b;
  if (!latest_book(&b)) return;
  char path[64];
  cover_path(b.id, path, sizeof path);
  char keep[48];
  snprintf(keep, sizeof keep, "lock_cover_%s.sbm", b.id);
  hal::fs::list("/cache", drop_other_covers_cb, keep);  // one cover on the card at a time
  if (hal::fs::exists(path)) return;
  build_cover(b);
}

void footer_text(int64_t now, int64_t updated, bool offline, char* out, size_t cap) {
  char age[40];
  if (updated <= 0) snprintf(age, sizeof age, "not updated yet");
  else {
    char a[32];
    timeutil::format_age(now, updated, a, sizeof a);
    snprintf(age, sizeof age, "updated %s", a);
  }
  const hal::power::Batt b = hal::power::battery();
  if (offline) snprintf(out, cap, "%s%soffline", age, kDot);
  else if (b.ok) snprintf(out, cap, "%s%s%u%%", age, kDot, b.pct);
  else snprintf(out, cap, "%s", age);
}

void draw(const View& v, int64_t now) {
  Painter p(hal::display::fb());
  p.target().clear();
  int64_t updated = now;
  switch (Q::mode()) {
    case Q::Mode::Todo: updated = page_todo(p, now); break;
    case Q::Mode::Reminders: updated = page_reminders(p, now); break;
    case Q::Mode::GitHub: updated = page_github(p, now); break;
    case Q::Mode::Weather: updated = page_weather(p, now); break;
    case Q::Mode::News: updated = page_news(p, now); break;
    case Q::Mode::Book: updated = page_book(p, now); break;
    case Q::Mode::Ship: break;
  }
  char f[96];
  footer_text(now, updated, v.offline, f, sizeof f);
  const int fy = footer_y(p);
  p.target().hline(L::MARGIN, fy - kFooterRuleGap, L::CONTENT_W, 1);
  char fit[96];
  p.fit(f, Font::Small, L::CONTENT_W, fit, sizeof fit);
  p.text_centered(L::SCREEN_W / 2, fy, fit, Font::Small);
}

}  // namespace lockscreen
}  // namespace apps
