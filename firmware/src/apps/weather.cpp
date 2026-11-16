// Weather (plan 3.2, Phase 7 task 7C; several cities and the moon: Phase 9.7). Up to five cities (net/cities.h, five
// built in): Left / Right page between them (top bar "2/5 - Delhi"), Prev / Next scroll the days, OK refreshes the
// city on screen, hold OK opens the Cities menu (Add city: keyboard -> Open-Meteo search -> pick a result; Remove city,
// with a confirm; Move to first). The moon phase (sys/moon, computed from the date, no network) sits beside the sun and
// AQI lines. Below that: today's temperature in the big blocky digits with a 48 px icon, then the daily
// rows (icon, weekday, condition, high / low), four at a time. Reads /data/weather.json (whatever wrote it: a refresh
// here or a Harbor push), so it works with Wi-Fi off. OK refreshes over Wi-Fi: it looks the city up first when the
// settings key weather.city names one that /data/place.json does not (Open-Meteo, no API key). Past 12 h the forecast
// gets a banner. Units come from settings key weather.units ("metric" default, or "us"); numbers stored in the other
// units are converted for display. Today also shows sunrise / sunset (clock.24h applies) and air quality (settings key weather.aqi: us | in | eu); each day
// row shows its sunrise / sunset. Missing data (older weather.json) shows "-". Status line: "days 1-4 of 6 - updated N min ago". Portable.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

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
#include "apps/mooninfo.h"
#include "net/airquality.h"
#include "net/cities.h"
#include "net/openmeteo.h"
#include "sys/moon.h"
#include "ui/widgets.h"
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
int weather_city_index();   // city on screen (0-based)
int weather_city_count();
int weather_phase();        // 0 weather, 1 menu, 2 confirm remove, 3 type a name, 4 pick a result
int weather_hits();

namespace {

namespace om = net::openmeteo;
namespace aqm = net::airquality;
namespace sun = apps::suninfo;
namespace mooninfo = apps::mooninfo;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

constexpr int kPerPage = 4;
constexpr int kDayH = 76;      // one daily row
constexpr int kTempScale = 14; // 98 px digits

enum class Phase : uint8_t { View, Menu, Confirm, Entry, Pick };
enum class Job : uint8_t { Refresh, Search };

om::Weather g_w;
// The city list and the search results (about 1.4 KB) live on the heap while the screen is open, to keep static DRAM down.
struct Heap {
  om::CityList cl;
  om::Hit hit[om::kMaxHits];
};
Heap* g_h = nullptr;
Heap& H() {
  if (!g_h) g_h = new Heap();
  return *g_h;
}
void drop_heap() {
  delete g_h;
  g_h = nullptr;
}
int g_cur = 0;
bool g_have = false;
int g_top = 0;
bool g_ready = false;
bool g_busy = false, g_busy_drawn = false;
Phase g_ph = Phase::View;
Job g_job = Job::Refresh;
char g_msg[64];
ui::Dialog g_dlg;
char g_dlg_name[48] = "";
const char* const kMenuOpts[4] = {"Add city", "Remove city", "Move to first", "Cancel"};
const char* const kConfirmOpts[2] = {"Remove", "Cancel"};
char g_query[48] = "";
int g_nhit = 0, g_hsel = 0;
ui::Keyboard& kb() { return ui::shared_keyboard(); }

bool units_us() {
  char u[16];
  sys::settings::get_str("weather.units", u, sizeof u);
  return !strcmp(u, "us");
}
int64_t now_s() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }
void set_msg(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m ? m : ""); }

void load() {
  g_have = hal::fs::mounted() && om::load_weather_for(H().cl.c[g_cur], g_w) && g_w.n > 0;
  if (!g_have || g_top > g_w.n - kPerPage) g_top = 0;
}

void select_city(int i) {
  if (i < 0 || i >= H().cl.n) return;
  g_cur = i;
  om::set_current_index(i);
  g_top = 0;
  g_msg[0] = 0;
  load();
}

