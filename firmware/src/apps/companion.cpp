#include "apps/companion.h"

#include <limits.h>
#include <new>
#include <stdio.h>
#include <string.h>

#include "apps/calendar.h"
#include "apps/messages.h"
#include "apps/reminders.h"
#include "apps/settings.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "budget.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "net/ntfy.h"
#include "net/openmeteo.h"
#include "sys/calstore.h"
#include "sys/reminders.h"
#include "sys/settings.h"
#include "sys/timeutil.h"

namespace apps {
namespace companion {
namespace {

namespace nt = net::ntfy;
namespace om = net::openmeteo;
namespace cs = sys::calstore;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

struct Item {
  Kind kind;
  bool fresh;  // chat: an unread page
  char title[nt::kTitleCap];
  char sub[96];
  char ref[messages::kKeyCap];  // chat: thread key
};

static_assert(sizeof(Item) * kMaxItems <= budget::COMPANION_ITEMS_MAX_BYTES, "update budget::COMPANION_ITEMS_MAX_BYTES");
Item* g_items = nullptr;  // PSRAM, allocated on enter, freed on leave
int g_n = 0;
int g_sel = 0, g_top = 0;
char g_msg[72] = "";
bool g_job = false, g_busy_drawn = false;

int64_t now_s() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }
void say(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m ? m : ""); }

Item* add(Kind k, const char* title, const char* sub, const char* ref = "", bool fresh = false) {
  if (!g_items || g_n >= kMaxItems) return nullptr;
  Item& it = g_items[g_n++];
  it.kind = k;
  it.fresh = fresh;
  snprintf(it.title, sizeof it.title, "%s", title);
  snprintf(it.sub, sizeof it.sub, "%s", sub);
  snprintf(it.ref, sizeof it.ref, "%s", ref);
  return &it;
}

void flat(char* out, size_t cap, const char* src) {
  size_t j = 0;
  for (size_t i = 0; src[i] && j + 1 < cap; i++) out[j++] = (unsigned char)src[i] < 0x20 ? ' ' : src[i];
  out[j] = 0;
}

void gather_chats(int64_t now) {
  for (int i = 0; i < nt::count(); i++) {
    const nt::Page* p = nt::at(i);
    char key[messages::kKeyCap];
    messages::thread_key(*p, key, sizeof key);
    int have = -1;
    for (int j = 0; j < g_n && have < 0; j++)
      if (g_items[j].kind == Kind::Chat && !strcmp(g_items[j].ref, key)) have = j;
    if (have >= 0) {
      if (!p->read) g_items[have].fresh = true;
      continue;
    }
    if (p->read && p->answered) continue;  // nothing to do here; an older open page of the thread still counts below
    char body[nt::kBodyCap], age[32], sub[96];
    flat(body, sizeof body, p->body[0] ? p->body : p->title);
    timeutil::format_age(now, p->time, age, sizeof age);
    snprintf(sub, sizeof sub, "%s \xC2\xB7 %s", age, body);
    add(Kind::Chat, key, sub, key, !p->read);
  }
}

void gather_reminders(int64_t now, const timeutil::Tz& tz, bool h24) {
  if (now <= 0 || !sys::reminders::ensure_loaded()) return;
  for (int i = 0; i < sys::reminders::count(); i++) {
    const sys::reminders::Item* r = sys::reminders::at(i);
    if (r->done) continue;
    const int64_t due = sys::reminders::effective_due(*r);
    if (due > now + 24 * 3600) continue;
    char st[40], sub[96];
    messages::format_stamp(now, due, tz, h24, st, sizeof st);
    snprintf(sub, sizeof sub, "%s%s", due < now ? "Overdue \xC2\xB7 " : "", st);
    add(Kind::Reminder, r->title, sub);
  }
}

void gather_events(int64_t now, const timeutil::Tz& tz, bool h24) {
  if (now <= 0) return;
  const bool was = cs::loaded();
  if (!was && cs::load(tz) != cs::State::Ok) {
    cs::unload();
    return;
  }
  int idx[cs::DAY_LIST_MAX];
  const int n = cs::events_on(cs::local_day(tz, now), idx, cs::DAY_LIST_MAX);
  for (int k = 0; k < n; k++) {
    const cs::Info in = cs::info(idx[k]);
    if (!in.all && in.e <= now) continue;  // already over
    char title[cs::TITLE_CAP], sub[96];
    if (!cs::title(idx[k], title, sizeof title)) continue;
    if (in.all) snprintf(sub, sizeof sub, "All day");
    else if (in.s <= now) snprintf(sub, sizeof sub, "Happening now");
    else messages::format_stamp(now, in.s, tz, h24, sub, sizeof sub);
    add(Kind::Event, title, sub);
  }
  if (!was) cs::unload();
}

bool is_precip(int code) { return (code >= 51 && code <= 67) || (code >= 71 && code <= 77) || (code >= 80 && code <= 86) || code >= 95; }

void gather_weather(int64_t now, const timeutil::Tz& tz) {
  if (now <= 0) return;
  om::Weather w;
  if (!om::load_weather(w) || w.n == 0 || om::stale(w, now)) return;
  char u[16];
  sys::settings::get_str("weather.units", u, sizeof u);
  const bool want_us = !strcmp(u, "us");
  const om::Weather m = om::convert(w, false);
  const om::Weather d = om::convert(w, want_us);
  char today[11], tomorrow[11];
  const timeutil::Civil c0 = timeutil::civil_from_unix(timeutil::local_time(tz, now));
  const timeutil::Civil c1 = timeutil::civil_from_unix(timeutil::local_time(tz, now + 86400));
  snprintf(today, sizeof today, "%04d-%02d-%02d", c0.year, c0.month, c0.day);
  snprintf(tomorrow, sizeof tomorrow, "%04d-%02d-%02d", c1.year, c1.month, c1.day);
  const char* deg = want_us ? "F" : "C";
  for (int i = 0; i < m.n; i++) {
    const bool is_today = !strcmp(m.days[i].d, today);
    if (!is_today && strcmp(m.days[i].d, tomorrow) != 0) continue;
    const char* when = is_today ? "today" : "tomorrow";
    const om::Day& day = m.days[i];
    char title[nt::kTitleCap], sub[96];
    if ((is_precip(day.code) && day.pop >= 50) || day.pop >= 70) {
      const char* what = (day.code >= 71 && day.code <= 77) || day.code == 85 || day.code == 86 ? "Snow"
                         : day.code >= 95                                                       ? "Thunderstorms"
                                                                                                : "Rain";
      snprintf(title, sizeof title, "%s %s", what, when);
      snprintf(sub, sizeof sub, "%s, %d%% chance", om::wmo_label(day.code), day.pop);
      add(Kind::Weather, title, sub);
    }
    if (day.hi >= 35) {
      snprintf(title, sizeof title, "Extreme heat %s", when);
      snprintf(sub, sizeof sub, "High %d\xC2\xB0%s", d.days[i].hi, deg);
      add(Kind::Weather, title, sub);
    }
    if (day.lo <= -10) {
      snprintf(title, sizeof title, "Extreme cold %s", when);
      snprintf(sub, sizeof sub, "Low %d\xC2\xB0%s", d.days[i].lo, deg);
      add(Kind::Weather, title, sub);
    }
  }
}

void gather() {
  g_n = 0;
  if (!g_items) return;
  const int64_t now = now_s();
  const timeutil::Tz tz = shell::load_tz();
  const bool h24 = sys::settings::get_bool("clock.24h");
  if (hal::fs::mounted()) {
    nt::ensure_loaded();
    gather_chats(now);
    gather_reminders(now, tz, h24);
    gather_events(now, tz, h24);
    gather_weather(now, tz);
  }
  if (g_sel >= g_n) g_sel = g_n - 1;
  if (g_sel < 0) g_sel = 0;
}

void enter() {
  if (!g_items) {
    void* mem = hal::power::psram_alloc(sizeof(Item) * kMaxItems);
    if (mem) g_items = static_cast<Item*>(mem);
  }
  g_msg[0] = 0;
  g_job = false;
  nt::reset();  // the card may have changed
  nt::load();
  gather();
  shell::mark_dirty();
}

void leave() {
  g_job = false;
  g_n = 0;
  nt::reset();
  if (g_items) {
    hal::power::psram_free_block(g_items);
    g_items = nullptr;
  }
}

void tick() {
  if (!g_job || !g_busy_drawn) return;
  g_job = false;
  char m[72];
  messages::sync_pages(m, sizeof m);
  nt::reset();
  nt::load();
  gather();
  say(m);
  shell::mark_dirty();
}

void open_item(const Item& it) {
  switch (it.kind) {
    case Kind::Chat:
      messages::open_thread(it.ref);
      shell::push(&shell::messages_screen);
      break;
    case Kind::Reminder: shell::push(&shell::reminders_screen); break;
    case Kind::Event: shell::push(&calendar::calendar_screen); break;
    case Kind::Weather: shell::push(&shell::weather_screen); break;
  }
}

void key(input::Key k, bool held) {
  if (g_job || held) return;
  g_msg[0] = 0;
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Left:
      g_job = true;
      g_busy_drawn = false;
      break;
    case input::Key::Prev: if (g_n) g_sel = g_sel == 0 ? g_n - 1 : g_sel - 1; break;
    case input::Key::Next:
    case input::Key::Right: if (g_n) g_sel = g_sel + 1 >= g_n ? 0 : g_sel + 1; break;
    case input::Key::Ok:
      if (g_n && g_items) {
        Item copy = g_items[g_sel];  // leave() frees the table when the source app opens
        open_item(copy);
      }
      return;
    default: return;
  }
  shell::mark_dirty();
}

