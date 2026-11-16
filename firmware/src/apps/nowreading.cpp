#include "apps/nowreading.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

#include "apps/settings.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "budget.h"
#include "gfx/icons.h"
#include "gfx/sbm.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "reader/cover.h"
#include "sys/fsutil.h"
#include "sys/readstats.h"
#include "sys/timeutil.h"
#include "ui/layout.h"

namespace apps {
namespace nowreading {
namespace {

namespace L = ui::layout;
namespace R = sys::readstats;
using ui::chrome::Font;
using ui::chrome::Painter;

// ponytail: this screen's geometry lives here (ui/layout.h is not this task's), upgrade path: move into ui/layout.h.
constexpr int kGap = 16;             // bar to the cover, and between blocks
constexpr int kCoverW = reader::cover::kW, kCoverH = reader::cover::kH;
constexpr int kColX = L::MARGIN + kCoverW + 18;  // figure column, left edge
constexpr int kColW = L::SCREEN_W - L::MARGIN - kColX;
constexpr int kFigPitch = (kCoverH + 1) / kFigures;  // 53
constexpr int kBarH = 20;            // progress bar
constexpr int kRowH = 60;            // bottom row band (rule + icon row)
constexpr int kMonthLen = 4;
// The panel fonts have no en dash (they cover U+0020..U+017F), so "no data" is a hyphen.
const char* const kNone = "-";
const char* const kMonth[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

bool json_num(const char* j, const char* key, long* out) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(j, pat);
  if (!p) return false;
  p += strlen(pat);
  char* end;
  const long v = strtol(p, &end, 10);
  if (end == p) return false;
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
  long up = 0, v = 0;
  if (!json_num(j.c_str(), "updated", &up) || up <= 0) return true;
  if (s->have && up <= s->best.updated) return true;
  Book& b = s->best;
  b = Book();
  snprintf(b.id, sizeof b.id, "%s", e.name);
  b.updated = up;
  if (json_num(j.c_str(), "pct", &v)) b.pct = v < 0 ? 0 : v > 100 ? 100 : (int)v;
  if (json_num(j.c_str(), "spine", &v)) b.spine = v < 0 ? 0 : (int)v;
  json_str(j.c_str(), "title", b.title, sizeof b.title);
  json_str(j.c_str(), "author", b.author, sizeof b.author);
  json_str(j.c_str(), "path", b.path, sizeof b.path);
  s->have = true;
  return true;
}

void date_text(const timeutil::Tz& tz, int64_t t, char* out, size_t cap) {
  if (t <= 0) {
    snprintf(out, cap, "%s", kNone);
    return;
  }
  const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(tz, t));
  snprintf(out, cap, "%s %d", kMonth[(c.month - 1 + 12) % 12], c.day);
}

void set(Fig& f, const char* value, const char* label) {
  snprintf(f.value, sizeof f.value, "%s", value);
  snprintf(f.label, sizeof f.label, "%s", label);
}

// ---------------------------------------------------------------- drawing pieces
// 24 x 24 flame: an outer silhouette (a round belly with a tip leaning right) with a hollow inside. Drawn per pixel from
// two small shapes so there is no bitmap to maintain.
bool in_tri(float px, float py, float ax, float ay, float bx, float by, float cx, float cy) {
  const float d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by);
  const float d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy);
  const float d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay);
  const bool neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
  return !(neg && pos);
}
bool in_circle(float px, float py, float cx, float cy, float r) {
  return (px - cx) * (px - cx) + (py - cy) * (py - cy) <= r * r;
}
void draw_flame(gfx::Target& t, int x, int y) {
  for (int yy = 0; yy < 24; yy++)
    for (int xx = 0; xx < 24; xx++) {
      const float px = xx + 0.5f, py = yy + 0.5f;
      const bool outer = in_circle(px, py, 12, 15.5f, 8.2f) || in_tri(px, py, 15, 0.5f, 4.5f, 14, 19.5f, 14);
      const bool inner = in_circle(px, py, 12, 18, 3.6f) || in_tri(px, py, 12, 10.5f, 8.4f, 18, 15.6f, 18);
      if (outer && !inner) t.pixel(x + xx, y + yy, gfx::Ink::Black);
    }
}