void enter() {
  g_ready = true;
  g_busy = false;
  g_ph = Phase::View;
  g_top = 0;
  g_msg[0] = 0;
  om::load_cities(H().cl);
  g_cur = om::current_index(H().cl);
  load();
  mark_dirty();
}
void leave() {
  g_ready = false;
  g_busy = false;
  g_ph = Phase::View;
  drop_heap();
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

bool city_known(const char* want) {
  for (int i = 0; i < H().cl.n; i++)
    if (!strcasecmp(H().cl.c[i].q, want) || !strcasecmp(H().cl.c[i].name, want)) return true;
  return false;
}

void run_refresh() {
  if (!hal::fs::mounted()) {
    set_msg("Insert a card to save the forecast");
    return;
  }
  // settings weather.city (typed in Harbor or an old install): a name that is not in the list replaces the city on screen.
  char want[48];
  sys::settings::get_str("weather.city", want, sizeof want);
  const bool need_search = want[0] && !city_known(want);
  char why[64] = "";
  if (!radio_ready(why, sizeof why)) {
    set_msg(why);
    return;
  }
  om::Err e = om::Err::Ok;
  if (need_search) {
    om::Place found;
    e = om::search_city(want, found);
    if (e == om::Err::Ok) {
      om::drop_cache(H().cl.c[g_cur]);
      H().cl.c[g_cur] = found;
      om::save_cities(H().cl);
    }
  }
  if (e == om::Err::Ok) {
    om::persist(H().cl);
    om::Weather w;
    e = om::refresh(H().cl.c[g_cur], units_us(), w);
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

void run_search() {
  g_nhit = 0;
  g_hsel = 0;
  char why[64] = "";
  if (!radio_ready(why, sizeof why)) {
    set_msg(why);
    return;
  }
  const om::Err e = om::search_cities(g_query, H().hit, om::kMaxHits, &g_nhit);
  sys::radio::wifi_release();
  if (e == om::Err::NotFound) {
    snprintf(g_msg, sizeof g_msg, "No city found for \"%.30s\"", g_query);
  } else if (e != om::Err::Ok) {
    set_msg(om::message(e));
  } else {
    set_msg("");
    g_ph = Phase::Pick;
  }
}

void tick() {
  if (!g_busy || !g_busy_drawn) return;  // the busy frame must be on screen first
  g_busy = false;
  if (g_job == Job::Search) run_search();
  else run_refresh();
  mark_dirty();
}

int max_top() { return g_have && g_w.n > kPerPage ? g_w.n - kPerPage : 0; }

void open_menu() {
  snprintf(g_dlg_name, sizeof g_dlg_name, "%s", H().cl.c[g_cur].name);
  g_dlg.open("Cities", g_dlg_name, kMenuOpts, 4, 3);  // Cancel is the default
  g_ph = Phase::Menu;
}

void start_job(Job j) {
  g_job = j;
  g_busy = true;
  g_busy_drawn = false;
  g_msg[0] = 0;
}

void open_add() {
  if (!hal::fs::mounted()) {
    set_msg("Insert a card to save cities");
    return;
  }
  if (H().cl.n >= om::kMaxCities) {
    set_msg(om::list_message(om::ListErr::Full));
    return;
  }
  kb() = ui::Keyboard();
  kb().open("City name", "", 40, false);
  g_ph = Phase::Entry;
}

void menu_choice(int idx) {
  g_ph = Phase::View;
  g_msg[0] = 0;
  if (idx == 0) {
    open_add();
  } else if (idx == 1) {
    if (!hal::fs::mounted()) set_msg("Insert a card to save cities");
    else if (H().cl.n <= 1) set_msg(om::list_message(om::ListErr::Last));
    else {
      g_dlg.open("Remove city?", g_dlg_name, kConfirmOpts, 2, 1);  // Cancel is the default
      g_ph = Phase::Confirm;
    }
  } else if (idx == 2) {
    if (!hal::fs::mounted()) set_msg("Insert a card to save cities");
    else if (g_cur == 0) set_msg("Already the first city");
    else {
      om::persist(H().cl);
      int cur = g_cur;
      om::move_to_first(H().cl, g_cur, &cur);
      const bool ok = om::save_cities(H().cl);
      select_city(cur);
      set_msg(ok ? "Moved to first" : "Could not save the city list");
    }
  }
}

void confirm_remove() {
  const om::Place gone = H().cl.c[g_cur];
  int cur = g_cur;
  if (om::remove_city(H().cl, g_cur, &cur) != om::ListErr::Ok) return;
  om::drop_cache(gone);
  char want[48];
  sys::settings::get_str("weather.city", want, sizeof want);
  if (want[0] && (!strcasecmp(want, gone.q) || !strcasecmp(want, gone.name))) {
    sys::settings::set_str("weather.city", "");  // else the next refresh would add it again
    sys::settings::save();
  }
  const bool ok = om::save_cities(H().cl);
  select_city(cur);
  set_msg(ok ? "City removed" : "Could not save the city list");
}

void pick_hit() {
  if (g_hsel < 0 || g_hsel >= g_nhit) return;
  om::Place p = H().hit[g_hsel].place;
  snprintf(p.q, sizeof p.q, "%s", g_query);
  int cur = g_cur;
  const om::ListErr e = om::add_city(H().cl, p, &cur);
  g_ph = Phase::View;
  if (e != om::ListErr::Ok) {
    set_msg(om::list_message(e));
    return;
  }
  if (!om::save_cities(H().cl)) {
    om::remove_city(H().cl, H().cl.n - 1, &cur);
    set_msg("Could not save the city list");
    return;
  }
  select_city(cur);
  start_job(Job::Refresh);  // fetch its forecast right away
}

void key(input::Key k, bool held) {
  if (g_busy) return;
  switch (g_ph) {
    case Phase::Entry: {
      const ui::Keyboard::Result r = kb().key(k, held);
      if (r == ui::Keyboard::Result::Cancel) g_ph = Phase::Menu;
      else if (r == ui::Keyboard::Result::Submit) {
        snprintf(g_query, sizeof g_query, "%s", kb().text());
        // trim spaces
        size_t n = strlen(g_query);
        while (n && g_query[n - 1] == ' ') g_query[--n] = 0;
        if (n < 2) set_msg("Type at least two letters");
        else start_job(Job::Search);
        if (g_busy) g_ph = Phase::View;
      }
      mark_dirty();
      return;
    }
    case Phase::Menu: {
      if (held) return;
      const ui::Dialog::Result r = g_dlg.key(k);
      if (r.kind == ui::Dialog::Kind::Cancel) g_ph = Phase::View;
      else if (r.kind == ui::Dialog::Kind::Chosen) menu_choice(r.index);
      mark_dirty();
      return;
    }
    case Phase::Confirm: {
      if (held) return;
      const ui::Dialog::Result r = g_dlg.key(k);
      if (r.kind == ui::Dialog::Kind::Cancel) g_ph = Phase::View;
      else if (r.kind == ui::Dialog::Kind::Chosen) {
        g_ph = Phase::View;
        if (r.index == 0) confirm_remove();
      }
      mark_dirty();
      return;
    }
    case Phase::Pick: {
      if (held) return;
      if (k == input::Key::Back) g_ph = Phase::View;
      else if (k == input::Key::Ok) pick_hit();
      else if (k == input::Key::Left || k == input::Key::Prev) g_hsel = g_hsel == 0 ? g_nhit - 1 : g_hsel - 1;
      else if (k == input::Key::Right || k == input::Key::Next) g_hsel = g_hsel + 1 >= g_nhit ? 0 : g_hsel + 1;
      else return;
      mark_dirty();
      return;
    }
    case Phase::View: break;
  }
  if (held) {
    if (k == input::Key::Ok) {
      open_menu();
      mark_dirty();
    }
    return;
  }
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (k == input::Key::Ok) {
    start_job(Job::Refresh);
  } else if (k == input::Key::Left) {
    if (H().cl.n > 1) select_city(g_cur == 0 ? H().cl.n - 1 : g_cur - 1);
  } else if (k == input::Key::Right) {
    if (H().cl.n > 1) select_city(g_cur + 1 >= H().cl.n ? 0 : g_cur + 1);
  } else if (k == input::Key::Prev) {
    if (g_top > 0) g_top--;
  } else if (k == input::Key::Next) {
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

sys::moon::Info moon_today(const om::Weather& w) {
  const int64_t now = now_s();
  if (now > 0) return sys::moon::at(now);
  int y = 2026, m = 1, d = 1;  // clock not set: the forecast's own first day
  if (w.n > 0) sscanf(w.days[0].d, "%d-%d-%d", &y, &m, &d);
  return sys::moon::on_date(y, m, d);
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
  const int sun_y = y;
  sun::draw_line(pt, L::MARGIN, y, d, Font::Small, 18);
  y += pt.line_h(Font::Small) + 4;
  char aq[96], key[8];
  sys::settings::get_str("weather.aqi", key, sizeof key);
  aqm::format_line(w.aq, aqm::scale_from_key(key), aq, sizeof aq);
  pt.fit(aq, Font::Small, L::CONTENT_W, buf, sizeof buf);
  pt.text(L::MARGIN, y, buf, Font::Small);
  // Moon, computed from the date: icon at the right edge beside the sun and AQI lines, phase name and lit percent left of it on the sun line.
  {
    const int lh = pt.line_h(Font::Small);
    const sys::moon::Info m = moon_today(w);
    const int sz = 2 * lh + 4, my = sun_y;  // spans the sun and AQI lines (the AQI text stays well left of it)
    mooninfo::draw_icon(pt.target(), L::RIGHT_X - sz, my, sz, m.fraction);
    snprintf(buf, sizeof buf, "%s \xC2\xB7 %d%%", sys::moon::phase_name(m.phase), m.illum_pct);
    pt.text_right(L::RIGHT_X - sz - 8, sun_y, buf, Font::Small);
  }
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

void title_for(char* out, size_t cap) {
  if (H().cl.n > 1) snprintf(out, cap, "%d/%d \xC2\xB7 %s", g_cur + 1, H().cl.n, H().cl.c[g_cur].name);  // short: the bar has room for about 25 characters
  else snprintf(out, cap, "Weather \xC2\xB7 %s", H().cl.c[g_cur].name);
}

void draw_entry() {
  ui::Canvas c(hal::display::fb());
  kb().draw(c, ui::chrome::TOP_H, false);
  Painter p(hal::display::fb());
  sysui::top_bar(p, "Add city");
  sysui::hint_bar(p, "cancel", "type", "", "");
  if (g_msg[0]) p.text(L::MARGIN, L::TOP_H + L::PROMPT_MSG_TOP + 64, g_msg, Font::SmallBold);
}

void draw_pick() {
  Painter pt(hal::display::fb());
  pt.target().clear();
  sysui::top_bar(pt, "Pick a city");
  const ui::chrome::Rect r = Painter::content_rect(true);
  int y = r.y;
  for (int i = 0; i < g_nhit; i++) {
    sysui::Row row;
    row.label = H().hit[i].place.name;
    row.sub = H().hit[i].sub[0] ? H().hit[i].sub : nullptr;
    row.two_line = true;
    row.selected = i == g_hsel;
    row.rule = true;
    row.chevron = false;
    row.icon = "pin";
    y += sysui::draw_row(pt, y, row);
  }
  char st[48];
  snprintf(st, sizeof st, "%d result%s for \"%.24s\"", g_nhit, g_nhit == 1 ? "" : "s", g_query);
  pt.status_line(st);
  sysui::hint_bar(pt, "cancel", "add", "up", "down");
}

void draw() {
  if (!g_ready) return;
  if (g_ph == Phase::Entry && !g_busy) {
    draw_entry();
    return;
  }
  if (g_ph == Phase::Pick && !g_busy) {
    draw_pick();
    return;
  }
  Painter pt(hal::display::fb());
  pt.target().clear();
  char title[80];
  title_for(title, sizeof title);
  sysui::top_bar(pt, title);
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int64_t now = now_s();
  char st[96] = "";
  if (g_busy) {
    if (g_job == Job::Search) sysui::draw_note(pt, r, "cloud", "Searching", "Looking up the city...");
    else sysui::draw_note(pt, r, "cloud", "Updating forecast", "Connecting...");
    g_busy_drawn = true;
  } else if (!hal::fs::mounted()) {
    sysui::draw_card_state(pt, r, sys::cardcheck::state());
  } else if (!g_have) {
    sysui::draw_note(pt, r, "cloud-sun", "No forecast yet", "Press OK to download it,", "or hold OK for the city menu.");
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
      snprintf(age, sizeof age, " \xC2\xB7 %s", a);
    }
    const int last = g_top + kPerPage < w.n ? g_top + kPerPage : w.n;
    snprintf(st, sizeof st, "days %d-%d of %d%s \xC2\xB7 hold OK: menu", g_top + 1, last, w.n, age);
  }
  if (g_msg[0]) snprintf(st, sizeof st, "%s", g_msg);
  pt.status_line(st);
  const bool city = !g_busy && H().cl.n > 1;
  sysui::hint_bar(pt, g_busy ? "" : "home", g_busy ? "" : "refresh", city ? "prev city" : "", city ? "next city" : "");
  if (g_ph == Phase::Menu || g_ph == Phase::Confirm) {
    ui::Canvas c(hal::display::fb());
    g_dlg.draw(c);
  }
}

}  // namespace

bool weather_loaded() { return g_have; }
int weather_top() { return g_top; }
int weather_visible() { return g_have ? (g_w.n - g_top < kPerPage ? g_w.n - g_top : kPerPage) : 0; }
bool weather_busy() { return g_busy; }
bool weather_stale() { return g_have && om::stale(g_w, now_s()); }
const char* weather_message() { return g_msg; }
int weather_city_index() { return g_cur; }
int weather_city_count() { return H().cl.n; }
int weather_phase() { return (int)g_ph; }
int weather_hits() { return g_nhit; }
void weather_reset() {
  g_have = false;
  g_w = om::Weather();
  g_top = 0;
  g_ready = false;
  g_busy = false;
  g_busy_drawn = false;
  g_msg[0] = 0;
  drop_heap();
  g_cur = 0;
  g_ph = Phase::View;
  g_nhit = g_hsel = 0;
  g_query[0] = 0;
  g_dlg = ui::Dialog();
}

const ui::Screen weather_screen = {enter, key, tick, draw, leave};

}  // namespace shell
}  // namespace apps
