#include "apps/gmail.h"

#include <stdio.h>
#include <string.h>

#include "apps/shell.h"
#include "apps/sysui.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "net/gsnap.h"
#include "sys/timeutil.h"
#include "ui/widgets.h"

namespace apps {
namespace gmail {
namespace {

namespace G = net::gsnap;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

G::Mail* g_m = nullptr;  // PSRAM
int g_n = 0;
int64_t g_fetched = 0;
int g_sel = 0, g_top = 0;
bool g_detail = false, g_ready = false;

int64_t now_s() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }
void age_text(int64_t then, char* out, size_t cap) {
  const int64_t now = now_s();
  if (now <= 0 || then <= 0) {
    out[0] = 0;
    return;
  }
  timeutil::format_age(now, then, out, cap);
}

void free_block() {
  if (g_m) hal::power::psram_free_block(g_m);
  g_m = nullptr;
  g_n = 0;
  g_fetched = 0;
}

void enter() {
  g_ready = true;
  g_detail = false;
  g_n = 0;
  g_fetched = 0;
  if (!g_m) g_m = (G::Mail*)hal::power::psram_alloc(sizeof(G::Mail) * G::kMaxMail);
  if (g_m) {
    int n = 0;
    int64_t f = 0;
    if (G::load_mail(g_m, G::kMaxMail, &n, &f)) {
      g_n = n;
      g_fetched = f;
    }
  }
  if (g_sel >= g_n) g_sel = g_n ? g_n - 1 : 0;
  if (g_top > g_sel) g_top = g_sel;
  shell::mark_dirty();
}
void leave() {
  g_ready = false;
  g_detail = false;
  free_block();
}

void key(input::Key k, bool held) {
  if (held) return;
  switch (k) {
    case input::Key::Back:
      if (g_detail) g_detail = false;
      else {
        shell::pop();
        return;
      }
      break;
    case input::Key::Ok:
      if (g_n > 0) g_detail = true;
      break;
    case input::Key::Prev:
    case input::Key::Left:
      if (g_n > 0) g_sel = g_sel == 0 ? g_n - 1 : g_sel - 1;
      break;
    case input::Key::Next:
    case input::Key::Right:
      if (g_n > 0) g_sel = g_sel + 1 >= g_n ? 0 : g_sel + 1;
      break;
    default: return;
  }
  shell::mark_dirty();
}

void status(Painter& p) {
  char st[80] = "";
  if (g_n > 0) {
    char a[32];
    age_text(g_fetched, a, sizeof a);
    snprintf(st, sizeof st, "%d message%s%s%s", g_n, g_n == 1 ? "" : "s", a[0] ? " \xC2\xB7 updated " : "", a);
  }
  p.status_line(st);
}

void draw_list(Painter& p) {
  sysui::top_bar(p, "Gmail");
  const ui::chrome::Rect r = Painter::content_rect(true);
  if (!hal::fs::mounted()) {
    sysui::draw_card_state(p, r, sys::cardcheck::state());
    p.status_line("");
    sysui::hint_bar(p, "home", "", "", "");
    return;
  }
  if (g_n == 0) {
    sysui::draw_note(p, r, "gmail", "No mail yet", "Open Harbor, sign in to Google and send a Gmail snapshot.",
                     "This device never talks to Google.");
    p.status_line("");
    sysui::hint_bar(p, "home", "", "", "");
    return;
  }
  const int per = r.h / sysui::ROW2_H;
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + per) g_top = g_sel - per + 1;
  int y = r.y;
  for (int i = g_top; i < g_n && i < g_top + per; i++) {
    sysui::Row row;
    char sub[96], age[32];
    age_text(g_m[i].date, age, sizeof age);
    const char* from = g_m[i].from[0] ? g_m[i].from : "(unknown sender)";
    if (age[0]) snprintf(sub, sizeof sub, "%s \xC2\xB7 %s", from, age);
    else snprintf(sub, sizeof sub, "%s", from);
    row.label = g_m[i].subject;
    row.sub = sub;
    row.two_line = true;
    row.chevron = false;
    row.rule = true;
    row.selected = i == g_sel;
    y += sysui::draw_row(p, y, row);
  }
  status(p);
  sysui::hint_bar(p, "home", "open", "up", "down");
}

void draw_detail(Painter& p) {
  sysui::top_bar(p, "Message");
  const G::Mail& m = g_m[g_sel];
  const ui::chrome::Rect r = Painter::content_rect(true);
  int y = r.y + 12;
  y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, m.from[0] ? m.from : "(unknown sender)", Font::BodyBold);
  char age[32];
  age_text(m.date, age, sizeof age);
  if (age[0]) {
    p.text(L::MARGIN, y + 2, age, Font::Small);
    y += p.line_h(Font::Small) + 2;
  }
  y += 10;
  y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, m.subject, Font::LargeBold) + 12;
  if (m.snippet[0]) sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, m.snippet);
  char st[32];
  snprintf(st, sizeof st, "%d of %d", g_sel + 1, g_n);
  p.status_line(st);
  sysui::hint_bar(p, "back", "", "previous", "next");
}

void draw() {
  if (!g_ready) return;
  Painter p(hal::display::fb());
  p.target().clear();
  if (g_detail && g_m && g_sel < g_n) draw_detail(p);
  else draw_list(p);
}

}  // namespace

void reset() {
  free_block();
  g_sel = g_top = 0;
  g_detail = g_ready = false;
}

int count() { return g_n; }
int selected() { return g_sel; }
bool in_detail() { return g_detail; }
const char* subject(int i) { return g_m && i >= 0 && i < g_n ? g_m[i].subject : ""; }

const ui::Screen gmail_screen = {enter, key, nullptr, draw, leave};

}  // namespace gmail
}  // namespace apps