// Word-wrapped text of at most max_lines lines in [x, x + w); the last line is cut with "...". Returns the y below it.
int wrap(Painter& p, int x, int y, int w, const char* text, Font f, int max_lines, bool centred) {
  const int step = p.line_h(f) + 2;
  const char* r = text;
  for (int ln = 0; ln < max_lines; ln++) {
    while (*r == ' ') r++;
    if (!*r) break;
    const char* start = r;
    size_t ll = 0;
    const char* q = r;
    for (;;) {
      const char* e = strchr(q, ' ');
      const size_t wl = e ? (size_t)(e - q) : strlen(q);
      const size_t n = (size_t)(q - r) + wl;
      char cand[200];
      if (n >= sizeof cand) break;
      memcpy(cand, r, n);
      cand[n] = 0;
      if (ll && p.text_width(cand, f) > w) break;
      ll = n;
      q += wl;
      if (!e) break;
      while (*q == ' ') q++;
    }
    char line[200];
    const size_t m = ll < sizeof line - 1 ? ll : sizeof line - 1;
    memcpy(line, start, m);
    line[m] = 0;
    r = start + ll;
    while (*r == ' ') r++;
    char out[200];
    // The last allowed line, or one word wider than the column, is cut to fit; the rest of the text goes with it.
    if ((*r && ln == max_lines - 1) || p.text_width(line, f) > w) {
      p.fit(start, f, w, out, sizeof out);
      r = "";
    } else {
      snprintf(out, sizeof out, "%s", line);
    }
    if (centred) p.text_centered(x + w / 2, y, out, f);
    else p.text(x, y, out, f);
    y += step;
  }
  return y;
}

void draw_cover_box(Painter& p, const Data& d, int x, int y) {
  std::string buf;
  gfx::Sbm cover;
  if (reader::cover::load(d.book.id, buf, &cover)) {
    gfx::sbm_draw(p.target(), x, y, cover);
    p.target().frame(x - 1, y - 1, cover.w + 2, cover.h + 2, 1);
    return;
  }
  // Placeholder card: frame, book icon, title and author.
  gfx::Target& t = p.target();
  t.frame(x, y, kCoverW, kCoverH, 2);
  const int inner = kCoverW - 32;
  sysui::draw_icon_ink(t, x + L::center(kCoverW, gfx::ICON_PX_2X), y + 36, "book", false, 2);
  int ty = y + 36 + gfx::ICON_PX_2X + 24;
  const char* title = d.book.title[0] ? d.book.title : "Untitled";
  ty = wrap(p, x + 16, ty, inner, title, Font::BodyBold, 5, true);
  if (d.book.author[0]) wrap(p, x + 16, ty + 10, inner, d.book.author, Font::Small, 3, true);
}

}  // namespace

const char* tod_name(int tod) {
  static const char* const n[R::kTodCount] = {"Morning", "Afternoon", "Evening", "Night"};
  return tod >= 0 && tod < R::kTodCount ? n[tod] : "";
}

void format_duration(int seconds, char* out, size_t cap) {
  const int m = (seconds + 30) / 60;
  if (m >= 60) snprintf(out, cap, "%dh %02dm", m / 60, m % 60);
  else snprintf(out, cap, "%dm", m);
}

bool latest(Book* out) {
  if (!hal::fs::mounted()) return false;
  static_assert(sizeof(Scan) < 600, "stack only");
  Scan s;
  hal::fs::list("/data/books", scan_cb, &s);
  if (!s.have) return false;
  *out = s.best;
  return true;
}

void prepare(const Book& b, bool show_working) {
  if (!hal::fs::mounted() || !b.path[0] || reader::cover::prepared(b.id)) return;
  if (show_working) {
    Painter p(hal::display::fb());
    p.target().clear();
    sysui::top_bar(p, "Now Reading");
    sysui::draw_note(p, Painter::content_rect(), nullptr, "Working...", "Preparing the cover");
    sysui::hint_bar(p, "", "", "", "");
    shell::policy().on_key();
    shell::policy().show(hal::display::Mode::Fast);
  }
  reader::cover::ensure(b.path, b.id);
}

