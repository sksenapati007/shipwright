#include "apps/lockscreen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <string>

#include "apps/mooninfo.h"
#include "apps/nowreading.h"
#include "apps/settings.h"
#include "apps/suninfo.h"
#include "budget.h"
#include "board.h"
#include "gfx/digits.h"
#include "gfx/icons.h"
#include "gfx/fonts/NotoSans14Font.h"
#include "gfx/fonts/NotoSerif20Font.h"
#include "gfx/fonts/NotoSerif24Font.h"
#include "gfx/fonts/NotoSerif30Font.h"
#include "gfx/sbm.h"
#include "gfx/shloka_art.h"
#include "gfx/thought_art.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/kv.h"
#include "hal/net.h"
#include "hal/power.h"
#include "net/feeds.h"
#include "net/airquality.h"
#include "net/cities.h"
#include "net/ntfy.h"
#include "net/openmeteo.h"
#include "reader/pager.h"
#include "reader/session.h"
#include "sys/focuslog.h"
#include "sys/fsutil.h"
#include "sys/moon.h"
#include "sys/quietwake.h"
#include "sys/quotes.h"
#include "sys/shloka.h"
#include "sys/reminders.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "text/deva_line.h"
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

// Word-wrapped text of at most `max_lines` (<= kMaxWrap) lines in [x, x + w) (the last line is cut with "..."); the lines go
// to `out`, the count is returned.
constexpr int kMaxWrap = 4;
int wrap_lines(Painter& p, int w, const char* text, Font f, int max_lines, char (*out)[200]) {
  const char* r = text;
  int count = 0;
  for (int ln = 0; ln < max_lines && ln < kMaxWrap; ln++) {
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
    if (*r && ln == max_lines - 1) p.fit(start, f, w, out[count], 200);  // more text than lines: cut with "..."
    else if (p.text_width(line, f) > w) p.fit(line, f, w, out[count], 200);  // one word wider than the column
    else snprintf(out[count], 200, "%s", line);
    count++;
  }
  return count;
}

