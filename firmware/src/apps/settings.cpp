// Settings (plan 2.6, 2.5): the knobs this phase has, as two-line rows (bold label, value under it) with icons on
// the Shipwright chrome, grouped General / Reading / System. Prev/Next (or Left/Right) move, Ok changes the value, Back
// returns. Reading keys (read by the reader): reader.font "mono"|"serif" (default serif), reader.spacing
// "normal"|"roomy" (default normal). Every change is saved at once (no card: kept in memory only). "Calibrate fast ink" opens the calibration.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "reader/pager.h"
#include "apps/settings.h"

#include "apps/shell.h"
#include "apps/connections.h"
#include "apps/news.h"
#include "apps/sysui.h"
#include "gfx/target.h"
#include "input/keys.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "hal/power.h"
#include "apps/wifi.h"
#include "sys/backup.h"
#include "sys/cardcheck.h"
#include "sys/crash.h"
#include "sys/quietwake.h"
#include "apps/update.h"
#include "sys/radio.h"
#include "sys/reset.h"
#include "sys/safemode.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "sys/tzdb.h"
#include "ui/widgets.h"
#include "version.h"

namespace apps {
namespace shell {

// The stored "tz" object: offset_min / next_change_unix / next_offset_min (Harbor's TIME sync writes these) plus, when a
// city was picked, "posix" (the TZ rule, daylight saving follows it) and "city". Harbor rewriting the three-field object
// drops the rule and the offsets take over. ponytail: hand-rolled search in the raw JSON, fine for the five-field
// object we write (city names and rules contain no quotes or backslashes); upgrade path is a JSON object reader.
timeutil::Tz load_tz() {
  timeutil::Tz tz;
  std::string raw;
  if (!sys::settings::get_raw("tz", raw)) return tz;
  auto num = [&](const char* key, int64_t def) {
    const size_t p = raw.find(key);
    if (p == std::string::npos) return def;
    const size_t colon = raw.find(':', p);
    return colon == std::string::npos ? def : (int64_t)strtoll(raw.c_str() + colon + 1, nullptr, 10);
  };
  auto str = [&](const char* key, char* out, size_t cap) {
    out[0] = 0;
    const size_t p = raw.find(key);
    if (p == std::string::npos) return;
    const size_t q1 = raw.find('"', p + strlen(key));
    if (q1 == std::string::npos) return;
    const size_t q2 = raw.find('"', q1 + 1);
    if (q2 == std::string::npos || q2 - q1 - 1 >= cap) return;
    memcpy(out, raw.c_str() + q1 + 1, q2 - q1 - 1);
    out[q2 - q1 - 1] = 0;
  };
  tz.offset_min = (int32_t)num("\"offset_min\"", 0);
  tz.next_change_unix = num("\"next_change_unix\"", 0);
  tz.next_offset_min = (int32_t)num("\"next_offset_min\"", 0);
  str("\"posix\"", tz.posix, sizeof tz.posix);
  str("\"city\"", tz.city, sizeof tz.city);
  return tz;
}

void store_tz(const timeutil::Tz& tz) {
  char buf[256];
  int n = snprintf(buf, sizeof buf, "{\"offset_min\":%ld,\"next_change_unix\":%lld,\"next_offset_min\":%ld", (long)tz.offset_min,
                   (long long)tz.next_change_unix, (long)tz.next_offset_min);
  if (tz.posix[0]) n += snprintf(buf + n, sizeof buf - (size_t)n, ",\"posix\":\"%s\",\"city\":\"%s\"", tz.posix, tz.city);
  snprintf(buf + n, sizeof buf - (size_t)n, "}");
  sys::settings::set_raw("tz", buf);
}

namespace {

// ---- Time page (Settings > Time): time zone by city, 12/24-hour, set the clock over Wi-Fi, week start, weather units ----
// Keys written here for other apps: cal.week_start (int 0 = Sunday, 1 = Monday, 6 = Saturday; default Sunday) and
// weather.units ("metric" | "us"; absent = metric).
enum TimeRow { kTimeTz, kTimeFmt, kTimeSync, kTimeWeek, kTimeUnits, kTimeAqi, kTimeRows };
char g_tvals[1][64];  // one slot: a row is formatted and drawn at once (DRAM, N6)
char g_sync_msg[40];  // result of the last "Set from internet" this visit
ui::ListView g_tlist;

void utc_text(int32_t m, char* v, size_t n) { snprintf(v, n, "UTC%c%02d:%02d", m < 0 ? '-' : '+', abs(m) / 60, abs(m) % 60); }
int64_t now_utc() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }
void tz_text(char* v, size_t n) {
  const timeutil::Tz tz = load_tz();
  char z[16];
  utc_text(timeutil::tz_offset_min(tz, now_utc()), z, sizeof z);
  if (tz.city[0]) snprintf(v, n, "%s, %s", tz.city, z);
  else snprintf(v, n, "%s (manual)", z);
}
// Short form for the Settings list: the city, or the offset for a manual zone.
void tz_short(char* v, size_t n) {
  const timeutil::Tz tz = load_tz();
  if (tz.city[0]) snprintf(v, n, "%s", tz.city);
  else utc_text(timeutil::tz_offset_min(tz, now_utc()), v, n);
}
void clock_text(char* v, size_t n) {
  if (!hal::clock::rtc_ok()) {
    snprintf(v, n, "--:--");
    return;
  }
  const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(load_tz(), hal::clock::now()));
  ui::chrome::format_clock(v, n, c.hour, c.minute, sys::settings::get_bool("clock.24h"));
}
void sync_now() {
  if (sys::radio::wifi_acquire() != sys::radio::Status::Ok) {
    snprintf(g_sync_msg, sizeof g_sync_msg, "Low memory");
    return;
  }
  if (!hal::net::joined() && !apps::wifi::autojoin()) {
    sys::radio::wifi_release();
    snprintf(g_sync_msg, sizeof g_sync_msg, "Join Wi-Fi first");
    return;
  }
  const timeutil::SyncResult r = timeutil::sync_ntp(8000);
  sys::radio::wifi_release();
  if (!r.ok) snprintf(g_sync_msg, sizeof g_sync_msg, "No answer, try again");
  else snprintf(g_sync_msg, sizeof g_sync_msg, "Clock set from the internet");
}
int week_start() {
  const int w = sys::settings::get_int("cal.week_start");
  return w == 1 || w == 6 ? w : 0;
}
bool units_us() {
  char u[8];
  sys::settings::get_str("weather.units", u, sizeof u);
  return !strcmp(u, "us");
}

// weather.aqi: "us" (default) | "in" (Indian CPCB, estimated from pollutant levels) | "eu"; 0 / 1 / 2 here.
int aqi_scale() {
  char u[8];
  sys::settings::get_str("weather.aqi", u, sizeof u);
  return !strcmp(u, "in") ? 1 : !strcmp(u, "eu") ? 2 : 0;
}

void time_row(int i, ui::ListView::Row* out) {
  static const char* const labels[kTimeRows] = {"Time zone", "Clock format", "Set from internet", "Week starts on", "Weather units", "Air quality scale"};
  out->label = labels[i];
  char* v = g_tvals[0];
  v[0] = 0;
  switch (i) {
    case kTimeTz: tz_text(v, sizeof g_tvals[0]); break;
    case kTimeFmt: snprintf(v, sizeof g_tvals[0], "%s", sys::settings::get_bool("clock.24h") ? "24-hour" : "12-hour"); break;
    case kTimeSync: snprintf(v, sizeof g_tvals[0], "%s", g_sync_msg[0] ? g_sync_msg : "Needs Wi-Fi"); break;
    case kTimeWeek: snprintf(v, sizeof g_tvals[0], "%s", week_start() == 1 ? "Monday" : week_start() == 6 ? "Saturday" : "Sunday"); break;
    case kTimeUnits: snprintf(v, sizeof g_tvals[0], "%s", units_us() ? "US (F, mph)" : "Metric (C, km/h)"); break;
    case kTimeAqi: snprintf(v, sizeof g_tvals[0], "%s", aqi_scale() == 1 ? "Indian (est.)" : aqi_scale() == 2 ? "European" : "US"); break;
    default: break;
  }
  out->value = v;
}
void time_enter() {
  g_sync_msg[0] = 0;
  g_tlist.set(kTimeRows, [](void*, int i, ui::ListView::Row* o) { time_row(i, o); }, nullptr);
  mark_dirty();
}
extern const ui::Screen tzpick_screen;
void time_key(input::Key k, bool held) {
  if (held) return;
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_tlist.key(k)) mark_dirty();
  if (k != input::Key::Ok) return;
  switch (g_tlist.selected()) {
    case kTimeTz: push(&tzpick_screen); return;
    case kTimeFmt: sys::settings::set_bool("clock.24h", !sys::settings::get_bool("clock.24h")); break;
    case kTimeSync: sync_now(); break;
    case kTimeWeek: sys::settings::set_int("cal.week_start", week_start() == 0 ? 1 : week_start() == 1 ? 6 : 0); break;
    case kTimeUnits: sys::settings::set_str("weather.units", units_us() ? "metric" : "us"); break;
    case kTimeAqi: sys::settings::set_str("weather.aqi", aqi_scale() == 0 ? "in" : aqi_scale() == 1 ? "eu" : "us"); break;
    default: return;
  }
  sys::settings::save();
  mark_dirty();
}
void time_draw() {
  using ui::chrome::Painter;
  static const char* const kIcons[kTimeRows] = {"globe", "clock", "wifi", "calendar", "cloud-sun", "cloud"};
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Time");
  int y = Painter::content_rect().y;
  char now[24];
  clock_text(now, sizeof now);
  char z[16], line[64];
  utc_text(timeutil::tz_offset_min(load_tz(), now_utc()), z, sizeof z);
  snprintf(line, sizeof line, "Now %s, %s", now, z);
  y = sysui::draw_para(p, ui::layout::MARGIN, y + ui::layout::INTRO_GAP, ui::layout::CONTENT_W, line) + ui::layout::INTRO_GAP;
  {
    const int32_t ls = sys::settings::get_int("clock.last_sync", 0);
    if (ls > 0) {
      char age[32], l2[64];
      timeutil::format_age(now_utc(), ls, age, sizeof age);
      snprintf(l2, sizeof l2, "Last synced %s", age);
      y = sysui::draw_para(p, ui::layout::MARGIN, y, ui::layout::CONTENT_W, l2) + ui::layout::INTRO_GAP;
    }
  }
  for (int i = 0; i < kTimeRows; i++) {
    ui::ListView::Row r;
    time_row(i, &r);
    sysui::Row sr;
    sr.icon = kIcons[i];
    sr.label = r.label;
    sr.sub = r.value;
    sr.two_line = true;
    sr.selected = i == g_tlist.selected();
    sr.chevron = i == kTimeTz;
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  sysui::hint_bar(p, "back", "change", "up", "down");
}
const ui::Screen time_screen = {time_enter, time_key, nullptr, time_draw, nullptr};

// ---- City picker (Settings > Time > Time zone): Search row (on-screen keyboard), Manual offset row, then the cities ----
// The list is every city (alphabetical) or the search matches. Ok on a city stores its POSIX rule, so daylight saving
// follows by itself; the manual row is the fallback (whole hours, no daylight saving).
constexpr int kPickFixed = 2;  // Search, Manual offset
uint16_t* g_pres = nullptr;  // PSRAM while the picker is open (DRAM, N6)
int g_pn = 0;
char g_pq[32];
bool g_pkb = false;
int g_pscroll = 0;
ui::ListView g_plist;
ui::Keyboard& g_pkeys_ref() { return ui::shared_keyboard(); }  // shared heap keyboard (8M DRAM move)

void pick_filter() {
  const size_t n = g_pres ? tzdb::search(g_pq, g_pres, tzdb::kCityMax) : 0;
  g_pn = (int)(n < tzdb::kCityMax ? n : tzdb::kCityMax);
  g_plist.set(kPickFixed + g_pn, [](void*, int, ui::ListView::Row*) {}, nullptr);
}
void pick_leave() {
  if (g_pres) hal::power::psram_free_block(g_pres);
  g_pres = nullptr;
}
void pick_enter() {
  if (!g_pres) g_pres = (uint16_t*)hal::power::psram_alloc(sizeof(uint16_t) * tzdb::kCityMax);
  g_pq[0] = 0;
  g_pkb = false;
  g_pscroll = 0;
  pick_filter();
  const timeutil::Tz tz = load_tz();
  const int cur = tz.city[0] ? tzdb::find(tz.city) : -1;
  int row = 0;  // the Search row, unless a city is set
  for (int i = 0; i < g_pn && cur >= 0; i++)
    if (g_pres[i] == cur) row = kPickFixed + i;
  g_plist.select(row);
  mark_dirty();
}
void pick_key(input::Key k, bool held) {
  if (g_pkb) {
    const ui::Keyboard::Result r = g_pkeys_ref().key(k, held);
    if (r == ui::Keyboard::Result::Cancel) {
      g_pkb = false;
    } else if (r == ui::Keyboard::Result::Submit) {
      snprintf(g_pq, sizeof g_pq, "%s", g_pkeys_ref().text());
      g_pkb = false;
      pick_filter();
      g_pscroll = 0;
      g_plist.select(g_pn ? kPickFixed : 0);
    }
    if (r != ui::Keyboard::Result::None) mark_dirty();
    return;
  }
  if (held) return;
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_plist.key(k)) mark_dirty();
  if (k != input::Key::Ok) return;
  const int sel = g_plist.selected();
  if (sel == 0) {
    g_pkeys_ref().open("", g_pq, sizeof g_pq - 1, false);
    g_pkb = true;
  } else if (sel == 1) {
    const timeutil::Tz tz = load_tz();
    const int32_t cur = timeutil::tz_offset_min(tz, now_utc());
    store_tz(timeutil::with_manual_offset(tz, timeutil::next_manual_offset_min(cur)));
    sys::settings::save();
  } else {
    const size_t c = g_pres[sel - kPickFixed];
    store_tz(timeutil::with_posix(load_tz(), tzdb::city_rule(c), tzdb::city_name(c), now_utc()));
    sys::settings::save();
    pop();
    return;
  }
  mark_dirty();
}
void pick_draw() {
  using ui::chrome::Painter;
  using ui::chrome::Font;
  Painter p(hal::display::fb());
  if (g_pkb) {
    ui::Canvas c(hal::display::fb());
    g_pkeys_ref().draw(c, ui::chrome::TOP_H, false);
    Painter kp(hal::display::fb());
    sysui::top_bar(kp, "Time zone");
    sysui::hint_bar(kp, "cancel", "type", "", "");
    kp.text(ui::layout::MARGIN, ui::layout::TOP_H + ui::layout::PROMPT_TOP, "Search city", Font::BodyBold);
    return;
  }
  p.target().clear();
  sysui::top_bar(p, "Time zone");
  const ui::chrome::Rect cr = Painter::content_rect();
  const int rows = cr.h / ui::layout::ROW1_H;
  const int sel = g_plist.selected();
  const int total = kPickFixed + g_pn;
  int first = g_pscroll;
  if (sel < first) first = sel;
  if (sel >= first + rows) first = sel - rows + 1;
  if (first < 0) first = 0;
  g_pscroll = first;
  const timeutil::Tz tz = load_tz();
  int y = cr.y;
  for (int i = first; i < total && i < first + rows; i++) {
    sysui::Row r;
    char lab[48], trail[16];
    r.selected = i == sel;
    r.rule = true;
    r.chevron = false;
    if (i == 0) {
      r.icon = "globe";
      snprintf(lab, sizeof lab, "%s%s", g_pq[0] ? "Search: " : "Search city...", g_pq);
    } else if (i == 1) {
      r.icon = "clock";
      snprintf(lab, sizeof lab, "Manual offset");
      utc_text(timeutil::tz_offset_min(tz, now_utc()), trail, sizeof trail);
      r.trail = trail;
    } else {
      const size_t c = g_pres[i - kPickFixed];
      snprintf(lab, sizeof lab, "%s", tzdb::city_name(c));
      int32_t m = 0;
      if (timeutil::posix_offset_min(tzdb::city_rule(c), now_utc() ? now_utc() : 1794571200, &m)) utc_text(m, trail, sizeof trail);
      else trail[0] = 0;
      r.trail = trail;
      r.pinned = tz.city[0] && !strcmp(tz.city, tzdb::city_name(c));
    }
    r.label = lab;
    y += sysui::draw_row(p, y, r);
  }
  if (g_pn == 0) {
    p.text(ui::layout::MARGIN, y + ui::layout::INTRO_GAP * 2, "No city matches. Try another spelling.", Font::Body);
  }
  sysui::hint_bar(p, "back", sel == 0 ? "search" : "pick", "up", "down");
}
const ui::Screen tzpick_screen = {pick_enter, pick_key, nullptr, pick_draw, pick_leave};

