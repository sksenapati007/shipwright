#include "apps/news.h"

#include <stdio.h>
#include <string.h>

#include "apps/browser.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "apps/wifi.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "hal/power.h"
#include "net/feeds.h"
#include "sys/radio.h"
#include "sys/timeutil.h"
#include "ui/widgets.h"

namespace apps {
namespace news {
namespace {

namespace F = net::feeds;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

// ---- PSRAM blocks (never static DRAM: 8M ceiling) ----
F::Headline* g_h = nullptr;
F::Feed* g_f = nullptr;
int g_n = 0, g_nf = 0;
int64_t g_fetched = 0;

bool alloc_blocks() {
  if (!g_h) g_h = (F::Headline*)hal::power::psram_alloc(sizeof(F::Headline) * F::kMaxHeadlines);
  if (!g_f) g_f = (F::Feed*)hal::power::psram_alloc(sizeof(F::Feed) * F::kMaxFeeds);
  if (g_h && g_f) return true;
  if (g_h) hal::power::psram_free_block(g_h);
  if (g_f) hal::power::psram_free_block(g_f);
  g_h = nullptr;
  g_f = nullptr;
  return false;
}
void free_blocks() {
  if (g_h) hal::power::psram_free_block(g_h);
  if (g_f) hal::power::psram_free_block(g_f);
  g_h = nullptr;
  g_f = nullptr;
  g_n = g_nf = 0;
}

int64_t now_s() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }

// ===============================================================================================================
// News
// ===============================================================================================================
int g_sel = -1;  // -1 = not chosen yet (first headline once there is one)
int g_top = 0;
bool g_busy = false, g_busy_drawn = false, g_ready = false;
char g_msg[80] = "";

void say(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m ? m : ""); }

void load_all() {
  g_n = 0;
  g_fetched = 0;
  g_nf = 0;
  if (!g_h || !g_f) return;
  g_nf = F::load_feeds(g_f, F::kMaxFeeds);
  int n = 0;
  int64_t fetched = 0;
  if (F::load_news(g_h, F::kMaxHeadlines, &n, &fetched)) {
    g_n = n;
    g_fetched = fetched;
  }
}

int rows() { return g_n + 2; }
int row_h(int i) { return i == 0 || i == g_n + 1 ? sysui::ROW1_H : sysui::ROW2_H; }
int default_sel() { return g_n > 0 ? 1 : 0; }

void enter() {
  g_ready = true;
  g_busy = false;
  g_msg[0] = 0;
  if (!alloc_blocks()) {
    g_n = g_nf = 0;
    say("Low memory");
  } else {
    load_all();
  }
  if (g_sel < 0 || g_sel >= rows()) g_sel = default_sel();
  if (g_top > g_sel) g_top = g_sel;
  shell::mark_dirty();
}
void leave() {
  g_ready = false;
  g_busy = false;
  free_blocks();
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
  if (!g_h || !g_f) {
    say("Low memory");
    return;
  }
  if (!hal::fs::mounted()) {
    say("Insert a card to save the news");
    return;
  }
  g_nf = F::load_feeds(g_f, F::kMaxFeeds);  // a Harbor push may have changed the list
  if (g_nf == 0) {
    say("Add a feed first");
    return;
  }
  char why[64] = "";
  if (!radio_ready(why, sizeof why)) {
    say(why);
    return;
  }
  F::Report rep;
  int n = 0;
  int64_t fetched = 0;
  const F::Err e = F::refresh(g_f, g_nf, g_h, F::kMaxHeadlines, &n, &fetched, &rep);
  sys::radio::wifi_release();
  if (e == F::Err::Ok) {
    g_n = n;
    g_fetched = fetched;
    g_sel = default_sel();
    g_top = 0;
    if (rep.failed) snprintf(g_msg, sizeof g_msg, "%d of %d feeds failed", rep.failed, rep.ok + rep.failed);
    else if (n == 0) say("The feeds had no stories");
    else g_msg[0] = 0;
  } else {
    load_all();  // the table was used as scratch: put the saved list back
    if (g_sel >= rows()) g_sel = default_sel();
    if (rep.failed == 1 && g_nf == 1) say(F::message(e));
    else snprintf(g_msg, sizeof g_msg, "%s (%s)", F::message(e), rep.failed_name);
  }
}

void tick() {
  if (!g_busy || !g_busy_drawn) return;  // the busy frame must be on screen first
  g_busy = false;
  run_refresh();
  shell::mark_dirty();
}

void key(input::Key k, bool held) {
  if (held || g_busy) return;
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Prev:
    case input::Key::Left: g_sel = g_sel <= 0 ? rows() - 1 : g_sel - 1; break;
    case input::Key::Next:
    case input::Key::Right: g_sel = g_sel + 1 >= rows() ? 0 : g_sel + 1; break;
    case input::Key::Ok:
      g_msg[0] = 0;
      if (g_nf == 0 || g_sel == g_n + 1) {
        open_feeds();
        return;
      }
      if (g_sel == 0) {
        g_busy = true;
        g_busy_drawn = false;
      } else if (!g_h[g_sel - 1].link[0]) {
        say("This story has no link");
      } else if (!apps::browser::open_url(g_h[g_sel - 1].link)) {
        say("Cannot open the browser");
      } else {
        return;
      }
      break;
    default: return;
  }
  shell::mark_dirty();
}

