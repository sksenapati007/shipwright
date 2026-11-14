// Weather (plan 3.2, Phase 7 task 7C): today's temperature in the big blocky digits with a 48 px icon, then the daily
// rows (icon, weekday, condition, high / low), four at a time. Reads /data/weather.json (whatever wrote it: a refresh
// here or a Harbor push), so it works with Wi-Fi off. OK refreshes over Wi-Fi: it looks the city up first when the
// settings key weather.city names one that /data/place.json does not (Open-Meteo, no API key). Past 12 h the forecast
// gets a banner. Units come from settings key weather.units ("metric" default, or "us"); numbers stored in the other
// units are converted for display. Today also shows sunrise / sunset (clock.24h applies) and air quality (settings key weather.aqi: us | in | eu); each day
// row shows its sunrise / sunset. Missing data (older weather.json) shows "-". Status line: "days 1-4 of 6 - updated N min ago". Portable.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "budget.h"
#include "apps/shell.h"
#include "apps/suninfo.h"
#include "apps/sysui.h"
#include "apps/wifi.h"
#include "gfx/digits.h"
#include "gfx/icons.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "net/airquality.h"
#include "net/openmeteo.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "sys/timeutil.h"

static_assert(net::openmeteo::kMaxDoc == budget::OPENMETEO_MAX_DOC, "openmeteo document cap matches budget.h");