// ---- Check card (Settings > System): size, free space, file system, read/write test; the unified card states ----
struct CardPage {
  sys::cardcheck::State st = sys::cardcheck::State::Ok;
  sys::cardcheck::Info info{};
  bool info_ok = false;
  uint64_t free = 0;
  bool test_ok = false;
  const char* why = "";
  char vals[4][48];
} g_card;

void size_text(uint64_t b, char* out, size_t n) {
  if (b >= (1ull << 30)) snprintf(out, n, "%.1f GB", (double)b / (double)(1ull << 30));
  else snprintf(out, n, "%lu MB", (unsigned long)(b >> 20));
}
void card_run() {
  using namespace sys::cardcheck;
  g_card = CardPage();
  if (!hal::fs::mounted()) hal::fs::mount();  // a card inserted since boot gets one more chance
  g_card.st = state();
  if (g_card.st == State::NoCard || g_card.st == State::Unreadable) return;
  g_card.info_ok = platform_info(&g_card.info);
  g_card.free = free_bytes();
  g_card.test_ok = rw_test(&g_card.why);
  if (g_card.info_ok) size_text(g_card.info.total, g_card.vals[0], sizeof g_card.vals[0]);
  else snprintf(g_card.vals[0], sizeof g_card.vals[0], "unknown");
  size_text(g_card.free, g_card.vals[1], sizeof g_card.vals[1]);
  snprintf(g_card.vals[2], sizeof g_card.vals[2], "%s", g_card.info_ok ? g_card.info.fs : "unknown");
  if (g_card.test_ok) snprintf(g_card.vals[3], sizeof g_card.vals[3], "Passed");
  else snprintf(g_card.vals[3], sizeof g_card.vals[3], "Failed: %s", g_card.why);
}
void card_enter() {
  card_run();
  mark_dirty();
}
void card_key(input::Key k, bool held) {
  if (held) return;
  if (k == input::Key::Back) pop();
  else if (k == input::Key::Ok) {
    card_run();
    mark_dirty();
  }
}
void card_draw() {
  using ui::chrome::Painter;
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Check card");
  const ui::chrome::Rect cr = Painter::content_rect();
  using sys::cardcheck::State;
  if (g_card.st == State::NoCard || g_card.st == State::Unreadable) {
    sysui::draw_card_state(p, cr, g_card.st);
  } else {
    static const char* const labels[4] = {"Size", "Free space", "File system", "Read/write test"};
    int y = cr.y;
    for (int i = 0; i < 4; i++) {
      sysui::Row r;
      r.label = labels[i];
      r.sub = g_card.vals[i];
      r.two_line = true;
      r.chevron = false;
      r.rule = true;
      y += sysui::draw_row(p, y, r);
    }
    if (g_card.st == State::Full) {
      y = sysui::draw_para(p, ui::layout::MARGIN, y + ui::layout::INTRO_GAP, ui::layout::CONTENT_W, sys::cardcheck::title(g_card.st), ui::chrome::Font::BodyBold);
      sysui::draw_para(p, ui::layout::MARGIN, y, ui::layout::CONTENT_W, sys::cardcheck::hint(g_card.st));
    }
  }
  sysui::hint_bar(p, "back", "test again", "", "");
}
const ui::Screen card_screen = {card_enter, card_key, nullptr, card_draw, nullptr};

