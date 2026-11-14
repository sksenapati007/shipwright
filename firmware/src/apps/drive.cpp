#include "apps/drive.h"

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
namespace drive {
namespace {

namespace G = net::gsnap;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

G::File* g_f = nullptr;  // PSRAM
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
void size_text(int64_t b, char* out, size_t cap) {
  if (b <= 0) out[0] = 0;
  else if (b < 1024) snprintf(out, cap, "%d B", (int)b);
  else if (b < 1024 * 1024) snprintf(out, cap, "%d KB", (int)((b + 1023) >> 10));
  else snprintf(out, cap, "%d.%d MB", (int)(b >> 20), (int)(((b & 0xFFFFF) * 10) >> 20));
}

void free_block() {
  if (g_f) hal::power::psram_free_block(g_f);
  g_f = nullptr;
  g_n = 0;
  g_fetched = 0;
}

void enter() {
  g_ready = true;
  g_detail = false;
  g_n = 0;
  g_fetched = 0;
  if (!g_f) g_f = (G::File*)hal::power::psram_alloc(sizeof(G::File) * G::kMaxFiles);
  if (g_f) {
    int n = 0;
    int64_t f = 0;
    if (G::load_drive(g_f, G::kMaxFiles, &n, &f)) {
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
    snprintf(st, sizeof st, "%d file%s%s%s", g_n, g_n == 1 ? "" : "s", a[0] ? " \xC2\xB7 updated " : "", a);
  }
  p.status_line(st);
}

// "Sheet . 12 KB . 3 hours ago", parts left out when unknown.
void meta_text(const G::File& f, char* out, size_t cap) {
  char sz[24], age[32];
  size_text(f.size, sz, sizeof sz);
  age_text(f.modified, age, sizeof age);
  const char* parts[3] = {f.type, sz, age};
  size_t n = 0;
  out[0] = 0;
  for (const char* s : parts) {
    if (!s[0]) continue;
    n += snprintf(out + n, cap - n, "%s%s", n ? " \xC2\xB7 " : "", s);
    if (n >= cap) {
      n = cap - 1;
      break;
    }
  }
}

void draw_list(Painter& p) {
  sysui::top_bar(p, "Drive");
  const ui::chrome::Rect r = Painter::content_rect(true);
  if (!hal::fs::mounted()) {
    sysui::draw_card_state(p, r, sys::cardcheck::state());
    p.status_line("");
    sysui::hint_bar(p, "home", "", "", "");
    return;
  }
  if (g_n == 0) {
    sysui::draw_note(p, r, "drive", "No files yet", "Open Harbor, sign in to Google and send a Drive snapshot.",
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
    char sub[96];
    meta_text(g_f[i], sub, sizeof sub);
    row.label = g_f[i].name;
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
  sysui::top_bar(p, "File");
  const G::File& f = g_f[g_sel];
  const ui::chrome::Rect r = Painter::content_rect(true);
  int y = r.y + 12;
  y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, f.name, Font::LargeBold) + 12;
  char sz[24], age[32];
  size_text(f.size, sz, sizeof sz);
  age_text(f.modified, age, sizeof age);
  const char* labels[3] = {"Type", "Size", "Modified"};
  const char* vals[3] = {f.type[0] ? f.type : "Unknown", sz[0] ? sz : "Unknown", age[0] ? age : "Unknown"};
  for (int i = 0; i < 3; i++) {
    y += sysui::draw_section(p, y, labels[i]);
    p.text(L::MARGIN, y + 6, vals[i], Font::Body);
    y += p.line_h(Font::Body) + 12;
  }
  char st[32];
  snprintf(st, sizeof st, "%d of %d", g_sel + 1, g_n);
  p.status_line(st);
  sysui::hint_bar(p, "back", "", "previous", "next");
}

void draw() {
  if (!g_ready) return;
  Painter p(hal::display::fb());
  p.target().clear();
  if (g_detail && g_f && g_sel < g_n) draw_detail(p);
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
const char* name(int i) { return g_f && i >= 0 && i < g_n ? g_f[i].name : ""; }

const ui::Screen drive_screen = {enter, key, nullptr, draw, leave};

}  // namespace drive
}  // namespace apps