void age_text(int64_t then, char* out, size_t cap) {
  const int64_t now = now_s();
  if (now <= 0 || then <= 0) {
    out[0] = 0;
    return;
  }
  timeutil::format_age(now, then, out, cap);
}

void draw() {
  if (!g_ready) return;
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "News");
  const ui::chrome::Rect r = Painter::content_rect(true);
  char st[96] = "";
  const char* ok_hint = "";
  if (g_busy) {
    sysui::draw_note(p, r, "globe", "Fetching news", "Connecting...");
    g_busy_drawn = true;
    p.status_line("");
    sysui::hint_bar(p, "", "", "", "");
    return;
  }
  if (!hal::fs::mounted()) {
    sysui::draw_card_state(p, r, sys::cardcheck::state());
  } else if (g_nf == 0 && g_n == 0) {
    sysui::draw_note(p, r, "globe", "No news feeds yet", "Press OK to add the address of an RSS or Atom feed.",
                     "Harbor can also send a feeds file.");
    ok_hint = "feeds";
  } else {
    const int n = rows();
    if (g_sel < g_top) g_top = g_sel;
    for (;;) {  // scroll the least that keeps the selection fully visible (rows have two heights)
      int y = 0;
      for (int i = g_top; i <= g_sel; i++) y += row_h(i);
      if (y <= r.h || g_top >= g_sel) break;
      g_top++;
    }
    int y = r.y;
    for (int i = g_top; i < n && y + row_h(i) <= r.y + r.h; i++) {
      sysui::Row row;
      char sub[96], age[32], trail[40];
      row.selected = i == g_sel;
      row.rule = true;
      row.chevron = false;
      if (i == 0) {
        row.icon = "download";
        row.label = "Refresh";
        if (g_fetched > 0) {
          char a[32];
          age_text(g_fetched, a, sizeof a);
          if (a[0]) {
            snprintf(trail, sizeof trail, "%s", a);
            row.trail = trail;
          }
        }
      } else if (i == g_n + 1) {
        row.icon = "settings";
        row.label = "Manage feeds";
        row.chevron = true;
      } else {
        const F::Headline& h = g_h[i - 1];
        age_text(h.time, age, sizeof age);
        if (h.source[0] && age[0]) snprintf(sub, sizeof sub, "%s \xC2\xB7 %s", h.source, age);
        else snprintf(sub, sizeof sub, "%s", h.source[0] ? h.source : age);
        row.label = h.title;
        row.sub = sub;
        row.two_line = true;
      }
      y += sysui::draw_row(p, y, row);
      if (i == n - 1 || y >= r.y + r.h) break;
    }
    if (g_n == 0)
      sysui::draw_para(p, L::MARGIN, y + 20, L::CONTENT_W, "No headlines yet. Choose Refresh to download them.");
    ok_hint = g_sel == 0 ? "refresh" : g_sel == g_n + 1 ? "feeds" : "read";
    if (g_n > 0) {
      char a[32];
      age_text(g_fetched, a, sizeof a);
      snprintf(st, sizeof st, "%d headline%s%s%s", g_n, g_n == 1 ? "" : "s", a[0] ? " \xC2\xB7 updated " : "", a);
    }
  }
  if (g_msg[0]) snprintf(st, sizeof st, "%s", g_msg);
  p.status_line(st);
  sysui::hint_bar(p, "home", ok_hint, "up", "down");
}