// ---- Crash reports (Settings > System): the newest five from /data/crash, Ok shows one ----
struct CrashBuf {  // PSRAM while the page is open (DRAM, N6)
  char names[sys::crash::kListMax][sys::crash::kNameCap];
  char title[sys::crash::kListMax][24];
  char head[sys::crash::kListMax][96];
  char text[640];
};
CrashBuf* g_cb = nullptr;
int g_cn = 0, g_csel = 0;
bool g_cdetail = false;

void crash_refresh() {
  if (!g_cb) {
    g_cn = 0;
    return;
  }
  g_cn = sys::crash::list_reports(g_cb->names, sys::crash::kListMax);
  for (int i = 0; i < g_cn; i++) {
    const char* n = g_cb->names[i];
    if (strlen(n) >= 15 && n[8] == '-' && strncmp(n, "00000000", 8) != 0)
      snprintf(g_cb->title[i], sizeof g_cb->title[i], "%.4s-%.2s-%.2s %.2s:%.2s:%.2s", n, n + 4, n + 6, n + 9, n + 11, n + 13);
    else snprintf(g_cb->title[i], sizeof g_cb->title[i], "Time unknown");
    if (!sys::crash::report_headline(n, g_cb->head[i], sizeof g_cb->head[i])) snprintf(g_cb->head[i], sizeof g_cb->head[i], "unreadable");
  }
  if (g_csel >= g_cn) g_csel = g_cn ? g_cn - 1 : 0;
}
void crash_leave() {
  if (g_cb) hal::power::psram_free_block(g_cb);
  g_cb = nullptr;
}
void crash_enter() {
  if (!g_cb) g_cb = (CrashBuf*)hal::power::psram_alloc(sizeof(CrashBuf));
  g_csel = 0;
  g_cdetail = false;
  crash_refresh();
  mark_dirty();
}
void crash_key(input::Key k, bool held) {
  if (held) return;
  if (k == input::Key::Back) {
    if (g_cdetail) g_cdetail = false;
    else pop();
    mark_dirty();
    return;
  }
  if (g_cdetail || g_cn == 0) return;
  if (k == input::Key::Prev || k == input::Key::Left) {
    g_csel = g_csel == 0 ? g_cn - 1 : g_csel - 1;
    mark_dirty();
  } else if (k == input::Key::Next || k == input::Key::Right) {
    g_csel = g_csel == g_cn - 1 ? 0 : g_csel + 1;
    mark_dirty();
  } else if (k == input::Key::Ok) {
    if (!sys::crash::read_report(g_cb->names[g_csel], g_cb->text, sizeof g_cb->text)) snprintf(g_cb->text, sizeof g_cb->text, "Report unreadable.");
    g_cdetail = true;
    mark_dirty();
  }
}
void crash_draw() {
  using ui::chrome::Painter;
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Crash reports");
  const ui::chrome::Rect cr = Painter::content_rect();
  if (g_cdetail) {
    int y = cr.y + ui::layout::INTRO_GAP;
    char* line = g_cb->text;
    while (*line) {
      char* nl = strchr(line, '\n');
      if (nl) *nl = 0;
      if (line[0]) y = sysui::draw_para(p, ui::layout::MARGIN, y, ui::layout::CONTENT_W, line, ui::chrome::Font::Small);
      if (!nl) break;
      *nl = '\n';
      line = nl + 1;
    }
    sysui::hint_bar(p, "back", "", "", "");
    return;
  }
  if (g_cn == 0) {
    sysui::draw_note(p, cr, "info", "No crash reports", "The device has not crashed since the last reset.",
                     "A crash leaves a short report here after the next start.");
    sysui::hint_bar(p, "back", "", "", "");
    return;
  }
  int y = cr.y;
  for (int i = 0; i < g_cn; i++) {
    sysui::Row r;
    r.icon = "info";
    r.label = g_cb->title[i];
    r.sub = g_cb->head[i];
    r.two_line = true;
    r.selected = i == g_csel;
    r.chevron = false;
    r.rule = true;
    y += sysui::draw_row(p, y, r);
  }
  sysui::hint_bar(p, "back", "open", "up", "down");
}
const ui::Screen crash_screen = {crash_enter, crash_key, nullptr, crash_draw, crash_leave};

