// Dock (plan 3.3, Phase 5 task 5F): the catalogue of ships, books and art on the Phase 4.5 chrome. Status bar "Dock",
// a category list (first tag of each item), two-line item rows (name, "version · size · installed/update"), an item
// detail with icon, description and an Install button, and the key-hint bar. Network work is blocking and runs from
// tick() right after the "busy" frame was drawn, so the screen shows what it is doing. Portable.
#include <algorithm>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#include "hal/power.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "gfx/icons.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "net/dock_client.h"
#include "apps/wifi.h"
#include "sys/fsutil.h"
#include "sys/radio.h"
#include "sys/timeutil.h"
#include "sys/watchdog.h"

namespace apps {
namespace shell {

extern const ui::Screen dock_screen;  // gives the definition below external linkage (shell.h gains it with the Home row)

// Test hooks.
int dock_mode();  // 0 categories, 1 items, 2 detail, 3 busy
int dock_category_count();
int dock_item_count();  // items in the open category
int dock_selected();
const char* dock_message();
void dock_reset();

namespace {

using net::dock::Catalog;
using net::dock::Item;
using ui::chrome::Font;
using ui::chrome::Painter;

// When the catalogue was last fetched: a sidecar next to the cached copy (the HAL has no file times). 0 = unknown.
constexpr const char* kStampPath = "/cache/dock/catalog.ts";
int64_t g_fetched_at = 0;

void stamp_save() {
  g_fetched_at = hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0;
  char b[24];
  const int n = snprintf(b, sizeof b, "%lld\n", (long long)g_fetched_at);
  sys::fsutil::write_atomic(kStampPath, b, (size_t)n);
}
void stamp_load() {
  g_fetched_at = 0;
  std::string raw;
  if (sys::fsutil::read_file(kStampPath, raw, 32)) g_fetched_at = atoll(raw.c_str());
}
// "updated 5 min ago", or "" when the fetch time or the clock is unknown.
void age_text(char* out, size_t cap) {
  out[0] = 0;
  if (g_fetched_at <= 0 || !hal::clock::rtc_ok()) return;
  char age[32];
  timeutil::format_age((int64_t)hal::clock::now(), g_fetched_at, age, sizeof age);
  snprintf(out, cap, "updated %s", age);
}

enum Mode { kCats = 0, kItems = 1, kDetail = 2, kBusy = 3 };
enum Job { kNone, kFetch, kInstall };

constexpr int kMaxCats = 32;
struct Cat {
  const char* tag;
  int first, count;  // range in g_order
};

Catalog g_cat;
// Item indices sorted by (tag, title). 2 KB, kept in PSRAM (allocated with the first catalogue): internal RAM is the
// scarce budget (size gate).
uint16_t* g_order = nullptr;
bool order_buf() {
#ifdef ARDUINO
  if (!g_order) g_order = static_cast<uint16_t*>(hal::power::psram_alloc(sizeof(uint16_t) * net::dock::kMaxItems));
#else
  if (!g_order) g_order = new uint16_t[net::dock::kMaxItems];  // host: the test HAL frees PSRAM blocks on reset
#endif
  return g_order != nullptr;
}
Cat g_cats[kMaxCats];
int g_ncats = 0;
Mode g_mode = kCats;
Mode g_return = kCats;  // where Busy goes back to
Job g_job = kNone;
bool g_job_drawn = false;
int g_cat_open = 0;
int g_sel = 0, g_top = 0;     // selection within the current list
int g_cat_sel = 0;            // remembered category selection while inside a category
int g_item = -1;              // open item (catalogue index)
char g_msg[64];
char g_busy1[48], g_busy2[64];
bool g_ready = false;

int ci_cmp(const char* a, const char* b) {
  for (;; a++, b++) {
    const int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
    if (x != y) return x < y ? -1 : 1;
    if (!x) return 0;
  }
}

void category_name(const char* tag, char* out, size_t cap) {
  if (!strcmp(tag, "game")) snprintf(out, cap, "Games");
  else if (!strcmp(tag, "book")) snprintf(out, cap, "Books");
  else if (!strcmp(tag, "tool")) snprintf(out, cap, "Tools");
  else if (!strcmp(tag, "art")) snprintf(out, cap, "Art");
  else {
    snprintf(out, cap, "%s", tag);
    if (out[0]) out[0] = (char)toupper((unsigned char)out[0]);
  }
}

const char* category_icon(const char* tag) {
  if (!strcmp(tag, "game")) return "gamepad";
  if (!strcmp(tag, "book")) return "book";
  if (!strcmp(tag, "tool")) return "settings";
  if (!strcmp(tag, "weather")) return "sun";
  if (!strcmp(tag, "clock")) return "clock";
  return "folder";
}

const char* item_icon(const Item& it) {
  if (it.kind == net::dock::Kind::Book) return "book";
  if (it.kind == net::dock::Kind::Art) return "flag";
  return strcmp(it.tag, "game") == 0 ? "gamepad" : "ship";
}

void rebuild() {
  const int n = order_buf() ? g_cat.n_items : 0;  // no PSRAM block: show no rows rather than crash
  for (int i = 0; i < n; i++) g_order[i] = (uint16_t)i;
  std::sort(g_order, g_order + n, [](uint16_t a, uint16_t b) {
    const Item &x = g_cat.items[a], &y = g_cat.items[b];
    const int c = ci_cmp(x.tag, y.tag);
    if (c) return c < 0;
    const int t = ci_cmp(x.title, y.title);
    if (t) return t < 0;
    return a < b;
  });
  g_ncats = 0;
  for (int i = 0; i < n; i++) {
    const char* tag = g_cat.items[g_order[i]].tag;
    if (g_ncats && !ci_cmp(g_cats[g_ncats - 1].tag, tag)) {
      g_cats[g_ncats - 1].count++;
    } else if (g_ncats < kMaxCats) {  // ponytail: 32 categories; further tags join the last one
      g_cats[g_ncats++] = {tag, i, 1};
    } else {
      g_cats[g_ncats - 1].count++;
    }
  }
}

void set_msg(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m ? m : ""); }

void start_job(Job j, const char* l1, const char* l2) {
  g_job = j;
  g_job_drawn = false;
  g_return = g_mode == kBusy ? g_return : g_mode;
  g_mode = kBusy;
  snprintf(g_busy1, sizeof g_busy1, "%s", l1);
  snprintf(g_busy2, sizeof g_busy2, "%s", l2);
  g_msg[0] = 0;
  mark_dirty();
}

void select_list_start() { g_sel = g_top = 0; }

int list_len() {
  if (g_mode == kCats) return g_ncats + 1;  // + "Refresh catalogue"
  if (g_mode == kItems) return g_cats[g_cat_open].count;
  return 0;
}
int row_h() { return g_mode == kItems ? sysui::ROW2_H : sysui::ROW1_H; }
int rows_per_page() {
  int h = Painter::content_rect(true).h;
  if (g_mode == kItems) h -= sysui::SECTION_H;
  const int n = h / row_h();
  return n < 1 ? 1 : n;
}
void clamp_window() {
  const int n = list_len(), rows = rows_per_page();
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + rows) g_top = g_sel - rows + 1;
  if (g_top > n - rows) g_top = n - rows;
  if (g_top < 0) g_top = 0;
}

void enter() {
  g_ready = true;
  g_mode = kCats;
  g_job = kNone;
  g_cat_open = g_cat_sel = 0;
  g_item = -1;
  select_list_start();
  g_msg[0] = 0;
  g_ncats = 0;
  if (!hal::fs::mounted()) {
    set_msg("Insert a card to use the Dock");
  } else {
    const net::dock::Err e = net::dock::load_cached(g_cat);
    if (e == net::dock::Err::Ok) {
      stamp_load();
      rebuild();
    } else if (e == net::dock::Err::NoCache) {
      start_job(kFetch, "Loading catalogue", "Connecting...");  // first visit: fetch right away
    } else {
      set_msg(net::dock::message(e));
    }
  }
  mark_dirty();
}

void leave() {
  g_ready = false;
  g_cat.release();
  g_ncats = 0;
  g_job = kNone;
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

void run_fetch() {
  char why[64] = "";
  if (!hal::fs::mounted()) {
    set_msg("Insert a card to use the Dock");
    return;
  }
  if (!radio_ready(why, sizeof why)) {
    set_msg(why);
    return;
  }
  char url[512];
  net::dock::catalog_url(url, sizeof url);
  int st = 0;
  const net::dock::Err e = net::dock::fetch(url, g_cat, &st);
  sys::radio::wifi_release();
  if (e == net::dock::Err::Ok) {
    stamp_save();
    rebuild();
    char age[40];
    age_text(age, sizeof age);
    if (age[0]) snprintf(why, sizeof why, "%d items, %s", g_cat.n_items, age);
    else snprintf(why, sizeof why, "%d items", g_cat.n_items);
    set_msg(why);
    return;
  }
  if (e == net::dock::Err::Http) snprintf(why, sizeof why, "Dock server error %d", st);
  else snprintf(why, sizeof why, "%s", net::dock::message(e));
  if (net::dock::load_cached(g_cat) == net::dock::Err::Ok) {  // keep browsing the last good copy
    rebuild();
    snprintf(why + strlen(why), sizeof why - strlen(why), " (saved list)");
  }
  set_msg(why);
}

void run_install() {
  char why[64] = "";
  if (g_item < 0 || g_item >= g_cat.n_items) return;
  const Item& it = g_cat.items[g_item];
  if (!radio_ready(why, sizeof why)) {
    set_msg(why);
    return;
  }
  const net::dock::InstallErr e = net::dock::install(g_cat, it);
  sys::radio::wifi_release();
  set_msg(e == net::dock::InstallErr::Ok ? "Installed" : net::dock::message(e));
  if (e == net::dock::InstallErr::Ok && it.kind == net::dock::Kind::Ship) home_refresh();
}

void tick() {
  if (g_mode != kBusy || !g_job_drawn) return;  // the busy frame must be on screen first
  const Job j = g_job;
  g_job = kNone;
  g_mode = g_return;
  if (j == kFetch) {
    // After a refresh the lists are rebuilt: categories start from the top.
    run_fetch();
    if (g_mode != kDetail) {
      g_mode = kCats;
      g_cat_open = 0;
      select_list_start();
    }
  } else if (j == kInstall) {
    run_install();
  }
  mark_dirty();
}

void key(input::Key k, bool held) {
  if (held) return;
  if (g_mode == kBusy) return;
  const input::Key prev = input::Key::Prev, next = input::Key::Next;
  if (g_mode == kDetail) {
    if (k == input::Key::Back) {
      g_mode = kItems;
      g_msg[0] = 0;
    } else if (k == input::Key::Ok) {
      const Item& it = g_cat.items[g_item];
      if (net::dock::needs_newer_os(it)) set_msg(net::dock::message(net::dock::InstallErr::ApiTooNew));
      else {
        char l1[48];
        snprintf(l1, sizeof l1, "Installing %s", it.title);
        start_job(kInstall, l1, "Downloading...");
      }
    } else return;
    mark_dirty();
    return;
  }
  const int n = list_len();
  if (k == input::Key::Back) {
    if (g_mode == kItems) {
      g_mode = kCats;
      g_sel = g_cat_sel;
      g_msg[0] = 0;
      clamp_window();
      mark_dirty();
    } else pop();
    return;
  }
  if (k == input::Key::Left || k == prev) g_sel = (g_sel + n - 1) % n;
  else if (k == input::Key::Right || k == next) g_sel = (g_sel + 1) % n;
  else if (k == input::Key::Ok) {
    g_msg[0] = 0;
    if (g_mode == kCats) {
      if (g_sel == g_ncats) {
        start_job(kFetch, "Loading catalogue", "Connecting...");
        return;
      }
      g_cat_sel = g_sel;
      g_cat_open = g_sel;
      g_mode = kItems;
      select_list_start();
    } else {
      g_item = g_order[g_cats[g_cat_open].first + g_sel];
      g_mode = kDetail;
    }
    mark_dirty();
    return;
  } else return;
  clamp_window();
  mark_dirty();
}

// ------------------------------------------------------------------------------------------------------------
// drawing
// ------------------------------------------------------------------------------------------------------------
void item_sub(const Item& it, char* out, size_t cap) {
  char sz[16];
  net::dock::size_label(it.size, sz, sizeof sz);
  const char* st = net::dock::state_label(net::dock::state_of(it));
  if (net::dock::needs_newer_os(it)) st = "needs newer OS";
  snprintf(out, cap, "%s \xC2\xB7 %s%s%s", it.version, sz, st[0] ? " \xC2\xB7 " : "", st);
}

void draw_empty(Painter& pt, const ui::chrome::Rect& r) {
  if (!hal::fs::mounted()) {
    sysui::draw_card_state(pt, r, sys::cardcheck::state());
    return;
  }
  sysui::draw_note(pt, r, nullptr, "No catalogue yet", "Choose Refresh to download it.");
}

void draw_busy(Painter& pt, const ui::chrome::Rect& r) {
  sysui::draw_note(pt, r, nullptr, g_busy1, g_busy2);
}

void draw_detail(Painter& pt, const ui::chrome::Rect& r) {
  namespace L = ui::layout;
  const Item& it = g_cat.items[g_item];
  int y = r.y + L::DETAIL_TOP;
  sysui::draw_icon_ink(pt.target(), L::MARGIN, y, item_icon(it), false, 2);
  const int tx = L::MARGIN + L::ICON_PX_2X + L::DETAIL_ICON_GAP;
  char buf[96];
  pt.fit(it.title, Font::LargeBold, L::RIGHT_X - tx, buf, sizeof buf);
  pt.text(tx, y, buf, Font::LargeBold);
  if (it.author[0]) {
    char by[96];
    snprintf(by, sizeof by, "by %s", it.author);
    pt.fit(by, Font::Small, L::RIGHT_X - tx, buf, sizeof buf);
    pt.text(tx, y + pt.line_h(Font::LargeBold) + L::DETAIL_TITLE_GAP, buf, Font::Small);
  }
  y += L::ICON_PX_2X + L::DETAIL_BELOW_ICON;
  char sub[96];
  item_sub(it, sub, sizeof sub);
  pt.text(L::MARGIN, y, sub, Font::BodyBold);
  y += pt.line_h(Font::BodyBold) + L::DETAIL_RULE_GAP;
  pt.target().fill(L::MARGIN, y, L::CONTENT_W, L::RULE_H, gfx::Ink::Black);
  y += L::DETAIL_AFTER_RULE;
  if (it.summary[0]) y = sysui::draw_para(pt, L::MARGIN, y, L::CONTENT_W, it.summary);
  // Install button, bottom of the content area.
  const net::dock::State st = net::dock::state_of(it);
  const char* label = net::dock::needs_newer_os(it) ? "Unavailable" : st == net::dock::State::Update ? "Update" : st == net::dock::State::Installed ? "Reinstall" : "Install";
  const int bh = L::BUTTON_H, by = r.y + r.h - bh - L::BUTTON_BOTTOM, bw = L::CONTENT_W;
  const bool live = !net::dock::needs_newer_os(it);
  if (live) pt.target().fill(L::MARGIN, by, bw, bh, gfx::Ink::Black);
  else pt.target().frame(L::MARGIN, by, bw, bh, L::BUTTON_FRAME);
  pt.text_centered(L::MARGIN + bw / 2, by + L::center(bh, pt.line_h(Font::BodyBold)), label, Font::BodyBold,
                   live ? gfx::Ink::White : gfx::Ink::Black);
}

void draw() {
  if (!g_ready) return;
  uint8_t* fb = hal::display::fb();
  Painter pt(fb);
  pt.target().clear();
  sysui::top_bar(pt, "Dock");
  const ui::chrome::Rect r = Painter::content_rect(true);
  char st[64] = "";
  const char* hint_ok = "open";
  const char* hint_back = "back";
  if (g_mode == kBusy) {
    draw_busy(pt, r);
    g_job_drawn = true;
    hint_ok = "";
    hint_back = "";
  } else if (g_mode == kDetail) {
    draw_detail(pt, r);
    const Item& it = g_cat.items[g_item];
    hint_ok = net::dock::needs_newer_os(it) ? "" : "install";
  } else {
    clamp_window();
    const int rows = rows_per_page();
    const int n = list_len();
    int y = r.y;
    if (g_mode == kCats) {
      hint_back = "home";
      if (!g_ncats) draw_empty(pt, r);
      for (int i = g_top; i < n && i < g_top + rows; i++) {
        sysui::Row row;
        char name[40];
        char cnt[12];
        if (i < g_ncats) {
          category_name(g_cats[i].tag, name, sizeof name);
          snprintf(cnt, sizeof cnt, "%d", g_cats[i].count);
          row.icon = category_icon(g_cats[i].tag);
          row.label = name;
          row.trail = cnt;
        } else {
          row.icon = "transfer";
          row.label = "Refresh catalogue";
          row.chevron = false;
        }
        row.selected = i == g_sel;
        row.rule = true;
        // keep the "Refresh" row at the bottom of the list, not floating in the empty-state text
        const int yy = g_ncats ? y : y + (i == g_ncats ? r.h - ui::layout::ROW1_H - ui::layout::RIGHT_GAP : 0);
        sysui::draw_row(pt, yy, row);
        y += sysui::ROW1_H;
      }
    } else {
      char name[40];
      category_name(g_cats[g_cat_open].tag, name, sizeof name);
      y += sysui::draw_section(pt, y, name);
      for (int i = g_top; i < n && i < g_top + rows; i++) {
        const Item& it = g_cat.items[g_order[g_cats[g_cat_open].first + i]];
        char sub[96];
        item_sub(it, sub, sizeof sub);
        sysui::Row row;
        row.icon = item_icon(it);
        row.label = it.title;
        row.sub = sub;
        row.two_line = true;
        row.selected = i == g_sel;
        row.rule = true;
        y += sysui::draw_row(pt, y, row);
      }
    }
  }
  if (g_msg[0]) snprintf(st, sizeof st, "%s", g_msg);
  else if (g_mode == kCats && g_ncats) {
    char age[40];
    age_text(age, sizeof age);
    if (age[0]) snprintf(st, sizeof st, "%d items, %s", g_cat.n_items, age);
    else snprintf(st, sizeof st, "%d items", g_cat.n_items);
  } else if (g_mode == kItems) snprintf(st, sizeof st, "%d of %d", g_sel + 1, list_len());
  pt.status_line(st);
  sysui::hint_bar(pt, hint_back, hint_ok, g_mode == kDetail || g_mode == kBusy ? "" : "prev", g_mode == kDetail || g_mode == kBusy ? "" : "next");
}

}  // namespace

int dock_mode() { return (int)g_mode; }
int dock_category_count() { return g_ncats; }
int dock_item_count() { return g_ncats ? g_cats[g_cat_open].count : 0; }
int dock_selected() { return g_sel; }
const char* dock_message() { return g_msg; }
void dock_reset() {
  g_cat.release();
  g_fetched_at = 0;
  g_ncats = 0;
  g_mode = kCats;
  g_job = kNone;
  g_ready = false;
  g_msg[0] = 0;
  g_sel = g_top = g_cat_sel = g_cat_open = 0;
  g_item = -1;
}

const ui::Screen dock_screen = {enter, key, tick, draw, leave};

}  // namespace shell
}  // namespace apps