int wrap(Painter& p, int x, int y, int w, const char* text, Font f, int max_lines) {
  const int step = p.line_h(f) + 2;
  char lines[kMaxWrap][200];
  const int n = wrap_lines(p, w, text, f, max_lines, lines);
  for (int i = 0; i < n; i++) {
    p.text(x, y, lines[i], f);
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

// ---------------------------------------------------------------- quotes (Phase 9.8 Q1)
// The Painter has the JetBrains Mono slots only. The quote uses its own DisplayTarget over the same framebuffer with Noto Sans 14 (the
// small quote line of Time & weather) and Noto Serif 20 / 24 / 30 (the Thought page), the same orientation as the Painter.
namespace fu = freeink::ui;
enum AltFont : int { kSans14 = 0, kSerif20 = 1, kSerif24 = 2, kSerif30 = 3 };
class Alt {
 public:
  explicit Alt(uint8_t* fb)
      : dt_(fb, gfx::NATIVE_W, gfx::NATIVE_H, gfx::NATIVE_STRIDE,
            board::UI_ORIENTATION == board::UiOrientation::Portrait ? fu::Orientation::Portrait : fu::Orientation::PortraitInverted) {
    dt_.setFont(kSans14, fu::kNotoSans14Font);
    dt_.setFont(kSerif20, fu::kNotoSerif20Font);
    dt_.setFont(kSerif24, fu::kNotoSerif24Font);
    dt_.setFont(kSerif30, fu::kNotoSerif30Font);
  }
  int width(const char* s, int f) const { return dt_.measureText((fu::FontId)f, s, fu::TextStyle{}).width; }
  int line_h(int f) const { return dt_.lineHeight((fu::FontId)f); }
  void draw(int x, int y, const char* s, int f) {
    fu::TextStyle st;
    st.font = (fu::FontId)f;
    st.color = fu::Color::Black;
    const int w = width(s, f);
    dt_.text(fu::Rect{(int16_t)x, (int16_t)y, (int16_t)(w + 2), (int16_t)line_h(f)}, s, st);
    ui::chrome::rec::emit_text(ui::chrome::rec::Align::Left, x, ui::chrome::rec::Box{x, y, w, line_h(f), true}, s);  // tests only
  }
  void draw_centered(int cx, int y, const char* s, int f) { draw(cx - width(s, f) / 2, y, s, f); }
  void draw_right(int rx, int y, const char* s, int f) { draw(rx - width(s, f), y, s, f); }

 private:
  fu::DisplayTarget dt_;
};

constexpr int kQuoteLineCap = 260;
constexpr int kQuoteMaxLines = 14;
// Longest prefix of s that fits in w, cut at a UTF-8 boundary, with "..." (out holds cap bytes).
void alt_fit(const Alt& a, int f, const char* s, int w, char* out, size_t cap) {
  if (out != s) snprintf(out, cap, "%s", s);
  if (a.width(out, f) <= w) return;
  size_t len = strlen(out);
  while (len > 0) {
    len--;
    while (len > 0 && ((unsigned char)out[len] & 0xC0) == 0x80) len--;
    char tmp[kQuoteLineCap];
    snprintf(tmp, sizeof tmp, "%.*s...", (int)len, out);
    if (a.width(tmp, f) <= w) {
      snprintf(out, cap, "%s", tmp);
      return;
    }
  }
  out[0] = 0;
}
// Word wrap into at most max_lines lines of width w; the last line is cut with "..." when text is left over. *cut tells whether it was.
int alt_wrap(const Alt& a, int f, const char* text, int w, int max_lines, char (*out)[kQuoteLineCap], bool* cut) {
  const char* r = text;
  int count = 0;
  *cut = false;
  while (*r && count < max_lines && count < kQuoteMaxLines) {
    while (*r == ' ') r++;
    if (!*r) break;
    const char* start = r;
    size_t ll = 0;
    const char* q = r;
    for (;;) {
      const char* e = strchr(q, ' ');
      const size_t wl = e ? (size_t)(e - q) : strlen(q);
      char cand[kQuoteLineCap];
      const int n = snprintf(cand, sizeof cand, "%.*s", (int)((size_t)(q - r) + wl), r);
      if (n <= 0 || (size_t)n >= sizeof cand) break;
      if (ll && a.width(cand, f) > w) break;
      ll = (size_t)n;
      q += wl;
      if (!e) break;
      while (*q == ' ') q++;
    }
    const char* next = start + ll;
    while (*next == ' ') next++;
    if (*next && count == max_lines - 1) {  // text left over on the last allowed line
      alt_fit(a, f, start, w, out[count], kQuoteLineCap);
      *cut = true;
      count++;
      break;
    }
    snprintf(out[count], kQuoteLineCap, "%.*s", (int)ll, start);
    if (a.width(out[count], f) > w) alt_fit(a, f, out[count], w, out[count], kQuoteLineCap);  // one word wider than the column
    count++;
    r = next;
  }
  return count;
}

bool quote_for(const timeutil::Civil& c, sys::quotes::Quote* q) { return sys::quotes::today(c.year, c.month, c.day, q); }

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

// Everything the Clock frame depends on, so the frame can be redrawn exactly as it was shown (Phase 9.5 C1): the page is a
// pure function of this struct plus the fonts. The struct is what sw.lk_base stores across deep sleep.
struct ClockFrame {
  int64_t local_min = 0;  // local wall-clock minutes since 1970 (the minute shown; zone applied)
  int pct = -1;           // battery percent shown, -1 = gauge did not answer
  bool h24 = false;
  uint8_t pause = 0;      // Q::Pause
  bool quiet15 = false;   // footer says "quiet hours . every 15 min"
  bool offline = false;   // footer says "offline"
};
// What the Smart frame needs besides the ClockFrame (Phase 9.5 S1). The weather and news come from their cache files, whose
// fetch stamps are part of the saved record: a baseline is only trusted when the caches still carry the same stamps.
struct SmartExtra {
  int64_t at = 0;      // UTC seconds of the minute shown (for the footer age)
  int notif = 0;       // notification count shown
  int64_t wf = 0, nf = 0;  // weather and news cache stamps the frame was drawn from (0 = no data)
  // Time & weather (Phase 9.7): the city shown. ci = index in the city list (-1: no city has a forecast), rn / rm = "rn/rm" marker
  // (rm = cities with a saved forecast). Part of the saved record, so the baseline redraws the same city after a rotation.
  int ci = -1, rn = 0, rm = 0;
  // Time & weather (Phase 9.8): id of the thought of the day for the local date of the frame (sys/quotes Quote::id, -1 = none). Part of
  // the saved record: a quote that changed behind the frame on the glass (a new day, an online quote arriving) refuses the baseline.
  int qid = -1;
};
ClockFrame g_last_clock;
SmartExtra g_last_extra;
uint8_t g_last_kind = 0;  // what the last draw() produced: 0 other, 1 Clock frame, 2 Smart frame, 3 Time & weather frame (clock was set)

void render_clock(Painter& p, const ClockFrame& f) {
  const timeutil::Civil cv = timeutil::civil_from_unix(f.local_min * 60);
  const bool pm = cv.hour >= 12;
  char tm[8];
  char d[48];
  int y;
  int dw = 0;
  if (f.pause == 0) {
    int h = cv.hour;
    if (!f.h24) h = h % 12 == 0 ? 12 : h % 12;
    if (f.h24) snprintf(tm, sizeof tm, "%02d:%02d", h, cv.minute);
    else snprintf(tm, sizeof tm, "%d:%02d", h, cv.minute);
    int scale = kClockScale;
    while (scale > 1 && gfx::digits::width(tm, scale) > L::CONTENT_W) scale--;
    dw = gfx::digits::width(tm, scale);
    const int y0 = 190;
    gfx::digits::draw(p.target(), L::center_x(dw), y0, scale, tm);
    y = y0 + gfx::digits::height(scale) + 14;
    if (!f.h24) {
      p.text_right(L::center_x(dw) + dw, y, pm ? "PM" : "AM", Font::LargeBold);
      y += p.line_h(Font::LargeBold) + 4;
    }
  } else {
    // Paused: no timed wake follows, so the digits would go stale. Say why, and label the time as the one at sleep.
    y = 190 + 20;
    char t[64];
    p.fit(Q::pause_text((Q::Pause)f.pause), Font::LargeBold, L::CONTENT_W, t, sizeof t);
    p.text_centered(L::SCREEN_W / 2, y, t, Font::LargeBold);
    y += p.line_h(Font::LargeBold) + 14;
    {
      int h = cv.hour;
      if (!f.h24) h = h % 12 == 0 ? 12 : h % 12;
      if (f.h24) snprintf(tm, sizeof tm, "%02d:%02d", h, cv.minute);
      else snprintf(tm, sizeof tm, "%d:%02d", h, cv.minute);
    }
    snprintf(d, sizeof d, "Went to sleep at %s%s", tm, f.h24 ? "" : pm ? " PM" : " AM");
    p.text_centered(L::SCREEN_W / 2, y, d, Font::Body);
    y += p.line_h(Font::Body) + 40;
  }
  y += 26;
  p.target().hline(L::MARGIN, y, L::CONTENT_W, 1);
  y += 22;
  p.text_centered(L::SCREEN_W / 2, y, kDayNames[cv.weekday % 7], Font::LargeBold);
  y += p.line_h(Font::LargeBold) + 6;
  snprintf(d, sizeof d, "%d %s %d", cv.day, kMonthNames[(cv.month - 1 + 12) % 12], cv.year);
  p.text_centered(L::SCREEN_W / 2, y, d, Font::Body);
  y += p.line_h(Font::Body) + 22;
  if (f.pct >= 0) {
    snprintf(d, sizeof d, "Battery %d%%", f.pct);
    p.text_centered(L::SCREEN_W / 2, y, d, Font::BodyBold);
  }
  // footer
  char foot[96];
  if (f.pause) {
    if (f.pct >= 0) snprintf(foot, sizeof foot, "paused%s%d%%", kDot, f.pct);
    else snprintf(foot, sizeof foot, "paused");
  } else if (f.quiet15) {
    snprintf(foot, sizeof foot, "quiet hours%severy 15 min", kDot);
  } else {
    char age[32];
    timeutil::format_age(f.local_min * 60, f.local_min * 60, age, sizeof age);  // "just now": the page is built from the RTC
    if (f.offline) snprintf(foot, sizeof foot, "updated %s%soffline", age, kDot);
    else if (f.pct >= 0) snprintf(foot, sizeof foot, "updated %s%s%d%%", age, kDot, f.pct);
    else snprintf(foot, sizeof foot, "updated %s", age);
  }
  const int fy = footer_y(p);
  p.target().hline(L::MARGIN, fy - kFooterRuleGap, L::CONTENT_W, 1);
  char fit[96];
  p.fit(foot, Font::Small, L::CONTENT_W, fit, sizeof fit);
  p.text_centered(L::SCREEN_W / 2, fy, fit, Font::Small);
  (void)dw;
}

// Inputs of a Clock frame drawn at `now` (> 0).
ClockFrame gather_clock(int64_t now, bool offline) {
  ClockFrame f;
  f.local_min = timeutil::local_time(shell::load_tz(), Q::clock_shown_time(now)) / 60;
  f.h24 = sys::settings::get_bool("clock.24h");
  const hal::power::Batt b = hal::power::battery();
  f.pct = b.ok ? (int)b.pct : -1;
  f.pause = (uint8_t)Q::clock_pause();
  f.quiet15 = Q::clock_quiet_fallback(now);
  f.offline = offline;
  return f;
}


// ---------------------------------------------------------------- smart (Phase 9.5 S1)
// Clock, weather with AQI, the two newest headlines and a notification badge. Like the Clock frame it is a pure function of
// a ClockFrame, a SmartExtra and the cache files (weather.json, news.json), so a quiet wake can re-render what is on the glass.
constexpr int kSmartScale = 14;  // digits about 98 px tall

// Unread pages (Pages, Messages and the Companion's chat rows read the same ntfy inbox, so they count once) plus reminders that
// are due and not dismissed. A store that was not loaded before is released again, so a clock wake keeps no PSRAM block.
// Left out: the Companion's calendar events and weather alerts (informational, not unread), Gmail (no unread notion cached).
int count_notifications(int64_t now) {
  int n = 0;
  if (hal::fs::mounted()) {
    const bool was = net::ntfy::loaded();
    n += net::ntfy::unread();
    if (!was) net::ntfy::reset();
    const bool rl = sys::reminders::loaded();
    if (sys::reminders::ensure_loaded() && now > 0) {
      for (int i = 0; i < sys::reminders::count(); i++) {
        const sys::reminders::Item* it = sys::reminders::at(i);
        if (it && !it->done && sys::reminders::effective_due(*it) <= now) n++;
      }
    }
    if (!rl) sys::reminders::reset();
  }
  return n;
}

// Bell and a black pill with the count, right edge at rx, top at y.
void draw_badge(Painter& p, int rx, int y, int count) {
  char t[8];
  if (count > 99) snprintf(t, sizeof t, "99+");
  else snprintf(t, sizeof t, "%d", count);
  const int h = p.line_h(Font::BodyBold) + 6;
  int w = p.text_width(t, Font::BodyBold) + 22;
  if (w < h) w = h;
  const int x = rx - w;
  p.target().fill(x + 4, y, w - 8, h, gfx::Ink::Black);
  p.target().fill(x, y + 4, w, h - 8, gfx::Ink::Black);
  p.target().fill(x + 1, y + 1, w - 2, h - 2, gfx::Ink::Black);
  p.text_centered(x + w / 2, y + 3, t, Font::BodyBold, gfx::Ink::White);
  gfx::draw_icon(p.target(), x - 8 - L::ICON_PX, y + (h - L::ICON_PX) / 2, "bell", 1);
}

void section_label(Painter& p, int y, const char* l, const char* detail, int reserve = 0) {
  char t[96], fit[96];
  if (detail && detail[0]) snprintf(t, sizeof t, "%s%s%s", l, kDot, detail);
  else snprintf(t, sizeof t, "%s", l);
  p.fit(t, Font::SmallBold, L::CONTENT_W - reserve, fit, sizeof fit);
  p.text(L::MARGIN, y, fit, Font::SmallBold);
}

// The clock block shared by the Smart and the Time & weather pages: big time (or the paused text), weekday and date (with the
// badge when notif > 0), then a rule. Returns the y of the next block.
int draw_clock_head(Painter& p, const ClockFrame& f, int notif) {
  const timeutil::Civil cv = timeutil::civil_from_unix(f.local_min * 60);
  const bool pm = cv.hour >= 12;
  char tm[8], d[96];
  int h12 = cv.hour;
  if (!f.h24) h12 = h12 % 12 == 0 ? 12 : h12 % 12;
  if (f.h24) snprintf(tm, sizeof tm, "%02d:%02d", h12, cv.minute);
  else snprintf(tm, sizeof tm, "%d:%02d", h12, cv.minute);
  int y = 26;
  const int block_h = gfx::digits::height(kSmartScale);
  if (f.pause == 0) {
    int scale = kSmartScale;
    const int room = L::CONTENT_W - (f.h24 ? 0 : 84);  // 12 h: the AM / PM label sits right of the digits
    while (scale > 1 && gfx::digits::width(tm, scale) > room) scale--;
    const int dw = gfx::digits::width(tm, scale);
    gfx::digits::draw(p.target(), L::MARGIN, y + (block_h - gfx::digits::height(scale)) / 2, scale, tm);
    if (!f.h24) p.text(L::MARGIN + dw + 14, y + (block_h - gfx::digits::height(scale)) / 2 + 6, pm ? "PM" : "AM", Font::LargeBold);
  } else {
    char t[64];
    p.fit(Q::pause_text((Q::Pause)f.pause), Font::LargeBold, L::CONTENT_W, t, sizeof t);
    p.text(L::MARGIN, y + 8, t, Font::LargeBold);
    snprintf(d, sizeof d, "Went to sleep at %s%s", tm, f.h24 ? "" : pm ? " PM" : " AM");
    p.text(L::MARGIN, y + 8 + p.line_h(Font::LargeBold) + 8, d, Font::Body);
  }
  y += block_h + 14;
  // weekday, date and the notification badge (nothing at all for a count of 0)
  {
    const int avail = L::CONTENT_W - (notif > 0 ? 130 : 0);
    const int mi = (cv.month - 1 + 12) % 12;
    snprintf(d, sizeof d, "%s, %d %s", kDayNames[cv.weekday % 7], cv.day, kMonthNames[mi]);
    if (p.text_width(d, Font::LargeBold) > avail) snprintf(d, sizeof d, "%s, %d %s", kDayNames[cv.weekday % 7], cv.day, kMonths[mi]);
    if (p.text_width(d, Font::LargeBold) > avail) snprintf(d, sizeof d, "%s %d %s", kDays[cv.weekday % 7], cv.day, kMonths[mi]);
    char fit[96];
    p.fit(d, Font::LargeBold, avail, fit, sizeof fit);
    p.text(L::MARGIN, y, fit, Font::LargeBold);
    if (notif > 0) draw_badge(p, L::RIGHT_X, y + (p.line_h(Font::LargeBold) - p.line_h(Font::BodyBold) - 6) / 2, notif);
  }
  y += p.line_h(Font::LargeBold) + 16;
  p.target().hline(L::MARGIN, y, L::CONTENT_W, 2);
  y += 18;
  return y;
}

// Moon line text: "Waxing gibbous · 78%" for the local date of the frame (no network, a pure function of the date).
void moon_text(const ClockFrame& f, bool with_name, char* out, size_t cap, double* fraction) {
  const timeutil::Civil cv = timeutil::civil_from_unix(f.local_min * 60);
  const sys::moon::Info mi = sys::moon::on_date(cv.year, cv.month, cv.day);
  if (fraction) *fraction = mi.fraction;
  if (with_name) snprintf(out, cap, "%s%s%d%%", sys::moon::phase_name(mi.phase), kDot, mi.illum_pct);
  else snprintf(out, cap, "%d%%", mi.illum_pct);
}

// Lock-screen city rotation (Phase 9.7): the cities that have a saved forecast take turns, one per 15 minutes, by the local
// time on the frame: index = (local minutes / 15) mod count. A pure function of the frame time and the saved caches. Cities
// without a forecast (never fetched, or failing) are skipped, so the page never shows an empty city while others have data.
void pick_city(const ClockFrame& f, SmartExtra* e) {
  net::openmeteo::CityList cl;
  net::openmeteo::load_cities(cl);
  int have[net::openmeteo::kMaxCities];
  int m = 0;
  net::openmeteo::Weather w;
  for (int i = 0; i < cl.n && m < net::openmeteo::kMaxCities; i++)
    if (net::openmeteo::load_weather_for(cl.c[i], w)) have[m++] = i;
  e->rm = m;
  if (m == 0) {
    e->ci = -1;
    e->rn = 0;
    return;
  }
  int k = (int)((f.local_min / 15) % m);
  if (k < 0) k += m;
  e->ci = have[k];
  e->rn = k + 1;
}

// The weather age for quiet-hours and paused footers: old weather is never shown without its age.
void weather_age_text(int64_t at, int64_t wf, char* out, size_t cap) {
  if (wf <= 1) {
    snprintf(out, cap, "weather not updated yet");
    return;
  }
  char a[32];
  timeutil::format_age(at, wf, a, sizeof a);
  snprintf(out, cap, "weather %s", a);
}

void render_smart(Painter& p, const ClockFrame& f, SmartExtra* ex) {
  int y = draw_clock_head(p, f, ex->notif);

  // weather and AQI
  net::openmeteo::Weather w;
  const bool have_w = net::openmeteo::load_weather(w);
  ex->wf = have_w ? (w.fetched > 0 ? w.fetched : 1) : 0;
  {
    // moon phase at the right end of the label line: icon, name and lit percent (the date of the frame; no network)
    char mt[64] = "";
    double fr = 0;
    int mw = 0;
    constexpr int kMoonPx = 22;
    if (have_w) {
      moon_text(f, true, mt, sizeof mt, &fr);
      mw = kMoonPx + 8 + p.text_width(mt, Font::SmallBold) + 16;
    }
    section_label(p, y, "Weather", have_w ? w.place.name : "", mw);
    if (have_w) {
      apps::mooninfo::draw_icon(p.target(), L::RIGHT_X - p.text_width(mt, Font::SmallBold) - 8 - kMoonPx,
                                y + (p.line_h(Font::SmallBold) - kMoonPx) / 2, kMoonPx, fr);
      p.text_right(L::RIGHT_X, y, mt, Font::SmallBold);
    }
  }
  y += p.line_h(Font::SmallBold) + 10;
  if (have_w) {
    char u[8];
    sys::settings::get_str("weather.units", u, sizeof u);
    w = net::openmeteo::convert(w, !strcmp(u, "us"));
    gfx::draw_icon(p.target(), L::MARGIN, y + 4, net::openmeteo::wmo_icon(w.now_code), 2);
    const int tx = L::MARGIN + 48 + 18;
    char t[24];
    snprintf(t, sizeof t, "%d\xC2\xB0%s", (int)(w.t + (w.t < 0 ? -0.5 : 0.5)), w.us ? "F" : "C");
    p.text(tx, y, t, Font::LargeBold);
    char lbl[40];
    p.fit(net::openmeteo::wmo_label(w.now_code), Font::Body, L::RIGHT_X - tx - 150, lbl, sizeof lbl);
    p.text(tx, y + p.line_h(Font::LargeBold), lbl, Font::Body);
    if (w.n > 0) {
      char hl[40];
      snprintf(hl, sizeof hl, "High %d\xC2\xB0", w.days[0].hi);
      p.text_right(L::RIGHT_X, y + 2, hl, Font::BodyBold);
      snprintf(hl, sizeof hl, "Low %d\xC2\xB0", w.days[0].lo);
      p.text_right(L::RIGHT_X, y + 2 + p.line_h(Font::BodyBold) + 2, hl, Font::BodyBold);
    }
    const int blk = p.line_h(Font::LargeBold) + p.line_h(Font::Body);
    y += (blk > 56 ? blk : 56) + 14;
    char key[8], aq[96], fit[96];
    sys::settings::get_str("weather.aqi", key, sizeof key);
    const net::airquality::Scale sc = net::airquality::scale_from_key(key);
    if (w.aq.have && net::airquality::value(w.aq, sc) >= 0) net::airquality::format_line(w.aq, sc, aq, sizeof aq);
    else snprintf(aq, sizeof aq, "AQI: no data");
    p.fit(aq, Font::BodyBold, L::CONTENT_W, fit, sizeof fit);
    p.text(L::MARGIN, y, fit, Font::BodyBold);
  } else {
    p.text(L::MARGIN, y, "Weather: no data", Font::BodyBold);
    y += p.line_h(Font::BodyBold) + 8;
    p.text(L::MARGIN, y, "AQI: no data", Font::BodyBold);
  }
  y += p.line_h(Font::BodyBold) + 18;
  p.target().hline(L::MARGIN, y, L::CONTENT_W, 2);
  y += 18;

  // the two newest headlines
  using net::feeds::Headline;
  Headline hd[2];
  int n = 0;
  int64_t nf = 0;
  const bool have_n = net::feeds::load_news(hd, 2, &n, &nf) && n > 0;
  ex->nf = have_n ? (nf > 0 ? nf : 1) : 0;
  section_label(p, y, "News", "");
  y += p.line_h(Font::SmallBold) + 10;
  const int bottom = content_bottom(p);
  if (!have_n) {
    p.text(L::MARGIN, y, "News: no data", Font::BodyBold);
  } else {
    for (int i = 0; i < n && i < 2; i++) {
      if (y + 2 * p.line_h(Font::LargeBold) + p.line_h(Font::Small) > bottom) break;
      y = wrap(p, L::MARGIN, y, L::CONTENT_W, hd[i].title, Font::LargeBold, 2);
      char src[96], age[32];
      if (hd[i].time > 0 && ex->at > 0) {
        timeutil::format_age(ex->at, hd[i].time, age, sizeof age);
        snprintf(src, sizeof src, "%s%s%s", hd[i].source, kDot, age);
      } else {
        snprintf(src, sizeof src, "%s", hd[i].source);
      }
      char fit[96];
      p.fit(src, Font::Small, L::CONTENT_W, fit, sizeof fit);
      p.text(L::MARGIN, y, fit, Font::Small);
      y += p.line_h(Font::Small) + 22;
    }
  }

  // footer
  char foot[96];
  const int64_t newest = ex->wf > ex->nf ? ex->wf : ex->nf;
  if (f.pause) {
    char wa[48];
    weather_age_text(ex->at, ex->wf, wa, sizeof wa);
    if (f.pct >= 0) snprintf(foot, sizeof foot, "paused%s%d%%%s%s", kDot, f.pct, kDot, wa);
    else snprintf(foot, sizeof foot, "paused%s%s", kDot, wa);
  } else if (f.quiet15) {
    char wa[48];
    weather_age_text(ex->at, ex->wf, wa, sizeof wa);
    snprintf(foot, sizeof foot, "quiet hours%s%s", kDot, wa);
  } else {
    char age[80];
    if (newest <= 1) snprintf(age, sizeof age, "not updated yet");
    else {
      char a[32];
      timeutil::format_age(ex->at, newest, a, sizeof a);
      snprintf(age, sizeof age, "updated %s", a);
      // Old weather is never shown without its own age, even when the news is fresh.
      if (ex->wf > 1 && ex->at - ex->wf > Q::kSmartWeatherEveryS) {
        char wa[48];
        weather_age_text(ex->at, ex->wf, wa, sizeof wa);
        if (ex->nf > 1) {
          timeutil::format_age(ex->at, ex->nf, a, sizeof a);
          char sfx[24] = "";
          if (f.offline) snprintf(sfx, sizeof sfx, "%soffline", kDot);
          else if (f.pct >= 0) snprintf(sfx, sizeof sfx, "%s%d%%", kDot, f.pct);
          char both[96];
          snprintf(both, sizeof both, "updated %s%s%s%s", a, kDot, wa, sfx);
          // Does not fit: the weather age alone (the old data is what must not be hidden).
          if (p.text_width(both, Font::Small) <= L::CONTENT_W) snprintf(age, sizeof age, "updated %s%s%s", a, kDot, wa);
          else snprintf(age, sizeof age, "%s", wa);
        } else {
          snprintf(age, sizeof age, "%s", wa);
        }
      }
    }
    if (f.offline) snprintf(foot, sizeof foot, "%s%soffline", age, kDot);
    else if (f.pct >= 0) snprintf(foot, sizeof foot, "%s%s%d%%", age, kDot, f.pct);
    else snprintf(foot, sizeof foot, "%s", age);
  }
  const int fy = footer_y(p);
  p.target().hline(L::MARGIN, fy - kFooterRuleGap, L::CONTENT_W, 1);
  char fit[96];
  p.fit(foot, Font::Small, L::CONTENT_W, fit, sizeof fit);
  p.text_centered(L::SCREEN_W / 2, fy, fit, Font::Small);
}

// ---------------------------------------------------------------- time & weather (Phase 9.6 W1)
// The Smart clock block, then a large weather block: icon and condition, the temperature in big digits, today's high / low, rain
// chance and wind, sunrise / sunset (clock.24h), AQI with its category (weather.aqi scale) and today plus the next two days.
// The saved forecast has no hourly part, no feels-like and no humidity, so those are not shown. Pure function of a ClockFrame,
// a SmartExtra (at, wf) and weather.json, like the Smart frame.
constexpr int kTwTempScale = 9;  // temperature digits about 63 px tall
constexpr int kTwRowH = 66;      // one forecast row

// The thought of the day at the bottom of Time & weather: a hairline, "quote - author" in at most two lines of Noto Sans 14 (cut with "..."),
// and the ZenQuotes credit when the quote came from there. quote_block_h() is its height, draw_quote_block() puts it with its bottom
// edge at `bottom`.
struct QuoteBlock {
  char lines[2][kQuoteLineCap];
  int n = 0;
  bool credit = false;
  int h = 0;
};
constexpr int kQuoteRuleGap = 8;
void quote_block(Painter& p, const timeutil::Civil& cv, QuoteBlock* qb) {
  Alt a(hal::display::fb());
  sys::quotes::Quote q;
  qb->n = 0;
  qb->h = 0;
  if (!quote_for(cv, &q)) return;
  char full[kQuoteLineCap * 2];
  snprintf(full, sizeof full, "%s - %s", q.text, q.author);
  bool cut = false;
  qb->n = alt_wrap(a, kSans14, full, L::CONTENT_W, 2, qb->lines, &cut);
  qb->credit = q.online;
  qb->h = kQuoteRuleGap + qb->n * a.line_h(kSans14) + (qb->credit ? a.line_h(kSans14) : 0) + 4;
  (void)p;
}
void draw_quote_block(Painter& p, const QuoteBlock& qb, int bottom) {
  Alt a(hal::display::fb());
  const int lh = a.line_h(kSans14);
  int y = bottom - qb.h;
  p.target().hline(L::MARGIN, y, L::CONTENT_W, 1);
  y += kQuoteRuleGap;
  for (int i = 0; i < qb.n; i++, y += lh) a.draw(L::MARGIN, y, qb.lines[i], kSans14);
  if (qb.credit) a.draw_right(L::RIGHT_X, y, sys::quotes::kCredit, kSans14);
}

void render_timeweather(Painter& p, const ClockFrame& f, SmartExtra* ex) {
  int y = draw_clock_head(p, f, 0);
  QuoteBlock qb;
  {
    const timeutil::Civil cv = timeutil::civil_from_unix(f.local_min * 60);
    sys::quotes::Quote q;
    ex->qid = quote_for(cv, &q) ? q.id : -1;
    quote_block(p, cv, &qb);
  }
  int quote_at = 0;  // bottom edge of the quote block when it is drawn (0 = not drawn)
  net::openmeteo::Weather w;
  bool have_w = false;
  if (ex->ci >= 0) {
    net::openmeteo::CityList cl;
    net::openmeteo::load_cities(cl);
    have_w = ex->ci < cl.n && net::openmeteo::load_weather_for(cl.c[ex->ci], w);
  }
  ex->wf = have_w ? (w.fetched > 0 ? w.fetched : 1) : 0;
  {
    // "Weather · Delhi" and, with several cities, the marker "2/5" at the right edge
    char mk[12] = "";
    if (have_w && ex->rm > 1) snprintf(mk, sizeof mk, "%d/%d", ex->rn, ex->rm);
    const int mw = mk[0] ? p.text_width(mk, Font::SmallBold) + 12 : 0;
    char t[96], fit[96];
    if (have_w && w.place.name[0]) snprintf(t, sizeof t, "Weather%s%s", kDot, w.place.name);
    else snprintf(t, sizeof t, "Weather");
    p.fit(t, Font::SmallBold, L::CONTENT_W - mw, fit, sizeof fit);
    p.text(L::MARGIN, y, fit, Font::SmallBold);
    if (mk[0]) p.text_right(L::RIGHT_X, y, mk, Font::SmallBold);
  }
  y += p.line_h(Font::SmallBold) + 12;
  if (have_w) {
    char u[8];
    sys::settings::get_str("weather.units", u, sizeof u);
    w = net::openmeteo::convert(w, !strcmp(u, "us"));
    // Today is the forecast day equal to the local date of the frame. Days before it are old data (quiet hours, failed fetches).
    char today[16];
    {
      const timeutil::Civil cv = timeutil::civil_from_unix(f.local_min * 60);
      snprintf(today, sizeof today, "%04d-%02d-%02d", cv.year, cv.month, cv.day);
    }
    int k = 0;
    while (k < w.n && strcmp(w.days[k].d, today) < 0) k++;
    const bool has_today = k < w.n && !strcmp(w.days[k].d, today);
    const int th = gfx::digits::height(kTwTempScale);
    gfx::draw_icon(p.target(), L::MARGIN, y + (th - L::ICON_PX_2X) / 2, net::openmeteo::wmo_icon(w.now_code), 2);
    const int tx = L::MARGIN + L::ICON_PX_2X + 16;
    char t[16];
    snprintf(t, sizeof t, "%d^", (int)(w.t + (w.t < 0 ? -0.5 : 0.5)));
    const int tw = gfx::digits::draw(p.target(), tx, y, kTwTempScale, t);
    p.text(tx + tw + 8, y + th - p.line_h(Font::LargeBold) - 2, w.us ? "F" : "C", Font::LargeBold);
    if (has_today) {
      char hl[40];
      snprintf(hl, sizeof hl, "High %d\xC2\xB0", w.days[k].hi);
      p.text_right(L::RIGHT_X, y + 4, hl, Font::LargeBold);
      snprintf(hl, sizeof hl, "Low %d\xC2\xB0", w.days[k].lo);
      p.text_right(L::RIGHT_X, y + 4 + p.line_h(Font::LargeBold) + 4, hl, Font::LargeBold);
    }
    y += th + 10;
    char lbl[48];
    p.fit(net::openmeteo::wmo_label(w.now_code), Font::LargeBold, L::CONTENT_W, lbl, sizeof lbl);
    p.text(L::MARGIN, y, lbl, Font::LargeBold);
    y += p.line_h(Font::LargeBold) + 6;
    if (has_today) {
      char rw[64], fit[64];
      snprintf(rw, sizeof rw, "Rain %d%%%sWind %d %s", w.days[k].pop, kDot, w.days[k].wind, w.us ? "mph" : "km/h");
      p.fit(rw, Font::Body, L::CONTENT_W, fit, sizeof fit);
      p.text(L::MARGIN, y, fit, Font::Body);
      y += p.line_h(Font::Body) + 8;
      apps::suninfo::draw_line(p, L::MARGIN, y, w.days[k], Font::Body, 22);
      y += p.line_h(Font::Body) + 8;
    }
    {
      // moon phase: icon, name and the lit part of the disc
      char mt[64], mfit[64];
      double fr = 0;
      moon_text(f, true, mt, sizeof mt, &fr);
      constexpr int kMoonPx = 28;
      apps::mooninfo::draw_icon(p.target(), L::MARGIN, y, kMoonPx, fr);
      p.fit(mt, Font::Body, L::CONTENT_W - kMoonPx - 12, mfit, sizeof mfit);
      p.text(L::MARGIN + kMoonPx + 12, y + (kMoonPx - p.line_h(Font::Body)) / 2, mfit, Font::Body);
      y += kMoonPx + 8;
    }
    char key[8], aq[96], fit[96];
    sys::settings::get_str("weather.aqi", key, sizeof key);
    const net::airquality::Scale sc = net::airquality::scale_from_key(key);
    if (w.aq.have && net::airquality::value(w.aq, sc) >= 0) net::airquality::format_line(w.aq, sc, aq, sizeof aq);
    else snprintf(aq, sizeof aq, "AQI: no data");
    p.fit(aq, Font::BodyBold, L::CONTENT_W, fit, sizeof fit);
    p.text(L::MARGIN, y, fit, Font::BodyBold);
    y += p.line_h(Font::BodyBold) + 14;
    p.target().hline(L::MARGIN, y, L::CONTENT_W, 2);
    y += 10;
    const int bottom = content_bottom(p);
    // The thought of the day has priority over the third forecast day: rows are dropped (never clipped) until quote and rows fit.
    int rows = w.n - k < 3 ? w.n - k : 3;
    if (qb.n > 0) {
      int r = rows;
      while (r > 0 && y + r * kTwRowH + qb.h > bottom) r--;
      if (r > 0) {
        rows = r;
        quote_at = bottom;
      }
    }
    for (int i = k; i < k + rows; i++) {
      if (y + kTwRowH > bottom) break;
      const net::openmeteo::Day& d = w.days[i];
      int yy = 0, mm = 0, dd = 0;
      char lab[24] = "";
      if (sscanf(d.d, "%d-%d-%d", &yy, &mm, &dd) == 3) {
        static const int tt[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};  // weekday of a calendar date (Sakamoto)
        const int ay = yy - (mm < 3);
        const int wd = (ay + ay / 4 - ay / 100 + ay / 400 + tt[(mm + 11) % 12] + dd) % 7;
        snprintf(lab, sizeof lab, "%s %d", i == k && has_today ? "Today" : kDays[wd], dd);
      }
      p.text(L::MARGIN, y + 14, lab, Font::BodyBold);
      gfx::draw_icon(p.target(), L::MARGIN + 130, y + 9, net::openmeteo::wmo_icon(d.code), 2);
      char hl[24];
      snprintf(hl, sizeof hl, "%d / %d\xC2\xB0", d.hi, d.lo);
      p.text_right(L::RIGHT_X, y + 14, hl, Font::BodyBold);
      char dl[32];
      p.fit(net::openmeteo::wmo_label(d.code), Font::Small, L::RIGHT_X - 100 - (L::MARGIN + 130 + L::ICON_PX_2X + 12), dl, sizeof dl);
      p.text(L::MARGIN + 130 + L::ICON_PX_2X + 12, y + 18, dl, Font::Small);
      y += kTwRowH;
    }
  } else {
    p.text(L::MARGIN, y, "Weather: no data", Font::LargeBold);
    y += p.line_h(Font::LargeBold) + 12;
    p.text(L::MARGIN, y, "AQI: no data", Font::BodyBold);
    y += p.line_h(Font::BodyBold) + 14;
    y = wrap(p, L::MARGIN, y, L::CONTENT_W, "Pick a place in the Weather app. The first update comes with the next hourly wake.", Font::Body, 3);
    if (qb.n > 0 && y + 12 + qb.h <= content_bottom(p)) quote_at = content_bottom(p);
  }
  if (quote_at) draw_quote_block(p, qb, quote_at);

  // footer
  char foot[96];
  if (f.pause) {
    char wa[48];
    weather_age_text(ex->at, ex->wf, wa, sizeof wa);
    if (f.pct >= 0) snprintf(foot, sizeof foot, "paused%s%d%%%s%s", kDot, f.pct, kDot, wa);
    else snprintf(foot, sizeof foot, "paused%s%s", kDot, wa);
  } else if (f.quiet15) {
    char wa[48];
    weather_age_text(ex->at, ex->wf, wa, sizeof wa);
    snprintf(foot, sizeof foot, "quiet hours%s%s", kDot, wa);
  } else {
    char age[48];
    if (ex->wf <= 1) snprintf(age, sizeof age, "weather not updated yet");
    else {
      char a[32];
      timeutil::format_age(ex->at, ex->wf, a, sizeof a);
      snprintf(age, sizeof age, "weather updated %s", a);
    }
    if (f.offline) snprintf(foot, sizeof foot, "%s%soffline", age, kDot);
    else if (f.pct >= 0) snprintf(foot, sizeof foot, "%s%s%d%%", age, kDot, f.pct);
    else snprintf(foot, sizeof foot, "%s", age);
  }
  const int fy = footer_y(p);
  p.target().hline(L::MARGIN, fy - kFooterRuleGap, L::CONTENT_W, 1);
  char fit[96];
  p.fit(foot, Font::Small, L::CONTENT_W, fit, sizeof fit);
  p.text_centered(L::SCREEN_W / 2, fy, fit, Font::Small);
}

SmartExtra gather_timeweather(int64_t now, const ClockFrame& f) {
  SmartExtra e;
  e.at = Q::clock_shown_time(now);
  pick_city(f, &e);
  return e;
}

SmartExtra gather_smart(int64_t now) {
  SmartExtra e;
  e.at = Q::clock_shown_time(now);
  e.notif = count_notifications(now);
  return e;
}

// ---------------------------------------------------------------- thought of the day (Phase 9.8 Q1)
// Pixel-art scene on top (gfx/thought_art, scene = day of year % 8), then the quote in large Noto Serif (30 px; one step smaller, 24 then
// 20 px, when it does not fit; the largest size whose wrapped lines fit the area, so it is never clipped), a short rule, the author, and at
// the bottom the date (left) and, for an online quote, "Quotes by ZenQuotes" (right). Pure function of the local date, the quote cache and
// the battery: one wake per day (sys/quietwake.h), always a Clean refresh, no baseline record.
constexpr int kThoughtArtX = (480 - 440) / 2, kThoughtArtY = 24;
constexpr int kThoughtQuoteTop = kThoughtArtY + 240 + 22;
constexpr int kThoughtDateGap = 18;    // between the author and the date line
constexpr int kThoughtAuthorGap = 38;  // quote lines to the author line (rule between)

// Picks the serif size for `text`: 30 px, then 24, then 20, the first whose wrapped lines fit `area_h` without a cut. If even 20 px does not
// fit (cannot happen with a 240 character quote) the lines that fit are kept and the last one ends in "...".
void fit_thought_quote(const Alt& a, const char* text, int area_h, char (*lines)[kQuoteLineCap], int* n, int* font, int* step, bool* cut) {
  static const int kFonts[3] = {kSerif30, kSerif24, kSerif20};
  *cut = false;
  for (int i = 0; i < 3; i++) {
    const int f = kFonts[i];
    const int st = a.line_h(f) - 2;
    bool c = false;
    const int cnt = alt_wrap(a, f, text, L::CONTENT_W - 8, kQuoteMaxLines, lines, &c);
    *n = cnt;
    *font = f;
    *step = st;
    if (!c && cnt * st <= area_h) return;
  }
  const int fit_lines = area_h / *step;
  if (*n > fit_lines) *n = alt_wrap(a, *font, text, L::CONTENT_W - 8, fit_lines > 1 ? fit_lines : 1, lines, cut);
}

// The date line at the bottom of the Thought and Shloka pages ("Fri, 13 Nov 2026"; "As of ..." on a paused page; an optional credit on the
// right, on its own line when both do not fit) and the footer (rule, "<what> at midnight" and the battery, or "paused . why"). Returns the
// top of the date line (the lowest content line ends above it).
int day_line(Painter& p, const timeutil::Civil& cv, Q::Pause pause, const char* credit) {
  const int bottom = content_bottom(p);
  const int mi = (cv.month - 1 + 12) % 12;
  char date[64];
  const char* lead = pause != Q::Pause::None ? "As of " : "";
  snprintf(date, sizeof date, "%s%s, %d %s %d", lead, kDayNames[cv.weekday % 7], cv.day, kMonthNames[mi], cv.year);
  const int sw = p.text_width(credit, Font::Small);
  if (p.text_width(date, Font::Small) + (credit[0] ? sw + 14 : 0) > L::CONTENT_W)
    snprintf(date, sizeof date, "%s%s, %d %s %d", lead, kDays[cv.weekday % 7], cv.day, kMonths[mi], cv.year);
  int date_y = bottom - p.line_h(Font::Small);
  const bool credit_own_line = credit[0] && p.text_width(date, Font::Small) + sw + 14 > L::CONTENT_W;
  if (credit_own_line) {
    p.text_right(L::RIGHT_X, date_y, credit, Font::Small);
    date_y -= p.line_h(Font::Small) + 4;
  }
  p.text(L::MARGIN, date_y, date, Font::Small);
  if (credit[0] && !credit_own_line) p.text_right(L::RIGHT_X, date_y, credit, Font::Small);
  return date_y;
}
void day_footer(Painter& p, int pct, Q::Pause pause, const char* what) {
  char foot[96];
  if (pause != Q::Pause::None) {
    const char* why = pause == Q::Pause::LowBattery ? "low battery" : "safe mode";
    if (pct >= 0) snprintf(foot, sizeof foot, "paused%s%s%s%d%%", kDot, why, kDot, pct);
    else snprintf(foot, sizeof foot, "paused%s%s", kDot, why);
  } else if (pct >= 0) {
    snprintf(foot, sizeof foot, "new %s at midnight%s%d%%", what, kDot, pct);
  } else {
    snprintf(foot, sizeof foot, "new %s at midnight", what);
  }
  const int fy = footer_y(p);
  p.target().hline(L::MARGIN, fy - kFooterRuleGap, L::CONTENT_W, 1);
  char fit[96];
  p.fit(foot, Font::Small, L::CONTENT_W, fit, sizeof fit);
  p.text_centered(L::SCREEN_W / 2, fy, fit, Font::Small);
}

void render_thought(Painter& p, const timeutil::Civil& cv, int pct, Q::Pause pause) {
  Alt a(hal::display::fb());
  sys::quotes::Quote q;
  if (!quote_for(cv, &q)) snprintf(q.text, sizeof q.text, "%s", "No quote today.");
  const int doy = sys::quotes::day_of_year(cv.year, cv.month, cv.day);
  const int scene = doy > 0 ? (doy - 1) % gfx::THOUGHT_SCENES : 0;
  gfx::Sbm art;
  if (gfx::sbm_parse(gfx::THOUGHT_ART[scene].sbm, gfx::THOUGHT_ART[scene].len, &art)) gfx::sbm_draw(p.target(), kThoughtArtX, kThoughtArtY, art);

  // bottom block: date line (and the credit), author above it
  const int date_y = day_line(p, cv, pause, q.online ? sys::quotes::kCredit : "");

  // the author: one line, bold when it fits, "..." otherwise
  char au[kQuoteLineCap], afit[kQuoteLineCap];
  snprintf(au, sizeof au, "- %s", q.author);
  Font af = Font::BodyBold;
  if (p.text_width(au, af) > L::CONTENT_W) af = Font::Body;
  if (p.text_width(au, af) > L::CONTENT_W) af = Font::Small;
  p.fit(au, af, L::CONTENT_W, afit, sizeof afit);
  const int author_h = p.line_h(af);

  // the quote: the largest serif size whose lines fit between the art and the author
  // Quote, rule and author are one group, centred between the art and the date line.
  const int region_top = kThoughtQuoteTop, region_bottom = date_y - kThoughtDateGap;
  const int area_top = region_top, area_bottom = region_bottom - kThoughtAuthorGap - author_h;
  char lines[kQuoteMaxLines][kQuoteLineCap];
  int n = 0, font = 0, step = 0;
  bool cut = false;
  fit_thought_quote(a, q.text, area_bottom - area_top, lines, &n, &font, &step, &cut);
  const int group = n * step + kThoughtAuthorGap + author_h;
  int y = region_top + (region_bottom - region_top - group) / 2;
  if (y < region_top) y = region_top;
  for (int i = 0; i < n; i++, y += step) a.draw_centered(L::SCREEN_W / 2, y, lines[i], font);
  y += 14;
  p.target().hline(L::SCREEN_W / 2 - 24, y, 48, 2);
  p.text_centered(L::SCREEN_W / 2, y + 14, afit, af);

  day_footer(p, pct, pause, "thought");
}

// ---------------------------------------------------------------- shloka of the day (Phase 9.9 S1)
// A sacred-symbol scene on top (gfx/shloka_art, 440x200, picked by the date), the Devanagari verse in large Noto Serif Devanagari Bold
// (text/deva_line: the reader's HarfBuzz path; 40 px, one step smaller each time a line does not fit; a line is only cut at a word when
// even the smaller sizes cannot hold it whole, and then balanced so the halves look alike), a short rule, the source in bold, the English
// meaning in Noto Serif 20 and, at the bottom, the date and the footer like the Thought page. A pure function of the local date and the
// battery: one wake per day (sys/quietwake.h), always a Clean refresh, no baseline record, no network, no files.
constexpr int kShlokaArtX = (480 - 440) / 2, kShlokaArtY = 24, kShlokaArtH = 200;
constexpr int kShlokaTop = kShlokaArtY + kShlokaArtH + 12;
constexpr int kShlokaDateGap = 14;     // between the meaning and the date line
constexpr int kShlokaRuleGap = 12;     // verse to rule, rule to source
constexpr int kShlokaSrcGap = 8;       // source to meaning
constexpr int kShlokaMaxLines = 6;     // verse lines after wrapping
constexpr int kShlokaMeaningLines = 5;
constexpr int kShlokaMaxChunks = 40;   // words (with their danda) of one verse line

struct VerseLayout {
  char lines[kShlokaMaxLines][kQuoteLineCap];
  int n = 0, size = 0, step = 0, width = 0;
  bool wrapped = false, fits = false;
};

// Words of a verse line: a danda or double danda belongs to the word before it. Returns the count.
int verse_chunks(const char* s, const char** start, int* len, int cap) {
  int n = 0;
  const char* p = s;
  while (*p && n < cap) {
    while (*p == ' ') p++;
    if (!*p) break;
    const char* e = p;
    while (*e && *e != ' ') e++;
    const unsigned char* u = (const unsigned char*)p;
    const bool danda = u[0] == 0xE0 && u[1] == 0xA5 && (u[2] == 0xA4 || u[2] == 0xA5);  // U+0964 / U+0965
    if (danda && n > 0) {
      len[n - 1] = (int)(e - start[n - 1]);
    } else {
      start[n] = p;
      len[n] = (int)(e - p);
      n++;
    }
    p = e;
  }
  return n;
}

// Splits one verse line into 1..4 balanced parts that each fit `maxw` at `size`; false when it cannot.
bool split_verse_line(deva::LineDrawer& ld, int size, const char* line, int maxw, VerseLayout* out, bool allow_wrap, bool need_balance) {
  const char* st[kShlokaMaxChunks];
  int ln[kShlokaMaxChunks], cw[kShlokaMaxChunks];
  const int n = verse_chunks(line, st, ln, kShlokaMaxChunks);
  char tmp[kQuoteLineCap];
  const int gap = ld.width(" ", size);
  int total = 0;
  for (int i = 0; i < n; i++) {
    snprintf(tmp, sizeof tmp, "%.*s", ln[i], st[i]);
    cw[i] = ld.width(tmp, size);
    total += cw[i] + (i ? gap : 0);
  }
  auto range = [&](int i, int j) {  // chunks [i, j)
    int w = 0;
    for (int k = i; k < j; k++) w += cw[k] + (k > i ? gap : 0);
    return w;
  };
  auto emit = [&](int i, int j) {
    const char* b = st[i];
    const int bytes = (int)(st[j - 1] + ln[j - 1] - b);
    snprintf(out->lines[out->n++], kQuoteLineCap, "%.*s", bytes, b);
  };
  if (n == 0) return true;
  if (total <= maxw) {
    if (out->n >= kShlokaMaxLines) return false;
    emit(0, n);
    return true;
  }
  if (!allow_wrap) return false;
  for (int parts = 2; parts <= 4 && parts <= n; parts++) {
    if (out->n + parts > kShlokaMaxLines) return false;
    // best[k][j]: smallest widest part when the first j chunks are split into k parts
    int best[5][kShlokaMaxChunks + 1], cut[5][kShlokaMaxChunks + 1];
    for (int k = 0; k <= parts; k++)
      for (int j = 0; j <= n; j++) best[k][j] = 1 << 30;
    best[0][0] = 0;
    for (int k = 1; k <= parts; k++)
      for (int j = k; j <= n; j++)
        for (int i = k - 1; i < j; i++) {
          if (best[k - 1][i] >= (1 << 30)) continue;
          const int w = range(i, j);
          const int m = w > best[k - 1][i] ? w : best[k - 1][i];
          if (m < best[k][j]) {
            best[k][j] = m;
            cut[k][j] = i;
          }
        }
    if (best[parts][n] <= maxw) {
      int at[5], j = n;
      for (int k = parts; k >= 1; k--) {
        at[k] = j;
        j = cut[k][j];
      }
      if (need_balance) {  // an orphan word on a line of its own looks worse than a smaller size: the narrowest part must be 45 % of the widest
        int lo = 1 << 30, hi = 0, i0 = 0;
        for (int k = 1; k <= parts; k++) {
          const int w = range(i0, at[k]);
          if (w < lo) lo = w;
          if (w > hi) hi = w;
          i0 = at[k];
        }
        if (lo * 100 < hi * 45) return false;
      }
      int i = 0;
      for (int k = 1; k <= parts; k++) {
        emit(i, at[k]);
        i = at[k];
      }
      out->wrapped = true;
      return true;
    }
  }
  return false;
}

// Lays the verse out: sizes from the largest down; at each size the data lines are tried whole first, then balanced over more lines (so a
// long half-verse is split at a word near its middle, normally the pada boundary, before the type shrinks); the first layout whose lines
// all fit the width and whose height fits `avail_h` wins. At last the smallest size, marked !fits.
void layout_verse(deva::LineDrawer& ld, const char* verse, int avail_h, VerseLayout* out) {
  static const int kSizes[] = {56, 48, 40, 36, 32, 28, 26};
  const int maxw = L::CONTENT_W - 8;
  for (int strict = 1; strict >= 0; strict--) {  // first only well balanced wraps, then any wrap
    for (int si = 0; si < 7; si++) {
      const int size = kSizes[si];
      for (int pass = 0; pass < (size > 40 ? 1 : 2); pass++) {  // the two biggest sizes are for short verses and never wrap
        if (pass == 0 && !strict) continue;  // whole lines were already tried
        out->n = 0;
        out->wrapped = false;
        bool ok = true;
        const char* r = verse;
        while (ok && *r) {
          const char* e = strchr(r, '\n');
          char one[kQuoteLineCap];
          snprintf(one, sizeof one, "%.*s", e ? (int)(e - r) : (int)strlen(r), r);
          ok = split_verse_line(ld, size, one, maxw, out, pass == 1, strict != 0);
          if (!e) break;
          r = e + 1;
        }
        const int step = ld.line_h(size);
        if (ok && out->n * step <= avail_h) {
          out->size = size;
          out->step = step;
          out->fits = true;
          goto done;
        }
      }
    }
  }
  {  // nothing fits: the smallest size, wrapped as far as it goes (never clipped sideways; may run into the meaning, which the test forbids)
    out->size = 24;
    out->n = 0;
    out->wrapped = false;
    const char* r = verse;
    while (*r) {
      const char* e = strchr(r, '\n');
      char one[kQuoteLineCap];
      snprintf(one, sizeof one, "%.*s", e ? (int)(e - r) : (int)strlen(r), r);
      if (!split_verse_line(ld, 24, one, maxw, out, true, false) && out->n < kShlokaMaxLines)
        snprintf(out->lines[out->n++], kQuoteLineCap, "%s", one);
      if (!e) break;
      r = e + 1;
    }
    out->step = ld.line_h(24);
    out->fits = false;
  }
done:
  out->width = 0;
  for (int i = 0; i < out->n; i++) {
    const int w = ld.width(out->lines[i], out->size);
    if (w > out->width) out->width = w;
  }
}

ShlokaStats g_shloka_stats;

void render_shloka(Painter& p, const timeutil::Civil& cv, int pct, Q::Pause pause) {
  Alt a(hal::display::fb());
  const sys::shloka::Entry* e = sys::shloka::today(cv.year, cv.month, cv.day);
  static const sys::shloka::Entry kNone = {"", "", "No verse today."};
  if (!e) e = &kNone;
  const int scene = sys::shloka::scene_for(cv.year, cv.month, cv.day, gfx::SHLOKA_SCENES);
  gfx::Sbm art;
  if (scene >= 0 && gfx::sbm_parse(gfx::SHLOKA_ART[scene].sbm, gfx::SHLOKA_ART[scene].len, &art))
    gfx::sbm_draw(p.target(), kShlokaArtX, kShlokaArtY, art);

  const int date_y = day_line(p, cv, pause, "");
  const int region_top = kShlokaTop, region_bottom = date_y - kShlokaDateGap;

  // source (one bold line) and meaning (serif 20, up to five lines, centred)
  char src[kQuoteLineCap], sfit[kQuoteLineCap];
  snprintf(src, sizeof src, "- %s", e->source);
  Font sf = Font::BodyBold;
  if (p.text_width(src, sf) > L::CONTENT_W) sf = Font::Body;
  if (p.text_width(src, sf) > L::CONTENT_W) sf = Font::Small;
  p.fit(src, sf, L::CONTENT_W, sfit, sizeof sfit);
  const int src_h = p.line_h(sf);
  char mlines[kShlokaMeaningLines][kQuoteLineCap];
  bool mcut = false;
  const int mn = alt_wrap(a, kSerif20, e->meaning, L::CONTENT_W - 8, kShlokaMeaningLines, mlines, &mcut);
  const int mstep = a.line_h(kSerif20) - 2;
  const int mh = mn * mstep;
  const int fixed = kShlokaRuleGap + 2 + kShlokaRuleGap + src_h + (mn ? kShlokaSrcGap + mh : 0);

  deva::LineDrawer ld;
  const uint32_t psram0 = hal::power::psram_free();
  VerseLayout vl;
  const bool have_font = e->verse[0] && ld.open(true);
  if (have_font) layout_verse(ld, e->verse, region_bottom - region_top - fixed, &vl);
  const int vh = have_font ? vl.n * vl.step : 0;
  const int group = vh + fixed;
  int y = region_top + (region_bottom - region_top - group) / 2;
  if (y < region_top) y = region_top;
  if (have_font) {
    for (int i = 0; i < vl.n; i++, y += vl.step) {
      const int w = ld.width(vl.lines[i], vl.size);
      ld.draw(p.target(), (L::SCREEN_W - w) / 2, y, vl.lines[i], vl.size);
      ui::chrome::rec::emit_text(ui::chrome::rec::Align::Center, L::SCREEN_W / 2, ui::chrome::rec::Box{(L::SCREEN_W - w) / 2, y, w, vl.step, true},
                                 vl.lines[i]);  // tests only
    }
    g_shloka_stats.arena_used = ld.arena_used();
    g_shloka_stats.arena_size = ld.arena_size();
    g_shloka_stats.shapes = ld.shapes();
    g_shloka_stats.psram_peak = psram0 - hal::power::psram_free();
    g_shloka_stats.size_px = vl.size;
    g_shloka_stats.lines = vl.n;
    ld.close();
  }
  y += kShlokaRuleGap;
  p.target().hline(L::SCREEN_W / 2 - 24, y, 48, 2);
  y += 2 + kShlokaRuleGap;
  p.text_centered(L::SCREEN_W / 2, y, sfit, sf);
  y += src_h + kShlokaSrcGap;
  for (int i = 0; i < mn; i++, y += mstep) a.draw_centered(L::SCREEN_W / 2, y, mlines[i], kSerif20);

  day_footer(p, pct, pause, "shloka");
}

int64_t page_clock_unset(Painter& p) {
  const int y = header(p, "Clock");
  empty_page(p, y, "Clock not set", "Set it in Settings > Time, or sync over Wi-Fi.");
  return 0;
}

// ---- the saved record in NVS sw.lk_base, with a 16 bit checksum of the body:
//   Clock: "1,<local_min>,<pct>,<h24>,<pause>,<quiet15>,<offline>,<check>"
//   Smart: "2,<local_min>,<pct>,<h24>,<pause>,<quiet15>,<offline>,<utc_at>,<notif>,<weather_stamp>,<news_stamp>,<check>"
//   Time & weather: "4,<local_min>,<pct>,<h24>,<pause>,<quiet15>,<offline>,<utc_at>,<weather_stamp>,<city>,<n>,<of>,<quote_id>,<check>"
//     (city = index in the city list or -1, n / of = the "n/of" marker: Phase 9.7 city rotation; quote_id = the thought of the day
//     shown, Phase 9.8: a baseline is only trusted when the quote for that date still has the same id)
constexpr const char* kBaseKey = "lk_base";
uint32_t base_check(const char* body) {
  uint32_t h = 2166136261u;  // FNV-1a
  for (; *body; body++) h = (h ^ (uint8_t)*body) * 16777619u;
  return h & 0xFFFFu;
}
void base_body(const ClockFrame& f, char* out, size_t cap) {
  snprintf(out, cap, "1,%lld,%d,%d,%u,%d,%d", (long long)f.local_min, f.pct, f.h24 ? 1 : 0, (unsigned)f.pause, f.quiet15 ? 1 : 0,
           f.offline ? 1 : 0);
}
void tw_body(const ClockFrame& f, const SmartExtra& e, char* out, size_t cap) {
  snprintf(out, cap, "4,%lld,%d,%d,%u,%d,%d,%lld,%lld,%d,%d,%d,%d", (long long)f.local_min, f.pct, f.h24 ? 1 : 0, (unsigned)f.pause,
           f.quiet15 ? 1 : 0, f.offline ? 1 : 0, (long long)e.at, (long long)e.wf, e.ci, e.rn, e.rm, e.qid);
}
// The clock-like mode that a frame kind belongs to (0 = none).
bool kind_matches(uint8_t kind, Q::Mode m) {
  return (kind == 1 && m == Q::Mode::Clock) || (kind == 2 && m == Q::Mode::Smart) || (kind == 3 && m == Q::Mode::TimeWeather);
}
void smart_body(const ClockFrame& f, const SmartExtra& e, char* out, size_t cap) {
  snprintf(out, cap, "2,%lld,%d,%d,%u,%d,%d,%lld,%d,%lld,%lld", (long long)f.local_min, f.pct, f.h24 ? 1 : 0, (unsigned)f.pause,
           f.quiet15 ? 1 : 0, f.offline ? 1 : 0, (long long)e.at, e.notif, (long long)e.wf, (long long)e.nf);
}

}  // namespace

bool custom() { return Q::mode() != Q::Mode::Ship; }

int smart_headline_lines(const char* title, int width_px, char (*lines)[200]) {
  Painter p(hal::display::fb());
  return wrap_lines(p, width_px, title, Font::LargeBold, 2, lines);
}
int notification_count(int64_t now) { return count_notifications(now); }

ThoughtFit thought_fit(const char* text) {
  Painter p(hal::display::fb());
  Alt a(hal::display::fb());
  const int area_top = kThoughtQuoteTop;
  const int date_y = content_bottom(p) - p.line_h(Font::Small);
  const int area_bottom = date_y - kThoughtDateGap - kThoughtAuthorGap - p.line_h(Font::BodyBold);
  static char lines[kQuoteMaxLines][kQuoteLineCap];  // ponytail: 3.6 KB of static RAM for a test hook only; upgrade path: heap in the test
  int n = 0, font = 0, step = 0;
  bool cut = false;
  fit_thought_quote(a, text, area_bottom - area_top, lines, &n, &font, &step, &cut);
  ThoughtFit r;
  r.size_px = font == kSerif30 ? 30 : font == kSerif24 ? 24 : 20;
  r.lines = n;
  r.cut = cut;
  r.height = n * step;
  r.area = area_bottom - area_top;
  return r;
}

ShlokaFit shloka_fit(const char* verse, const char* meaning) {
  Painter p(hal::display::fb());
  Alt a(hal::display::fb());
  ShlokaFit r;
  const int date_y = content_bottom(p) - p.line_h(Font::Small);
  const int region = date_y - kShlokaDateGap - kShlokaTop;
  const int src_h = p.line_h(Font::BodyBold);
  static char ml[kShlokaMeaningLines][kQuoteLineCap];  // ponytail: 1.3 KB of static RAM for a test hook only; upgrade path: heap in the test
  bool mcut = false;
  const int mn = alt_wrap(a, kSerif20, meaning, L::CONTENT_W - 8, kShlokaMeaningLines, ml, &mcut);
  const int fixed = kShlokaRuleGap + 2 + kShlokaRuleGap + src_h + (mn ? kShlokaSrcGap + mn * (a.line_h(kSerif20) - 2) : 0);
  deva::LineDrawer ld;
  if (!ld.open(true)) return r;
  static VerseLayout vl;  // ponytail: 1.6 KB of static RAM for a test hook only; upgrade path: heap in the test
  layout_verse(ld, verse, region - fixed, &vl);
  r.size_px = vl.size;
  r.lines = vl.n;
  r.height = vl.n * vl.step;
  r.area = region - fixed;
  r.width = vl.width;
  r.max_width = L::CONTENT_W - 8;
  r.wrapped = vl.wrapped;
  r.fits = vl.fits;
  r.meaning_lines = mn;
  r.meaning_cut = mcut;
  return r;
}
ShlokaStats shloka_stats() { return g_shloka_stats; }

void prepare_for_sleep() {
  // Thought of the day: a Wi-Fi session that is still up at sleep time gives the page its one online quote of the day (never a session
  // of its own: fetch_if_due() does nothing without a joined network and at most one try is made per local day).
  const Q::Mode m = Q::mode();
  if ((m == Q::Mode::Thought || m == Q::Mode::TimeWeather) && hal::fs::mounted() && hal::clock::rtc_ok() && hal::net::joined())
    sys::quotes::fetch_if_due(Q::local_date_key((int64_t)hal::clock::now()));
  if (m != Q::Mode::Book || !hal::fs::mounted()) return;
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

void save_baseline() {
  const Q::Mode m = Q::mode();
  if (!kind_matches(g_last_kind, m)) {
    clear_baseline();
    return;
  }
  char body[160], rec[200];
  if (g_last_kind == 1) base_body(g_last_clock, body, sizeof body);
  else if (g_last_kind == 3) tw_body(g_last_clock, g_last_extra, body, sizeof body);
  else smart_body(g_last_clock, g_last_extra, body, sizeof body);
  snprintf(rec, sizeof rec, "%s,%u", body, (unsigned)base_check(body));
  hal::kv::set("sw", kBaseKey, rec);
}

void clear_baseline() { hal::kv::del("sw", kBaseKey); }

bool render_baseline() {
  char rec[200];
  if (!hal::kv::get("sw", kBaseKey, rec, sizeof rec)) return false;
  int ver = 0;
  if (sscanf(rec, "%d,", &ver) != 1) return false;
  int pct = 0, h24 = 0, pause = 0, q15 = 0, off = 0, notif = 0, ci = -1, rn = 0, rm = 0, qid = -1;
  long long lm = 0, at = 0, wf = 0, nf = 0;
  unsigned chk = 0;
  if (ver == 1) {
    if (Q::mode() != Q::Mode::Clock) return false;
    if (sscanf(rec, "%d,%lld,%d,%d,%d,%d,%d,%u", &ver, &lm, &pct, &h24, &pause, &q15, &off, &chk) != 8) return false;
  } else if (ver == 2) {
    if (Q::mode() != Q::Mode::Smart) return false;
    if (sscanf(rec, "%d,%lld,%d,%d,%d,%d,%d,%lld,%d,%lld,%lld,%u", &ver, &lm, &pct, &h24, &pause, &q15, &off, &at, &notif, &wf, &nf,
               &chk) != 12)
      return false;
    if (at <= 0 || notif < 0 || notif > 100000 || wf < 0 || nf < 0) return false;
  } else if (ver == 4) {
    if (Q::mode() != Q::Mode::TimeWeather) return false;
    if (sscanf(rec, "%d,%lld,%d,%d,%d,%d,%d,%lld,%lld,%d,%d,%d,%d,%u", &ver, &lm, &pct, &h24, &pause, &q15, &off, &at, &wf, &ci, &rn, &rm,
               &qid, &chk) != 14)
      return false;
    if (at <= 0 || wf < 0 || rm < 0 || rm > net::openmeteo::kMaxCities || ci < -1 || ci >= net::openmeteo::kMaxCities) return false;
    if (qid < -1 || qid >= 10000) return false;
    if (rm == 0 ? (ci != -1 || rn != 0) : (ci < 0 || rn < 1 || rn > rm)) return false;
  } else {
    return false;
  }
  if (lm <= 0 || pct < -1 || pct > 100 || (h24 != 0 && h24 != 1) || pause < 0 || pause > 3 || (q15 != 0 && q15 != 1) ||
      (off != 0 && off != 1))
    return false;
  ClockFrame f;
  f.local_min = lm;
  f.pct = pct;
  f.h24 = h24 != 0;
  f.pause = (uint8_t)pause;
  f.quiet15 = q15 != 0;
  f.offline = off != 0;
  SmartExtra e;
  e.at = at;
  e.notif = notif;
  e.wf = wf;
  e.nf = nf;
  e.ci = ci;
  e.rn = rn;
  e.rm = rm;
  e.qid = qid;
  char body[160];
  if (ver == 1) base_body(f, body, sizeof body);
  else if (ver == 4) tw_body(f, e, body, sizeof body);
  else smart_body(f, e, body, sizeof body);
  if (base_check(body) != chk) return false;
  char again[200];
  snprintf(again, sizeof again, "%s,%u", body, chk);
  if (strcmp(again, rec) != 0) return false;  // trailing garbage or a non-canonical number
  Painter p(hal::display::fb());
  p.target().clear();
  if (ver == 1) {
    render_clock(p, f);
    return true;
  }
  if (ver == 4) {
    render_timeweather(p, f, &e);
    return e.wf == wf && e.qid == qid;  // the forecast and the quote must still be the ones the frame on the glass was drawn from
  }
  render_smart(p, f, &e);
  // The caches must still be the ones the frame on the glass was drawn from (a fetch or the user may have changed them).
  return e.wf == wf && e.nf == nf;
}

bool redraw_if_paused(int64_t now) {
  const Q::Mode m = Q::mode();
  if (!kind_matches(g_last_kind, m) || g_last_clock.pause != 0 || Q::clock_pause() == Q::Pause::None)
    return false;
  draw({g_last_clock.offline}, now);
  return true;
}

void draw(const View& v, int64_t now) {
  Painter p(hal::display::fb());
  p.target().clear();
  g_last_kind = 0;
  if (Q::mode() == Q::Mode::Clock && now > 0) {
    g_last_clock = gather_clock(now, v.offline);
    g_last_kind = 1;
    render_clock(p, g_last_clock);
    return;
  }
  if (Q::mode() == Q::Mode::Smart && now > 0) {
    g_last_clock = gather_clock(now, v.offline);
    g_last_extra = gather_smart(now);
    g_last_kind = 2;
    render_smart(p, g_last_clock, &g_last_extra);
    return;
  }
  if (Q::mode() == Q::Mode::TimeWeather && now > 0) {
    g_last_clock = gather_clock(now, v.offline);
    g_last_extra = gather_timeweather(now, g_last_clock);
    g_last_kind = 3;
    render_timeweather(p, g_last_clock, &g_last_extra);
    return;
  }
  if (Q::mode() == Q::Mode::Thought && now > 0) {
    const timeutil::Civil cv = timeutil::civil_from_unix(timeutil::local_time(shell::load_tz(), now));
    const hal::power::Batt b = hal::power::battery();
    render_thought(p, cv, b.ok ? (int)b.pct : -1, Q::thought_pause());
    return;
  }
  if (Q::mode() == Q::Mode::Shloka && now > 0) {
    const timeutil::Civil cv = timeutil::civil_from_unix(timeutil::local_time(shell::load_tz(), now));
    const hal::power::Batt b = hal::power::battery();
    render_shloka(p, cv, b.ok ? (int)b.pct : -1, Q::thought_pause());
    return;
  }
  int64_t updated = now;
  switch (Q::mode()) {
    case Q::Mode::Clock:
    case Q::Mode::Smart:
    case Q::Mode::Thought:
    case Q::Mode::Shloka:
    case Q::Mode::TimeWeather: updated = page_clock_unset(p); break;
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