const char* icon_of(Kind k) {
  switch (k) {
    case Kind::Chat: return "chat";
    case Kind::Reminder: return "bell";
    case Kind::Event: return "calendar";
    case Kind::Weather: return "cloud";
  }
  return "flag";
}

void draw() {
  Painter pt(hal::display::fb());
  pt.target().clear();
  if (g_job) {
    sysui::top_bar(pt, "Companion");
    sysui::draw_note(pt, Painter::content_rect(true), "cloud", "Checking for messages", "Connecting...");
    pt.status_line("");
    sysui::hint_bar(pt, "", "", "", "");
    g_busy_drawn = true;
    return;
  }
  sysui::top_bar(pt, "Companion");
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int per = r.h / sysui::ROW2_H;
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + per) g_top = g_sel - per + 1;
  int y = r.y;
  for (int i = g_top; i < g_n && i < g_top + per; i++) {
    const Item& it = g_items[i];
    char title[96], sub[160];
    pt.fit(it.title, Font::BodyBold, L::RIGHT_X - L::TEXT_X - 70, title, sizeof title);
    pt.fit(it.sub, Font::Small, L::RIGHT_X - L::TEXT_X - 70, sub, sizeof sub);
    sysui::Row row;
    row.selected = i == g_sel;
    row.rule = true;
    row.icon = icon_of(it.kind);
    row.label = title;
    row.sub = sub;
    row.two_line = true;
    row.chevron = false;
    row.trail = it.fresh ? "new" : nullptr;
    y += sysui::draw_row(pt, y, row);
  }
  if (g_n == 0) sysui::draw_para(pt, L::MARGIN, y + 20, L::CONTENT_W, "Nothing new. You are all caught up.");
  char st[96];
  if (g_msg[0]) snprintf(st, sizeof st, "%s", g_msg);
  else snprintf(st, sizeof st, "%d notification%s", g_n, g_n == 1 ? "" : "s");
  pt.status_line(st);
  sysui::hint_bar(pt, "back", g_n ? "open" : "", "refresh", "");
}

}  // namespace

int count() { return g_n; }
Kind kind_at(int i) { return (g_items && i >= 0 && i < g_n) ? g_items[i].kind : Kind::Chat; }
const char* title_at(int i) { return (g_items && i >= 0 && i < g_n) ? g_items[i].title : ""; }
const char* sub_at(int i) { return (g_items && i >= 0 && i < g_n) ? g_items[i].sub : ""; }
int selected() { return g_sel; }
bool busy() { return g_job; }
const char* message() { return g_msg; }
void reset() {
  // The host harness frees PSRAM blocks itself; tests call leave() through the shell first, then this forgets state.
  g_items = nullptr;
  g_n = g_sel = g_top = 0;
  g_msg[0] = 0;
  g_job = g_busy_drawn = false;
}

}  // namespace companion

namespace shell {
const ui::Screen companion_screen = {companion::enter, companion::key, companion::tick, companion::draw, companion::leave};
}  // namespace shell
}  // namespace apps