// ---- Reset (Settings > System): "Reset settings" and "Erase everything", each behind a confirm dialog ----
enum class RStage : uint8_t { Choose, Confirm, Done };
RStage g_rstage = RStage::Choose;
sys::reset::Kind g_rkind = sys::reset::Kind::Settings;
ui::ListView g_rlist;
ui::Dialog g_rdlg;

void reset_row(void*, int i, ui::ListView::Row* o) {
  o->label = i == 0 ? "Reset settings" : "Erase everything";
  o->value = i == 0 ? "Keeps Wi-Fi networks and accounts" : "Also forgets Wi-Fi networks and accounts";
}
void reset_enter() {
  g_rstage = RStage::Choose;
  g_rlist.set(2, reset_row, nullptr);
  mark_dirty();
}
void reset_key(input::Key k, bool held) {
  if (held) return;
  if (g_rstage == RStage::Done) return;  // the restart is under way
  if (g_rstage == RStage::Confirm) {
    const ui::Dialog::Result r = g_rdlg.key(k);
    if (r.kind == ui::Dialog::Kind::None) return;
    if (r.kind == ui::Dialog::Kind::Chosen && r.index == 1) {
      sys::reset::perform(g_rkind);
      g_rstage = RStage::Done;
    } else {
      g_rstage = RStage::Choose;
    }
    mark_dirty();
    return;
  }
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_rlist.key(k)) mark_dirty();
  if (k == input::Key::Ok) {
    static const char* const kOpts[2] = {"Cancel", "Reset"};
    g_rkind = g_rlist.selected() == 0 ? sys::reset::Kind::Settings : sys::reset::Kind::Everything;
    if (g_rkind == sys::reset::Kind::Settings)
      g_rdlg.open("Reset settings?", "Settings go back to their defaults. Wi-Fi networks and accounts are kept. The device restarts.",
                  kOpts, 2, 0);
    else
      g_rdlg.open("Erase everything?", "Settings, saved Wi-Fi networks and accounts are deleted. Books and ships stay. The device restarts.",
                  kOpts, 2, 0);
    g_rstage = RStage::Confirm;
    mark_dirty();
  }
}
void reset_draw() {
  using ui::chrome::Painter;
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Reset");
  const ui::chrome::Rect cr = Painter::content_rect();
  if (g_rstage == RStage::Done) {
    sysui::draw_note(p, cr, "gear", "Restarting", "The device restarts now.");
    return;
  }
  int y = cr.y;
  y = sysui::draw_para(p, ui::layout::MARGIN, y + ui::layout::INTRO_GAP, ui::layout::CONTENT_W,
                       "Books and ships on the card are never touched.") + ui::layout::INTRO_GAP;
  for (int i = 0; i < 2; i++) {
    ui::ListView::Row r;
    reset_row(nullptr, i, &r);
    sysui::Row sr;
    sr.icon = "gear";
    sr.label = r.label;
    sr.sub = r.value;
    sr.two_line = true;
    sr.selected = i == g_rlist.selected();
    sr.chevron = false;
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  sysui::hint_bar(p, "back", "choose", "up", "down");
  if (g_rstage == RStage::Confirm) {
    ui::Canvas c(hal::display::fb());
    g_rdlg.draw(c);
  }
}
const ui::Screen reset_screen = {reset_enter, reset_key, nullptr, reset_draw, nullptr};

// ---- Backup & restore (Settings > System): settings to a file on the card and back (sys/backup.h) ----
// Wi-Fi networks and accounts are never part of a backup. Restore merges the file into the settings, then restarts.
char g_bmsg[48];  // result of the last "Back up" this visit
char g_bvals[1][64];
int g_bcount = 0;
ui::ListView g_blist;

void backup_stamp_text(const char* name, char* out, size_t cap) {  // settings-YYYYMMDD-HHMM.json
  const char* d = name + 9;
  if (!strncmp(d, "00000000", 8)) snprintf(out, cap, "Time unknown");
  else snprintf(out, cap, "%.4s-%.2s-%.2s %.2s:%.2s", d, d + 4, d + 6, d + 9, d + 11);
}
char g_bnewest[24];  // title of the newest backup (valid when g_bcount > 0)
void backup_count() {
  char all[sys::backup::kListMax][sys::backup::kNameCap];
  g_bcount = sys::backup::list(all, sys::backup::kListMax);
  if (g_bcount) backup_stamp_text(all[0], g_bnewest, sizeof g_bnewest);
}
void backup_row(void*, int i, ui::ListView::Row* o) {
  o->label = i == 0 ? "Back up settings to card" : "Restore from card";
  char* v = g_bvals[0];
  if (i == 0) {
    snprintf(v, sizeof g_bvals[0], "%s", g_bmsg[0] ? g_bmsg : "Writes a file to the card");
  } else if (!hal::fs::mounted()) {
    snprintf(v, sizeof g_bvals[0], "Needs the SD card");
  } else if (g_bcount == 0) {
    snprintf(v, sizeof g_bvals[0], "No backups yet");
  } else {
    if (g_bcount == 1) snprintf(v, sizeof g_bvals[0], "1 backup, from %s", g_bnewest);
    else snprintf(v, sizeof g_bvals[0], "%d backups, newest %s", g_bcount, g_bnewest);
  }
  o->value = v;
}
void backup_enter() {
  g_bmsg[0] = 0;
  backup_count();
  g_blist.set(2, backup_row, nullptr);
  mark_dirty();
}
void backup_do() {
  if (!hal::fs::mounted()) {
    snprintf(g_bmsg, sizeof g_bmsg, "Insert the SD card");
    return;
  }
  const int64_t local = hal::clock::rtc_ok() ? timeutil::local_time(load_tz(), hal::clock::now()) : 0;
  char name[sys::backup::kNameCap];
  if (!sys::backup::create(local, name, sizeof name)) {
    snprintf(g_bmsg, sizeof g_bmsg, "Could not write the file");
    return;
  }
  char t[24];
  backup_stamp_text(name, t, sizeof t);
  snprintf(g_bmsg, sizeof g_bmsg, "Saved %s", t);
  backup_count();
}

// The list of backups and the confirm / restart / failure stages.
enum class BStage : uint8_t { List, Confirm, Done, Failed };
BStage g_bstage = BStage::List;
struct BackupBuf {  // PSRAM while the restore list is open (DRAM, N6)
  char names[sys::backup::kListMax][sys::backup::kNameCap];
  char title[sys::backup::kListMax][24];
};
BackupBuf* g_bb = nullptr;
int g_bn = 0;
ui::ListView g_bflist;
ui::Dialog g_bdlg;
sys::backup::Err g_berr = sys::backup::Err::Ok;

const char* backup_reason(sys::backup::Err e) {
  using sys::backup::Err;
  switch (e) {
    case Err::NotJson: return "The file is damaged.";
    case Err::TooLarge: return "The file is too large.";
    case Err::BadSchema: return "This is not a Shipwright settings file.";
    case Err::UnknownKey: return "It names settings this version does not know.";
    case Err::BadValue: return "A value in it is out of range.";
    default: return "The file could not be read from the card.";
  }
}
void brow(void*, int i, ui::ListView::Row* o) {
  o->label = g_bb->title[i];
  o->value = g_bb->names[i];
}
void brestore_leave() {
  if (g_bb) hal::power::psram_free_block(g_bb);
  g_bb = nullptr;
}
void brestore_enter() {
  g_bstage = BStage::List;
  if (!g_bb) g_bb = (BackupBuf*)hal::power::psram_alloc(sizeof(BackupBuf));
  g_bn = g_bb ? sys::backup::list(g_bb->names, sys::backup::kListMax) : 0;
  for (int i = 0; i < g_bn; i++) backup_stamp_text(g_bb->names[i], g_bb->title[i], sizeof g_bb->title[i]);
  g_bflist.set(g_bn, brow, nullptr);
  mark_dirty();
}
void brestore_key(input::Key k, bool held) {
  if (held) return;
  if (g_bstage == BStage::Done) return;  // the restart is under way
  if (g_bstage == BStage::Failed) {
    if (k == input::Key::Back || k == input::Key::Ok) {
      g_bstage = BStage::List;
      mark_dirty();
    }
    return;
  }
  if (g_bstage == BStage::Confirm) {
    const ui::Dialog::Result r = g_bdlg.key(k);
    if (r.kind == ui::Dialog::Kind::None) return;
    g_bstage = BStage::List;
    if (r.kind == ui::Dialog::Kind::Chosen && r.index == 1) {
      g_berr = sys::backup::restore(g_bb->names[g_bflist.selected()]);
      if (g_berr == sys::backup::Err::Ok) {
        sys::reset::request_restart();  // the new values are read at start-up
        g_bstage = BStage::Done;
      } else {
        g_bstage = BStage::Failed;
      }
    }
    mark_dirty();
    return;
  }
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_bflist.key(k)) mark_dirty();
  if (k == input::Key::Ok && g_bn > 0) {
    static const char* const kOpts[2] = {"Cancel", "Restore"};
    g_bdlg.open("Restore settings?",
                "These settings are applied over the current ones. Wi-Fi networks and accounts are kept. The device restarts.", kOpts, 2, 0);
    g_bstage = BStage::Confirm;
    mark_dirty();
  }
}
void brestore_draw() {
  using ui::chrome::Painter;
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Restore settings");
  const ui::chrome::Rect cr = Painter::content_rect();
  if (g_bstage == BStage::Done) {
    sysui::draw_note(p, cr, "gear", "Restarting", "The settings are restored.", "The device restarts now.");
    return;
  }
  if (g_bstage == BStage::Failed) {
    sysui::draw_note(p, cr, "info", "Could not restore", backup_reason(g_berr), "Nothing was changed.");
    sysui::hint_bar(p, "back", "", "", "");
    return;
  }
  int y = cr.y;
  for (int i = 0; i < g_bn; i++) {
    ui::ListView::Row r;
    brow(nullptr, i, &r);
    sysui::Row sr;
    sr.icon = "folder";
    sr.label = r.label;
    sr.sub = r.value;
    sr.two_line = true;
    sr.selected = i == g_bflist.selected();
    sr.chevron = false;
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  sysui::hint_bar(p, "back", "restore", "up", "down");
  if (g_bstage == BStage::Confirm) {
    ui::Canvas c(hal::display::fb());
    g_bdlg.draw(c);
  }
}
const ui::Screen brestore_screen = {brestore_enter, brestore_key, nullptr, brestore_draw, brestore_leave};

void backup_key(input::Key k, bool held) {
  if (held) return;
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_blist.key(k)) mark_dirty();
  if (k != input::Key::Ok) return;
  if (g_blist.selected() == 0) {
    backup_do();
  } else if (hal::fs::mounted() && g_bcount > 0) {
    push(&brestore_screen);
    return;
  }
  mark_dirty();
}
void backup_draw() {
  using ui::chrome::Painter;
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Backup & restore");
  int y = Painter::content_rect().y;
  y = sysui::draw_para(p, ui::layout::MARGIN, y + ui::layout::INTRO_GAP, ui::layout::CONTENT_W,
                       "Wi-Fi networks and accounts are never saved.") + ui::layout::INTRO_GAP;
  static const char* const kIcons[2] = {"folder", "library"};
  for (int i = 0; i < 2; i++) {
    ui::ListView::Row r;
    backup_row(nullptr, i, &r);
    sysui::Row sr;
    sr.icon = kIcons[i];
    sr.label = r.label;
    sr.sub = r.value;
    sr.two_line = true;
    sr.selected = i == g_blist.selected();
    sr.chevron = i == 1;
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  sysui::hint_bar(p, "back", "choose", "up", "down");
}
const ui::Screen backup_screen = {backup_enter, backup_key, nullptr, backup_draw, nullptr};

// ---- Quiet hours page (Settings > Lock screen > Quiet hours): on/off and the start and end times ----
// Keys: lock.quiet (bool, sys/quietwake.h), lock.qfrom and lock.qto (minutes after midnight, local time; default 23:00 and
// 07:00). The sleep-time refresh skips fetches between the two times (N4 reads the same keys). Ok on a time opens its
// picker: Left/Right move it 15 minutes, Prev/Next an hour (wrapping), Ok sets it, Back cancels.
constexpr int kQuietFromDef = 23 * 60, kQuietToDef = 7 * 60, kQuietStep = 15;
enum QuietRow { kQuietOn, kQuietFrom, kQuietTo, kQuietRows };
ui::ListView g_qlist;
int g_qedit = -1;  // kQuietFrom / kQuietTo while its picker is open
int g_qval = 0;    // the picker's minutes after midnight

int quiet_minutes(int row) {
  const int v = sys::settings::get_int(row == kQuietFrom ? "lock.qfrom" : "lock.qto", row == kQuietFrom ? kQuietFromDef : kQuietToDef);
  return v >= 0 && v < 24 * 60 ? v : (row == kQuietFrom ? kQuietFromDef : kQuietToDef);
}
void time_text(int m, char* v, size_t n) {
  ui::chrome::format_clock(v, n, m / 60, m % 60, sys::settings::get_bool("clock.24h"));
}
void quiet_summary(char* v, size_t n) {  // "On, 23:00 to 07:00" or "Off"
  if (!sys::quietwake::quiet_hours_enabled()) {
    snprintf(v, n, "Off");
    return;
  }
  char a[16], b[16];
  time_text(quiet_minutes(kQuietFrom), a, sizeof a);
  time_text(quiet_minutes(kQuietTo), b, sizeof b);
  snprintf(v, n, "On, %s to %s", a, b);
}
void quiet_value(int row, char* v, size_t n) {
  char t[16];
  switch (row) {
    case kQuietOn: snprintf(v, n, "%s", sys::quietwake::quiet_hours_enabled() ? "On" : "Off"); break;
    default:
      time_text(g_qedit == row ? g_qval : quiet_minutes(row), t, sizeof t);
      if (g_qedit == row) snprintf(v, n, "< %s >", t);
      else snprintf(v, n, "%s", t);
      break;
  }
}
void quiet_enter() {
  g_qedit = -1;
  g_qlist.set(kQuietRows, [](void*, int, ui::ListView::Row*) {}, nullptr);
  mark_dirty();
}
void quiet_key(input::Key k, bool held) {
  if (held) return;
  if (g_qedit >= 0) {  // the picker
    switch (k) {
      case input::Key::Back: g_qedit = -1; break;
      case input::Key::Left: g_qval = (g_qval + 24 * 60 - kQuietStep) % (24 * 60); break;
      case input::Key::Right: g_qval = (g_qval + kQuietStep) % (24 * 60); break;
      case input::Key::Prev: g_qval = (g_qval + 24 * 60 - 60) % (24 * 60); break;
      case input::Key::Next: g_qval = (g_qval + 60) % (24 * 60); break;
      case input::Key::Ok:
        sys::settings::set_int(g_qedit == kQuietFrom ? "lock.qfrom" : "lock.qto", g_qval);
        sys::settings::save();
        g_qedit = -1;
        break;
      default: return;
    }
    mark_dirty();
    return;
  }
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_qlist.key(k)) mark_dirty();
  if (k != input::Key::Ok) return;
  const int sel = g_qlist.selected();
  if (sel == kQuietOn) {
    sys::quietwake::set_quiet_hours(!sys::quietwake::quiet_hours_enabled());
    sys::settings::save();
  } else {
    g_qedit = sel;
    g_qval = quiet_minutes(sel);
  }
  mark_dirty();
}
void quiet_draw() {
  using ui::chrome::Painter;
  static const char* const kLabels[kQuietRows] = {"Quiet hours", "Starts at", "Ends at"};
  static const char* const kIcons[kQuietRows] = {"bell", "moon", "sun"};
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Quiet hours");
  int y = Painter::content_rect().y;
  y = sysui::draw_para(p, ui::layout::MARGIN, y + ui::layout::INTRO_GAP, ui::layout::CONTENT_W,
                       "No lock screen updates between these times, so the device does not wake in the night.") +
      ui::layout::INTRO_GAP;
  for (int i = 0; i < kQuietRows; i++) {
    char v[32];
    quiet_value(i, v, sizeof v);
    sysui::Row sr;
    sr.icon = kIcons[i];
    sr.label = kLabels[i];
    sr.sub = v;
    sr.two_line = true;
    sr.selected = i == g_qlist.selected();
    sr.chevron = false;
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  if (g_qedit >= 0) sysui::hint_bar(p, "cancel", "set", "-15 min", "+15 min");
  else sysui::hint_bar(p, "back", g_qlist.selected() == kQuietOn ? "toggle" : "change", "up", "down");
}
const ui::Screen quiet_screen = {quiet_enter, quiet_key, nullptr, quiet_draw, nullptr};

// ---- Lock screen page (Settings > Lock screen): what the sleep screen shows, how often live pages refresh ----
// Keys: lock.mode, lock.every, lock.quiet (sys/quietwake.h). Ship art is the original sleep screen and the default.
enum LockRow { kLockMode, kLockEvery, kLockQuiet, kLockRows };
char g_lvals[1][48];
ui::ListView g_llist;

void lock_row(int i, ui::ListView::Row* out) {
  namespace Q = sys::quietwake;
  static const char* const labels[kLockRows] = {"Show on lock screen", "Update every", "Quiet hours"};
  out->label = labels[i];
  char* v = g_lvals[0];
  v[0] = 0;
  const Q::Mode m = Q::mode();
  switch (i) {
    case kLockMode: snprintf(v, sizeof g_lvals[0], "%s", Q::mode_label(m)); break;
    case kLockEvery:
      if (!Q::is_timed(m)) snprintf(v, sizeof g_lvals[0], "Not needed for this page");
      else Q::every_text(m, Q::every_setting(), v, sizeof g_lvals[0]);
      break;
    case kLockQuiet:
      quiet_summary(v, sizeof g_lvals[0]);
      break;
    default: break;
  }
  out->value = v;
}
void lock_enter() {
  g_llist.set(kLockRows, [](void*, int i, ui::ListView::Row* o) { lock_row(i, o); }, nullptr);
  mark_dirty();
}
void lock_key(input::Key k, bool held) {
  namespace Q = sys::quietwake;
  if (held) return;
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_llist.key(k)) mark_dirty();
  if (k != input::Key::Ok) return;
  switch (g_llist.selected()) {
    case kLockMode: Q::set_mode(Q::next_mode(Q::mode())); break;
    case kLockEvery:
      if (!Q::is_timed(Q::mode())) return;
      Q::set_every(Q::next_every(Q::mode(), Q::every_setting()));
      break;
    case kLockQuiet: push(&quiet_screen); return;
    default: return;
  }
  sys::settings::save();
  mark_dirty();
}
void lock_draw() {
  using ui::chrome::Painter;
  static const char* const kIcons[kLockRows] = {"moon", "clock", "bell"};
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Lock screen");
  int y = Painter::content_rect().y;
  y = sysui::draw_para(p, ui::layout::MARGIN, y + ui::layout::INTRO_GAP, ui::layout::CONTENT_W,
                       "Shown while the device sleeps. Live pages update by themselves in sleep, on saved Wi-Fi.") +
      ui::layout::INTRO_GAP;
  for (int i = 0; i < kLockRows; i++) {
    ui::ListView::Row r;
    lock_row(i, &r);
    sysui::Row sr;
    sr.icon = kIcons[i];
    sr.label = r.label;
    sr.sub = r.value;
    sr.two_line = true;
    sr.selected = i == g_llist.selected();
    sr.chevron = i == kLockQuiet;  // opens its own page
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  sysui::hint_bar(p, "back", g_llist.selected() == kLockQuiet ? "open" : "change", "up", "down");
}
const ui::Screen lock_page_screen = {lock_enter, lock_key, nullptr, lock_draw, nullptr};

constexpr int kIdleSteps[4] = {2, 5, 10, 30};  // minutes (plan 2.6)
constexpr int kCleanSteps[4] = {4, 8, 16, 30};

enum Row { kTime, kIdle, kUsb, kClean, kFast, kInvert, kLayout, kFont, kSpacing, kTextSize, kDiag, kCard, kCrash, kSafe, kReset, kAbout, kBackup, kConnections, kNewsFeeds, kLock, kUpdate, kWifiOn, kFrequent, kRows };  // kFrequent last: no earlier row moves

char g_vals[1][48];
ui::ListView g_list;  // selection only; the rows are drawn from a display list
bool g_active = false;
int g_scroll = 0;  // first drawn row of the Settings list

bool serif() {
  char v[16];
  sys::settings::get_str("reader.font", v, sizeof v);
  return !strcmp(v, "serif");
}
bool roomy() {
  char v[16];
  sys::settings::get_str("reader.spacing", v, sizeof v);
  return strcmp(v, "normal") != 0;  // default roomy
}

const char* const* const kTextSizeNames = ::reader::TEXT_SIZE_NAMES;  // the reader menu's own names
int text_size() {
  const int v = (int)sys::settings::get_int("text.size");
  return v < 0 || v >= ::reader::NUM_TEXT_SIZES ? 1 : v;
}

int next_step(const int* steps, int n, int cur) {
  for (int i = 0; i < n; i++)
    if (steps[i] == cur) return steps[(i + 1) % n];
  return steps[0];
}

void row(void*, int i, ui::ListView::Row* out) {
  static const char* const labels[kRows] = {"Time", "Sleep after", "Stay awake on USB", "Full refresh every",
                                            "Fast ink", "Invert colours", "Button layout", "Font", "Line spacing", "Text size", "Diagnostics", "Check card", "Crash reports", "Safe mode", "Reset", "About", "Backup & restore", "Connections", "News feeds", "Lock screen", "Update", "Wi-Fi stays on", "Frequent apps"};
  out->label = labels[i];
  char* v = g_vals[0];
  v[0] = 0;
  switch (i) {
    case kTime: {
      char z[40];
      tz_short(z, sizeof z);
      snprintf(v, sizeof g_vals[0], "%s, %s", z, sys::settings::get_bool("clock.24h") ? "24-hour" : "12-hour");
      break;
    }
    case kIdle: snprintf(v, sizeof g_vals[0], "%lu min", (unsigned long)idle_timeout_min()); break;
    case kUsb: snprintf(v, sizeof g_vals[0], "%s", sys::settings::get_int("sleep.usb_awake", 1) ? "on" : "off"); break;
    case kWifiOn:
      snprintf(v, sizeof g_vals[0], "%s", sys::settings::get_int("wifi.stay_on", 1) ? "while screen on" : "60 s after use");
      break;
    case kFrequent:  // the usage counts (/data/usage.json) are deliberately not in a settings backup
      snprintf(v, sizeof g_vals[0], "%s (counts are not backed up)", sys::settings::get_int("home.frequent", 1) ? "on" : "off");
      break;
    case kClean: snprintf(v, sizeof g_vals[0], "%d pages", (int)display_config().clean_every); break;
    case kFast: snprintf(v, sizeof g_vals[0], "%s, calibrate", sys::settings::get_bool("disp.fast") ? "on" : "off"); break;
    case kInvert: snprintf(v, sizeof g_vals[0], "%s", sys::settings::get_bool("display.invert") ? "on" : "off"); break;
    case kLayout: snprintf(v, sizeof g_vals[0], "%s", input::layout_name(input::layout())); break;
    case kFont: snprintf(v, sizeof g_vals[0], "%s", serif() ? "Serif" : "Mono"); break;
    case kSpacing: snprintf(v, sizeof g_vals[0], "%s", roomy() ? "Roomy" : "Normal"); break;
    case kTextSize: snprintf(v, sizeof g_vals[0], "%s", kTextSizeNames[text_size()]); break;
    case kDiag: snprintf(v, sizeof g_vals[0], "Hardware and storage checks"); break;
    case kCard: snprintf(v, sizeof g_vals[0], "Size, space, file system, test"); break;
    case kCrash: snprintf(v, sizeof g_vals[0], "%s", g_cn ? (g_cn == 1 ? "1 report" : "Reports from earlier crashes") : "None"); break;
    case kBackup: snprintf(v, sizeof g_vals[0], "Settings to the card and back"); break;
    case kSafe:
      snprintf(v, sizeof g_vals[0], "%s", sys::safemode::active() ? "On. Ok restarts normally" : "Off. Hold Left+Right at power on");
      break;
    case kReset: snprintf(v, sizeof g_vals[0], "Settings or everything"); break;
    case kConnections: snprintf(v, sizeof g_vals[0], "Accounts and sign-in"); break;
    case kNewsFeeds: snprintf(v, sizeof g_vals[0], "Add or remove feeds"); break;
    case kLock: snprintf(v, sizeof g_vals[0], "%s", sys::quietwake::mode_label(sys::quietwake::mode())); break;
    case kUpdate: snprintf(v, sizeof g_vals[0], "From the card or the Dock"); break;
    case kAbout: snprintf(v, sizeof g_vals[0], "%s", version::VERSION); break;
    default: break;
  }
  out->value = v[0] ? v : nullptr;
}

void activate(int i) {
  switch (i) {
    case kTime: push(&time_screen); return;
    case kIdle: sys::settings::set_int("sleep.idle_s", next_step(kIdleSteps, 4, (int)idle_timeout_min()) * 60); break;
    case kUsb: sys::settings::set_int("sleep.usb_awake", sys::settings::get_int("sleep.usb_awake", 1) ? 0 : 1); break;
    case kWifiOn: {
      const bool on = sys::settings::get_int("wifi.stay_on", 1) == 0;
      sys::settings::set_int("wifi.stay_on", on ? 1 : 0);
      sys::radio::set_stay_on(on);
      break;
    }
    case kFrequent: sys::settings::set_int("home.frequent", sys::settings::get_int("home.frequent", 1) ? 0 : 1); break;
    case kClean:
      sys::settings::set_int("disp.clean_every", next_step(kCleanSteps, 4, display_config().clean_every));
      policy().set_config(display_config());  // applies without a reboot
      break;
    case kFast:
      calibration().begin();
      push(&calibration_screen);
      return;
    case kInvert:
      sys::settings::set_int("display.invert", sys::settings::get_bool("display.invert") ? 0 : 1);
      policy().set_config(display_config());  // the policy forces one Clean refresh on the toggle
      break;
    case kLayout: {
      const input::Layout l = input::layout();
      sys::settings::set_str("keys.layout", input::layout_name(l == input::Layout::Default     ? input::Layout::SwapSides
                                                               : l == input::Layout::SwapSides ? input::Layout::LeftHanded
                                                                                               : input::Layout::Default));
      apply_layout();
      break;
    }
    case kFont: sys::settings::set_str("reader.font", serif() ? "mono" : "serif"); break;
    case kSpacing: sys::settings::set_str("reader.spacing", roomy() ? "normal" : "roomy"); break;
    case kTextSize:  // the same key and range as the reader's own "Text size" menu row
      sys::settings::set_int("text.size", (text_size() + 1) % ::reader::NUM_TEXT_SIZES);
      break;
    case kDiag: push(&diagnostics_screen); return;
    case kCard: push(&card_screen); return;
    case kCrash: push(&crash_screen); return;
    case kBackup: push(&backup_screen); return;
    case kSafe:
      if (sys::safemode::active()) {
        sys::reset::request_restart();  // safe mode lasts until the next boot: leaving it is a normal restart
        mark_dirty();
      }
      return;
    case kReset: push(&reset_screen); return;
    case kConnections: push(&connections_screen); return;
    case kNewsFeeds: apps::news::open_feeds(); return;
    case kLock: push(&lock_page_screen); return;
    case kUpdate: push(&apps::shell::update_screen); return;
    default: return;
  }
  sys::settings::save();
  mark_dirty();
}

bool g_open_reading = false;  // settings_open_reading(): the next enter() lands on the Reading group

void enter() {
  g_active = true;
  g_scroll = 0;
  char names[sys::crash::kListMax][sys::crash::kNameCap];
  g_cn = sys::crash::list_reports(names, sys::crash::kListMax);  // the "Crash reports" row says whether there are any
  g_list.set(kRows, row, nullptr);
  if (g_open_reading) g_list.select(kFont);
  g_open_reading = false;
  mark_dirty();
}

void key(input::Key k, bool held) {
  if (held) return;
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_list.key(k)) mark_dirty();
  if (k == input::Key::Ok) activate(g_list.selected());
}