void fill(Data* d, const Book& b, int64_t now) {
  *d = Data();
  d->book = b;
  const timeutil::Tz tz = shell::load_tz();
  R::Stats st;
  R::BookDetail bd;
  R::compute_book(now, tz, b.id, b.pct, &st, &bd);
  reader::cover::chapter_title(b.id, b.spine, d->chapter, sizeof d->chapter);
  d->streak = st.streak;
  d->tod = R::top_tod(st);
  d->finished = bd.finished || (!bd.found && b.pct >= 100);

  char v[24];
  if (bd.seconds > 0) format_duration(bd.seconds, v, sizeof v);
  else snprintf(v, sizeof v, "%s", kNone);
  set(d->fig[0], v, "Reading Time");
  if (bd.left_s >= 0) format_duration(bd.left_s, v, sizeof v);
  else snprintf(v, sizeof v, "%s", kNone);
  set(d->fig[1], v, "Time Left");
  snprintf(v, sizeof v, "%d%%", b.pct);
  set(d->fig[2], v, "Progress");
  if (bd.daily_avg_s > 0) format_duration(bd.daily_avg_s, v, sizeof v);
  else snprintf(v, sizeof v, "%s", kNone);
  set(d->fig[3], v, "Daily Avg");
  if (bd.ppm10 > 0) snprintf(v, sizeof v, "%d.%d", bd.ppm10 / 10, bd.ppm10 % 10);
  else snprintf(v, sizeof v, "%s", kNone);
  set(d->fig[4], v, "Pages/Min");
  // Days since the first session still in the log (the local day of `now` counts: one day when it started today).
  char lab[28], date[16];
  if (bd.first_read > 0 && now > 0) {
    const int64_t a = timeutil::local_time(tz, bd.first_read), z = timeutil::local_time(tz, now);
    int64_t days = (z >= 0 ? z / 86400 : -((-z + 86399) / 86400)) - (a >= 0 ? a / 86400 : -((-a + 86399) / 86400)) + 1;
    if (days < 1) days = 1;
    snprintf(v, sizeof v, "%lld %s", (long long)days, days == 1 ? "day" : "days");
    date_text(tz, bd.first_read, date, sizeof date);
    snprintf(lab, sizeof lab, "Started %s", date);
  } else {
    snprintf(v, sizeof v, "%s", kNone);
    snprintf(lab, sizeof lab, "Started %s", kNone);
  }
  set(d->fig[5], v, lab);
  if (d->finished) {
    date_text(tz, bd.finished_at, v, sizeof v);
    set(d->fig[6], v, "Finished Date");
  } else {
    date_text(tz, bd.est_finish, v, sizeof v);
    set(d->fig[6], v, "Est. Finish Date");
  }
}

Frame screen_frame() { return Frame(); }
Frame lock_frame(int bottom) {
  Frame f;
  f.bar = false;
  f.hints = false;
  f.top = 40;
  f.bottom = bottom;
  return f;
}

void draw(Painter& p, const Data& d, const Frame& f) {
  const int top = f.bar ? L::TOP_H + kGap : f.top;
  const int bottom = f.hints ? L::SCREEN_H - L::HINT_H : f.bottom;
  if (f.bar) sysui::top_bar(p, "Now Reading");
  gfx::Target& t = p.target();

  draw_cover_box(p, d, L::MARGIN, top);

  // Figures: bold value over a small label, evenly down the cover's height.
  const int vh = p.line_h(Font::BodyBold), lh = p.line_h(Font::Small);
  const int block = vh + lh;
  for (int i = 0; i < kFigures; i++) {
    const int y = top + i * kFigPitch + (kFigPitch - block) / 2;
    char s[32];
    p.fit(d.fig[i].value, Font::BodyBold, kColW, s, sizeof s);
    p.text(kColX, y, s, Font::BodyBold);
    p.fit(d.fig[i].label, Font::Small, kColW, s, sizeof s);
    p.text(kColX, y + vh, s, Font::Small);
  }

  // Title (up to two lines) and the chapter below the cover, then the progress bar.
  int y = top + kCoverH + kGap + 6;
  y = wrap(p, L::MARGIN, y, L::CONTENT_W, d.book.title[0] ? d.book.title : "Untitled", Font::LargeBold, 2, false);
  if (d.chapter[0]) {
    char c[120];
    p.fit(d.chapter, Font::Body, L::CONTENT_W, c, sizeof c);
    p.text(L::MARGIN, y + 2, c, Font::Body);
    y += p.line_h(Font::Body) + 2;
  }
  y += kGap;
  if (y + kBarH < bottom - kRowH) {
    t.frame(L::MARGIN, y, L::CONTENT_W, kBarH, 2);
    t.fill(L::MARGIN + 3, y + 3, (L::CONTENT_W - 6) * d.book.pct / 100, kBarH - 6, gfx::Ink::Black);
  }

  // Bottom row: streak (flame) on the left, reader type (sun or moon) on the right.
  const int rule = bottom - kRowH;
  t.hline(L::MARGIN, rule, L::CONTENT_W, 1);
  const int ry = rule + 1 + L::center(kRowH - 1, gfx::ICON_PX);
  const int th = p.line_h(Font::Body);
  const int ty = rule + 1 + L::center(kRowH - 1, th);
  draw_flame(t, L::MARGIN, ry);
  char s[40];
  snprintf(s, sizeof s, "%d day streak", d.streak);
  p.text(L::MARGIN + gfx::ICON_PX + 8, ty, s, Font::Body);
  if (d.tod >= 0) {
    snprintf(s, sizeof s, "%s Reader", tod_name(d.tod));
    const int tw = p.text_right(L::RIGHT_X, ty, s, Font::Body);
    sysui::draw_icon_ink(t, L::RIGHT_X - tw - 8 - gfx::ICON_PX, ry, d.tod == R::kNight ? "moon" : "sun", false);
  }

  if (f.hints) sysui::hint_bar(p, "back", "browse", "settings", "read");  // hold Back: the book menu
}

}  // namespace nowreading
}  // namespace apps