// ===============================================================================================================
// Manage feeds
// ===============================================================================================================
FeedsPhase g_fph = FeedsPhase::List;
int g_fsel = 0, g_ftop = 0;
char g_fmsg[64] = "";
ui::Dialog g_menu;
char g_menu_title[F::kNameCap] = "";
char g_menu_url[F::kUrlCap] = "";
const char* const g_menu_opts[2] = {"Delete", "Cancel"};
bool g_fready = false;

void fsay(const char* m) { snprintf(g_fmsg, sizeof g_fmsg, "%s", m ? m : ""); }
int frows() { return g_nf + 1; }
ui::Keyboard& kb() { return ui::shared_keyboard(); }

void fenter() {
  g_fready = true;
  g_fph = FeedsPhase::List;
  g_fmsg[0] = 0;
  if (!alloc_blocks()) {
    g_nf = 0;
    fsay("Low memory");
  } else {
    g_nf = F::load_feeds(g_f, F::kMaxFeeds);
  }
  if (g_fsel >= frows()) g_fsel = frows() - 1;
  shell::mark_dirty();
}
void fleave() {
  g_fready = false;
  free_blocks();
}

void open_add() {
  if (g_nf >= F::kMaxFeeds) {
    fsay("List full (10 feeds)");
    return;
  }
  kb() = ui::Keyboard();
  // ponytail: the keyboard holds 127 characters, so a longer address has to come from Harbor; upgrade path: scrolling entry.
  kb().open("Feed address", "https://", ui::Keyboard::TEXT_CAP - 1, true);
  g_fph = FeedsPhase::Entry;
}

void submit_add() {
  char url[F::kUrlCap];
  if (!F::normalise_url(kb().text(), url, sizeof url) || !strcmp(url, "https://")) {
    fsay("That is not a web address");
    return;
  }
  const int before = g_nf;
  if (!F::add_feed(g_f, &g_nf, "", url)) {
    fsay(g_nf >= F::kMaxFeeds ? "List full (10 feeds)" : "That feed is already in the list");
    g_fph = FeedsPhase::List;
    return;
  }
  (void)before;
  g_fsel = g_nf;  // the new row
  g_fph = FeedsPhase::List;
  fsay(F::save_feeds(g_f, g_nf) ? "Feed added" : "Could not save the feed list");
}

void open_menu(int idx) {
  const F::Feed& f = g_f[idx];
  char host[F::kNameCap];
  F::host_name(f.url, host, sizeof host);
  snprintf(g_menu_title, sizeof g_menu_title, "%s", f.name[0] ? f.name : host);
  snprintf(g_menu_url, sizeof g_menu_url, "%s", f.url);
  g_menu.open(g_menu_title, g_menu_url, g_menu_opts, 2, 1);  // Cancel is the default
  g_fph = FeedsPhase::Menu;
}

void fkey(input::Key k, bool held) {
  switch (g_fph) {
    case FeedsPhase::Entry: {
      const ui::Keyboard::Result r = kb().key(k, held);
      if (r == ui::Keyboard::Result::Cancel) g_fph = FeedsPhase::List;
      else if (r == ui::Keyboard::Result::Submit) submit_add();
      shell::mark_dirty();
      return;
    }
    case FeedsPhase::Menu: {
      if (held) return;
      const ui::Dialog::Result r = g_menu.key(k);
      if (r.kind == ui::Dialog::Kind::Cancel) {
        g_fph = FeedsPhase::List;
      } else if (r.kind == ui::Dialog::Kind::Chosen) {
        g_fph = FeedsPhase::List;
        if (r.index == 0 && g_fsel >= 1 && g_fsel <= g_nf) {
          F::remove_feed(g_f, &g_nf, g_fsel - 1);
          if (g_fsel >= frows()) g_fsel = frows() - 1;
          fsay(F::save_feeds(g_f, g_nf) ? "Feed removed" : "Could not save the feed list");
        }
      }
      shell::mark_dirty();
      return;
    }
    case FeedsPhase::List: break;
  }
  if (held) return;
  g_fmsg[0] = 0;
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Prev:
    case input::Key::Left: g_fsel = g_fsel == 0 ? frows() - 1 : g_fsel - 1; break;
    case input::Key::Next:
    case input::Key::Right: g_fsel = g_fsel + 1 >= frows() ? 0 : g_fsel + 1; break;
    case input::Key::Ok:
      if (!hal::fs::mounted()) fsay("No SD card");
      else if (g_fsel == 0) open_add();
      else open_menu(g_fsel - 1);
      break;
    default: return;
  }
  shell::mark_dirty();
}

