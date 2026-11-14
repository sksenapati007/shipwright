#include "apps/lockscreen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <string>

#include "apps/nowreading.h"
#include "apps/settings.h"
#include "apps/suninfo.h"
#include "budget.h"
#include "gfx/digits.h"
#include "gfx/icons.h"
#include "gfx/sbm.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "net/feeds.h"
#include "net/airquality.h"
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
  {
    const int blk = p.line_h(Font::LargeBold) + p.line_h(Font::Body);
    y += (blk > 48 ? blk : 48) + 10;
  }
  // Sunrise / sunset and air quality (settings key weather.aqi); "-" when the file has no such data.
  apps::suninfo::draw_line(p, L::MARGIN, y, w.days[0], Font::Small, 18);
  y += p.line_h(Font::Small) + 4;
  {
    char key[8], aq[96], fit[96];
    sys::settings::get_str("weather.aqi", key, sizeof key);
    net::airquality::format_line(w.aq, net::airquality::scale_from_key(key), aq, sizeof aq);
    p.fit(aq, Font::Small, L::CONTENT_W, fit, sizeof fit);
    p.text(L::MARGIN, y, fit, Font::Small);
    y += p.line_h(Font::Small) + 14;
  }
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
// The Now Reading layout (apps/nowreading) without the bars and key hints. The cover and chapter cache is the one Now
// Reading uses (/cache/books/<id8>/cover.sbm, toc.txt, reader/cover); prepare_for_sleep() fills it before the frame is drawn.
int64_t page_book(Painter& p, int64_t now) {
  nowreading::Book b;
  if (!nowreading::latest(&b)) {
    const int y = header(p, "Reading");
    empty_page(p, y, "No book yet", "Open one from the Library.");
    return now;
  }
  static nowreading::Data d;  // ponytail: about 0.8 KB of static RAM, upgrade path: heap while the page is drawn
  nowreading::fill(&d, b, now);
  nowreading::draw(p, d, nowreading::lock_frame(content_bottom(p)));
  return now;
}

// ---------------------------------------------------------------- clock
// Big HH:MM from gfx::digits (the Clock app's digital face, same scale rule), the weekday and date, the battery. Needs only
// the RTC: no cache, no network. `now` is the draw time; the quiet wake may show the boundary it was armed for (clock_shown_time).
const char* const kDayNames[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
const char* const kMonthNames[12] = {"January", "February", "March",     "April",   "May",      "June",
                                     "July",    "August",   "September", "October", "November", "December"};
constexpr int kClockScale = 17;  // about 120 px tall, as the Clock app

int64_t page_clock(Painter& p, int64_t now) {
  if (now <= 0) {
    const int y = header(p, "Clock");
    empty_page(p, y, "Clock not set", "Set it in Settings > Time, or sync over Wi-Fi.");
    return 0;
  }
  const timeutil::Civil cv = timeutil::civil_from_unix(timeutil::local_time(shell::load_tz(), Q::clock_shown_time(now)));
  const bool h24 = sys::settings::get_bool("clock.24h");
  const bool pm = cv.hour >= 12;
  int h = cv.hour;
  if (!h24) h = h % 12 == 0 ? 12 : h % 12;
  char tm[8];
  if (h24) snprintf(tm, sizeof tm, "%02d:%02d", h, cv.minute);
  else snprintf(tm, sizeof tm, "%d:%02d", h, cv.minute);
  int scale = kClockScale;
  while (scale > 1 && gfx::digits::width(tm, scale) > L::CONTENT_W) scale--;
  const int dw = gfx::digits::width(tm, scale);
  const int y0 = 190;
  gfx::digits::draw(p.target(), L::center_x(dw), y0, scale, tm);
  int y = y0 + gfx::digits::height(scale) + 14;
  if (!h24) {
    p.text_right(L::center_x(dw) + dw, y, pm ? "PM" : "AM", Font::LargeBold);
    y += p.line_h(Font::LargeBold) + 4;
  }
  y += 26;
  p.target().hline(L::MARGIN, y, L::CONTENT_W, 1);
  y += 22;
  p.text_centered(L::SCREEN_W / 2, y, kDayNames[cv.weekday % 7], Font::LargeBold);
  y += p.line_h(Font::LargeBold) + 6;
  char d[48];
  snprintf(d, sizeof d, "%d %s %d", cv.day, kMonthNames[(cv.month - 1 + 12) % 12], cv.year);
  p.text_centered(L::SCREEN_W / 2, y, d, Font::Body);
  y += p.line_h(Font::Body) + 22;
  const hal::power::Batt b = hal::power::battery();
  if (b.ok) {
    snprintf(d, sizeof d, "Battery %u%%", b.pct);
    p.text_centered(L::SCREEN_W / 2, y, d, Font::BodyBold);
  }
  return now;
}

}  // namespace

bool custom() { return Q::mode() != Q::Mode::Ship; }

void prepare_for_sleep() {
  if (Q::mode() != Q::Mode::Book || !hal::fs::mounted()) return;
  nowreading::Book b;
  if (!nowreading::latest(&b)) return;
  nowreading::prepare(b, false);  // cached after the first time; a book that cannot be opened just has no cover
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
    case Q::Mode::Clock: updated = page_clock(p, now); break;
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
  if (Q::mode() == Q::Mode::Clock && now > 0 && Q::clock_quiet_fallback(now)) {
    // Quiet hours: the clock only updates every 15 minutes; say so where the other pages say how fresh they are.
    snprintf(f, sizeof f, "quiet hours%severy 15 min", kDot);
  }
  const int fy = footer_y(p);
  p.target().hline(L::MARGIN, fy - kFooterRuleGap, L::CONTENT_W, 1);
  char fit[96];
  p.fit(f, Font::Small, L::CONTENT_W, fit, sizeof fit);
  p.text_centered(L::SCREEN_W / 2, fy, fit, Font::Small);
}

}  // namespace lockscreen
}  // namespace apps