void leave() { g_active = false; }

void draw() {
  if (!g_active) return;
  using ui::chrome::Painter;
  static const char* const kIcons[kRows] = {"clock", "moon", "usb", "sun", "settings", "invert", "settings", "book", "library", "book", "gear", "folder", "info", "flag", "settings", "anchor", "folder", "github", "message", "moon", "download", nullptr, "heart"};
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Settings");
  const ui::chrome::Rect cr = Painter::content_rect();
  int y = cr.y;
  const int bottom = cr.y + cr.h;
  // Scroll window in whole items (sections + rows): the first drawn row is the earliest one such that the selected row
  // still fits above the hint bar. A section heading goes with the first row under it.
  auto section_of = [](int i) -> const char* {
    return i == kTime ? "General" : i == kFont ? "Reading" : i == kDiag ? "System" : i == kFrequent ? "Home" : nullptr;
  };
  auto item_h = [&](int i) { return ui::layout::ROW2_H + (section_of(i) ? ui::layout::SECTION_H : 0); };
  const int sel = g_list.selected();
  int first = g_scroll < 0 ? 0 : g_scroll > sel ? sel : g_scroll;
  for (;;) {
    int used = 0;
    for (int i = first; i <= sel; i++) used += item_h(i);
    if (used <= cr.h || first >= sel) break;
    first++;
  }
  g_scroll = first;
  for (int i = first; i < kRows; i++) {
    if (y + item_h(i) > bottom) break;
    if (section_of(i)) y += sysui::draw_section(p, y, section_of(i));
    ui::ListView::Row r;
    row(nullptr, i, &r);
    sysui::Row sr;
    sr.icon = kIcons[i];
    sr.label = r.label;
    sr.sub = r.value;
    sr.two_line = true;
    sr.selected = i == sel;
    sr.chevron = i == kTime || i == kFast || i == kDiag || i == kCard || i == kCrash || i == kBackup || i == kReset || i == kConnections || i == kNewsFeeds || i == kLock || i == kUpdate;
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  sysui::hint_bar(p, "back", "change", "up", "down");
}

}  // namespace

void settings_open_reading() {
  g_open_reading = true;
  push(&settings_screen);
}

void settings_reset() {
  g_list = ui::ListView();
  g_tlist = ui::ListView();
  g_llist = ui::ListView();
  g_rlist = ui::ListView();
  g_rstage = RStage::Choose;
  g_blist = ui::ListView();
  g_bflist = ui::ListView();
  g_bstage = BStage::List;
  g_bmsg[0] = 0;
  g_bn = g_bcount = 0;
  g_cn = g_csel = 0;
  g_cdetail = false;
  g_qlist = ui::ListView();
  g_qedit = -1;
  g_pres = nullptr;  // a shell reset may follow a PSRAM reset: drop the PSRAM pointers, never free them
  g_cb = nullptr;
  g_bb = nullptr;
  g_active = false;
}

const ui::Screen settings_screen = {enter, key, nullptr, draw, leave};

}  // namespace shell
}  // namespace apps