namespace apps {
namespace shell {

extern const ui::Screen weather_screen;

// Test hooks.
bool weather_loaded();
int weather_top();     // first visible day (0-based)
int weather_visible(); // days on screen
bool weather_busy();
bool weather_stale();
const char* weather_message();
void weather_reset();

namespace {

namespace om = net::openmeteo;
namespace aqm = net::airquality;
namespace sun = apps::suninfo;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

constexpr int kPerPage = 4;
constexpr int kDayH = 76;      // one daily row
constexpr int kTempScale = 14; // 98 px digits

om::Weather g_w;
bool g_have = false;
int g_top = 0;
bool g_ready = false;
bool g_busy = false, g_busy_drawn = false;
char g_msg[64];

bool units_us() {
  char u[16];
  sys::settings::get_str("weather.units", u, sizeof u);
  return !strcmp(u, "us");
}
int64_t now_s() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }
void set_msg(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m ? m : ""); }

void load() {
  g_have = hal::fs::mounted() && om::load_weather(g_w) && g_w.n > 0;
  if (!g_have || g_top > g_w.n - kPerPage) g_top = 0;
}

void enter() {
  g_ready = true;
  g_busy = false;
  g_top = 0;
  g_msg[0] = 0;
  load();
  mark_dirty();
}
void leave() {
  g_ready = false;
  g_busy = false;
}

bool radio_ready(char* why, size_t cap) {
  const sys::radio::Status s = sys::radio::wifi_acquire();
  if (s != sys::radio::Status::Ok) {
    snprintf(why, cap, "%s", sys::radio::message(s));
    return false;
  }
  if (!hal::net::joined() && !apps::wifi::autojoin()) {
    sys::radio::wifi_release();
    snprintf(why, cap, "Not connected to Wi-Fi");
    return false;
  }
  return true;
}

void run_refresh() {
  if (!hal::fs::mounted()) {
    set_msg("Insert a card to save the forecast");
    return;
  }
  char city[48];
  sys::settings::get_str("weather.city", city, sizeof city);
  om::Place place;
  const bool have_place = om::load_place(place);
  const bool need_search = city[0] && (!have_place || strcmp(place.q, city) != 0);
  if (!have_place && !city[0]) {
    set_msg("No place set. Choose one in Harbor.");
    return;
  }
  char why[64] = "";
  if (!radio_ready(why, sizeof why)) {
    set_msg(why);
    return;
  }
  om::Err e = om::Err::Ok;
  if (need_search) e = om::search_city(city, place);
  if (e == om::Err::Ok) {
    om::Weather w;
    e = om::refresh(place, units_us(), w);
    if (e == om::Err::Ok) {
      g_w = w;
      g_have = true;
      g_top = 0;
    }
  }
  sys::radio::wifi_release();
  set_msg(e == om::Err::Ok ? "" : om::message(e));
  if (e != om::Err::Ok && g_have) snprintf(g_msg + strlen(g_msg), sizeof g_msg - strlen(g_msg), " (saved)");
}

void tick() {
  if (!g_busy || !g_busy_drawn) return;  // the busy frame must be on screen first
  g_busy = false;
  run_refresh();
  mark_dirty();
}

int max_top() { return g_have && g_w.n > kPerPage ? g_w.n - kPerPage : 0; }

void key(input::Key k, bool held) {
  if (held || g_busy) return;
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (k == input::Key::Ok) {
    g_busy = true;
    g_busy_drawn = false;
    g_msg[0] = 0;
  } else if (k == input::Key::Left || k == input::Key::Prev) {
    if (g_top > 0) g_top--;
  } else if (k == input::Key::Right || k == input::Key::Next) {
    if (g_top < max_top()) g_top++;
  } else return;
  mark_dirty();
}

// ---- drawing ----
// Days since 1970-01-01 of a civil date (Hinnant); the weekday follows from it.
int weekday_of(const char* d) {
  int y = (d[0] - '0') * 1000 + (d[1] - '0') * 100 + (d[2] - '0') * 10 + (d[3] - '0');
  const int m = (d[5] - '0') * 10 + (d[6] - '0'), dd = (d[8] - '0') * 10 + (d[9] - '0');
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = y - era * 400;
  const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + dd - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const long days = (long)era * 146097 + doe - 719468;
  const int w = (int)((days + 4) % 7);  // 1970-01-01 was a Thursday
  return w < 0 ? w + 7 : w;
}
void day_label(const om::Day& d, char* out, size_t cap) {
  static const char* kWd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char* kMon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const int m = (d.d[5] - '0') * 10 + (d.d[6] - '0'), dd = (d.d[8] - '0') * 10 + (d.d[9] - '0');
  snprintf(out, cap, "%s %d %s", kWd[weekday_of(d.d)], dd, kMon[m >= 1 && m <= 12 ? m - 1 : 0]);
}

void draw_banner(Painter& pt, int y, int64_t now) {
  char buf[64], age[32];
  timeutil::format_age(now, g_w.fetched, age, sizeof age);
  snprintf(buf, sizeof buf, "Old forecast, updated %s", age);
  pt.target().fill(0, y, L::SCREEN_W, L::STATUS_LINE_H, gfx::Ink::Black);
  pt.text(L::MARGIN, y + L::center(L::STATUS_LINE_H, pt.line_h(Font::SmallBold)), buf, Font::SmallBold, gfx::Ink::White);
}

// Returns the y below the block.
int draw_today(Painter& pt, int y, const om::Weather& w) {
  char buf[96];
  sysui::draw_icon_ink(pt.target(), L::ICON_X, y + L::center(pt.line_h(Font::LargeBold), L::ICON_PX), "pin", false, 1);
  pt.fit(w.place.name, Font::LargeBold, L::RIGHT_X - L::TEXT_X, buf, sizeof buf);
  pt.text(L::TEXT_X, y, buf, Font::LargeBold);
  y += pt.line_h(Font::LargeBold) + 14;
  // Big temperature, unit letter after it, 48 px condition icon on the right.
  char t[16];
  snprintf(t, sizeof t, "%d^", (int)lround(w.t));
  const int tw = gfx::digits::draw(pt.target(), L::MARGIN, y, kTempScale, t);
  pt.text(L::MARGIN + tw + 10, y + gfx::digits::height(kTempScale) - pt.line_h(Font::LargeBold), w.us ? "F" : "C", Font::LargeBold);
  gfx::draw_icon(pt.target(), L::RIGHT_X - gfx::ICON_PX_2X, y + L::center(gfx::digits::height(kTempScale), gfx::ICON_PX_2X),
                 om::wmo_icon(w.now_code), 2);
  y += gfx::digits::height(kTempScale) + 12;
  pt.text(L::MARGIN, y, om::wmo_label(w.now_code), Font::BodyBold);
  y += pt.line_h(Font::BodyBold) + 4;
  const om::Day& d = w.days[0];
  snprintf(buf, sizeof buf, "High %d\xC2\xB0  Low %d\xC2\xB0  Rain %d%%  Wind %d %s", d.hi, d.lo, d.pop, d.wind, w.us ? "mph" : "km/h");
  pt.text(L::MARGIN, y, buf, Font::Small);
  y += pt.line_h(Font::Small) + 6;
  // Sunrise / sunset, then air quality on the chosen scale (settings key weather.aqi: us | in | eu; default us).
  sun::draw_line(pt, L::MARGIN, y, d, Font::Small, 18);
  y += pt.line_h(Font::Small) + 4;
  char aq[96], key[8];
  sys::settings::get_str("weather.aqi", key, sizeof key);
  aqm::format_line(w.aq, aqm::scale_from_key(key), aq, sizeof aq);
  pt.fit(aq, Font::Small, L::CONTENT_W, buf, sizeof buf);
  pt.text(L::MARGIN, y, buf, Font::Small);
  return y + pt.line_h(Font::Small) + 12;
}

void draw_day_row(Painter& pt, int y, const om::Day& d, bool us) {
  gfx::draw_icon(pt.target(), L::MARGIN, y + L::center(kDayH, gfx::ICON_PX_2X), om::wmo_icon(d.code), 2);
  const int tx = L::MARGIN + gfx::ICON_PX_2X + 16;
  char name[32], buf[64], sub[48];
  day_label(d, name, sizeof name);
  const int hl = pt.line_h(Font::LargeBold);
  const int tw = pt.line_h(Font::BodyBold) + 2 + pt.line_h(Font::Small);
  pt.text(tx, y + L::center(kDayH, tw), name, Font::BodyBold);
  if (d.pop > 0) snprintf(sub, sizeof sub, "%s \xC2\xB7 %d%%", om::wmo_label(d.code), d.pop);
  else snprintf(sub, sizeof sub, "%s", om::wmo_label(d.code));
  const int tr = L::RIGHT_X - 150;  // keep the text clear of the high / low column
  pt.fit(sub, Font::Small, tr - tx, buf, sizeof buf);
  pt.text(tx, y + L::center(kDayH, tw) + pt.line_h(Font::BodyBold) + 2, buf, Font::Small);
  snprintf(buf, sizeof buf, "%d/%d", d.hi, d.lo);
  // High / low, with the compact sunrise / sunset line beneath it.
  pt.text_right(L::RIGHT_X, y + 6, buf, Font::LargeBold);
  {
    char a[8], b[8];
    sun::hm(d.sunrise, a, sizeof a);
    sun::hm(d.sunset, b, sizeof b);
    const int gl = 14, sh = pt.line_h(Font::Small);
    const int w = gl + 2 + pt.text_width(a, Font::Small) + 8 + gl + 2 + pt.text_width(b, Font::Small);
    int cx = L::RIGHT_X - w;
    const int sy = y + 6 + hl + 2, gy = sy + (sh - gl) / 2;
    sun::draw_glyph(pt.target(), cx, gy, true, gl);
    cx += gl + 2;
    pt.text(cx, sy, a, Font::Small);
    cx += pt.text_width(a, Font::Small) + 8;
    sun::draw_glyph(pt.target(), cx, gy, false, gl);
    cx += gl + 2;
    pt.text(cx, sy, b, Font::Small);
  }
  (void)us;
  pt.target().fill(L::MARGIN, y + kDayH - L::RULE_H, L::CONTENT_W, L::RULE_H, gfx::Ink::Black);
}

void draw() {
  if (!g_ready) return;
  Painter pt(hal::display::fb());
  pt.target().clear();
  sysui::top_bar(pt, "Weather");
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int64_t now = now_s();
  char st[96] = "";
  if (g_busy) {
    sysui::draw_note(pt, r, "cloud", "Updating forecast", "Connecting...");
    g_busy_drawn = true;
  } else if (!hal::fs::mounted()) {
    sysui::draw_card_state(pt, r, sys::cardcheck::state());
  } else if (!g_have) {
    sysui::draw_note(pt, r, "cloud-sun", "No forecast yet", "Press OK to download it,", "or send one from Harbor.");
  } else {
    const om::Weather w = om::convert(g_w, units_us());
    int y = r.y;
    if (om::stale(g_w, now)) {
      draw_banner(pt, y, now);
      y += L::STATUS_LINE_H;
    }
    y = draw_today(pt, y + 14, w);
    y += sysui::draw_section(pt, y, "Forecast");
    for (int i = g_top; i < w.n && i < g_top + kPerPage; i++) {
      draw_day_row(pt, y, w.days[i], w.us);
      y += kDayH;
    }
    char age[40] = "";
    if (g_w.fetched > 0 && now > 0) {
      char a[32];
      timeutil::format_age(now, g_w.fetched, a, sizeof a);
      snprintf(age, sizeof age, " \xC2\xB7 updated %s", a);
    }
    const int last = g_top + kPerPage < w.n ? g_top + kPerPage : w.n;
    snprintf(st, sizeof st, "days %d-%d of %d%s", g_top + 1, last, w.n, age);
  }
  if (g_msg[0]) snprintf(st, sizeof st, "%s", g_msg);
  pt.status_line(st);
  const bool scroll = !g_busy && max_top() > 0;  // earlier/later only when there is something to scroll
  sysui::hint_bar(pt, g_busy ? "" : "home", g_busy ? "" : "refresh", scroll ? "earlier" : "", scroll ? "later" : "");
}

}  // namespace

bool weather_loaded() { return g_have; }
int weather_top() { return g_top; }
int weather_visible() { return g_have ? (g_w.n - g_top < kPerPage ? g_w.n - g_top : kPerPage) : 0; }
bool weather_busy() { return g_busy; }
bool weather_stale() { return g_have && om::stale(g_w, now_s()); }
const char* weather_message() { return g_msg; }
void weather_reset() {
  g_have = false;
  g_w = om::Weather();
  g_top = 0;
  g_ready = false;
  g_busy = false;
  g_busy_drawn = false;
  g_msg[0] = 0;
}

const ui::Screen weather_screen = {enter, key, tick, draw, leave};

}  // namespace shell
}  // namespace apps