int frow_h(int i) { return i == 0 ? sysui::ROW1_H : sysui::ROW2_H; }

void fdraw_list(Painter& p) {
  sysui::top_bar(p, "Manage feeds");
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int n = frows();
  if (g_fsel < g_ftop) g_ftop = g_fsel;
  for (;;) {
    int y = 0;
    for (int i = g_ftop; i <= g_fsel; i++) y += frow_h(i);
    if (y <= r.h || g_ftop >= g_fsel) break;
    g_ftop++;
  }
  int y = r.y;
  for (int i = g_ftop; i < n && y + frow_h(i) <= r.y + r.h; i++) {
    sysui::Row row;
    char lab[F::kNameCap];
    row.selected = i == g_fsel;
    row.rule = true;
    row.chevron = i == 0;
    if (i == 0) {
      row.icon = "add";
      row.label = "Add feed";
    } else {
      const F::Feed& f = g_f[i - 1];
      F::host_name(f.url, lab, sizeof lab);
      row.label = f.name[0] ? f.name : lab;
      row.sub = f.url;
      row.two_line = true;
    }
    y += sysui::draw_row(p, y, row);
  }
  if (g_nf == 0)
    sysui::draw_para(p, L::MARGIN, y + 20, L::CONTENT_W,
                     hal::fs::mounted() ? "No feeds yet. Choose Add feed and type the address of an RSS or Atom feed."
                                        : "Feeds are stored on the SD card. Insert one first.");
  char st[64];
  if (g_fmsg[0]) snprintf(st, sizeof st, "%s", g_fmsg);
  else snprintf(st, sizeof st, "%d of %d feeds", g_nf, F::kMaxFeeds);
  p.status_line(st);
  sysui::hint_bar(p, "back", g_fsel == 0 ? "add" : "remove", "up", "down");
}

void fdraw() {
  if (!g_fready) return;
  if (g_fph == FeedsPhase::Entry) {
    ui::Canvas c(hal::display::fb());
    kb().draw(c, ui::chrome::TOP_H, false);
    Painter p(hal::display::fb());
    sysui::top_bar(p, "Add feed");
    sysui::hint_bar(p, "cancel", "type", "", "");
    if (g_fmsg[0]) p.text(L::MARGIN, L::TOP_H + L::PROMPT_MSG_TOP + 64, g_fmsg, Font::SmallBold);
    return;
  }
  Painter p(hal::display::fb());
  p.target().clear();
  fdraw_list(p);
  if (g_fph == FeedsPhase::Menu) {
    ui::Canvas c(hal::display::fb());
    g_menu.draw(c);
  }
}

}  // namespace

bool open_feeds() { return shell::stack().push(&feeds_screen); }

void reset() {
  free_blocks();
  g_sel = -1;
  g_top = 0;
  g_busy = g_busy_drawn = g_ready = false;
  g_msg[0] = 0;
  g_fph = FeedsPhase::List;
  g_fsel = g_ftop = 0;
  g_fmsg[0] = 0;
  g_fready = false;
  g_menu = ui::Dialog();
}

int count() { return g_n; }
int selected() { return g_sel; }
bool busy() { return g_busy; }
const char* message() { return g_msg; }
const char* headline_title(int i) { return g_h && i >= 0 && i < g_n ? g_h[i].title : ""; }
const char* headline_link(int i) { return g_h && i >= 0 && i < g_n ? g_h[i].link : ""; }
int feed_count() { return g_nf; }
FeedsPhase feeds_phase() { return g_fph; }
int feeds_selected() { return g_fsel; }
const char* feeds_message() { return g_fmsg; }

const ui::Screen news_screen = {enter, key, tick, draw, leave};
const ui::Screen feeds_screen = {fenter, fkey, nullptr, fdraw, fleave};

}  // namespace news
}  // namespace apps
