#include "apps/stats.h"

#include <stdio.h>
#include <string.h>

#include "apps/settings.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "sys/readstats.h"

namespace apps {
namespace stats {
namespace {
namespace R = sys::readstats;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

R::Stats g_st;
bool g_ok = false;

// Bar chart geometry, on the layout grid: seven columns across the content width.
constexpr int kPitch = L::CONTENT_W / kBarCount;  // 64
constexpr int kBarW = 40;
constexpr int kChartH = 150;     // value labels, bars and the baseline
constexpr int kLabelH = 26;      // weekday names below the baseline
constexpr int kBarMax = 92;      // tallest bar
constexpr int kValueGap = 4;     // value label to bar top
const char* const kDay3[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

int minutes(int s) { return (s + 30) / 60; }

void fmt_min(char* out, size_t cap, int m) {
  if (m >= 60) snprintf(out, cap, "%dh %02dm", m / 60, m % 60);
  else snprintf(out, cap, "%d min", m);
}

void enter() {
  const timeutil::Tz tz = shell::load_tz();
  const int64_t now = hal::clock::now();
  R::set_tz(tz);
  R::flush(now);  // an idle session from the reader is written before it is counted
  g_ok = R::compute(now, tz, &g_st);
  shell::mark_dirty();
}

void key(input::Key k, bool held) {
  if (held) return;
  if (k == input::Key::Back) shell::pop();
}

void draw_bars(Painter& p, int y) {
  gfx::Target& t = p.target();
  int mx = 0;
  for (int i = 0; i < kBarCount; i++) mx = g_st.day_s[i] > mx ? g_st.day_s[i] : mx;
  if (mx < 1800) mx = 1800;  // a quiet week does not stretch a few minutes to full height
  const int x0 = L::MARGIN + (L::CONTENT_W - kPitch * kBarCount) / 2 + (kPitch - kBarW) / 2;
  const int base = y + kChartH;
  for (int i = 0; i < kBarCount; i++) {
    const int x = x0 + i * kPitch;
    const bool today = i == kBarCount - 1;
    int h = (int)((int64_t)g_st.day_s[i] * kBarMax / mx);
    if (g_st.day_s[i] > 0 && h < 3) h = 3;
    if (h > 0) t.fill(x, base - h, kBarW, h, gfx::Ink::Black);
    else t.fill(x, base - 2, kBarW, 2, gfx::Ink::Gray);  // an empty day keeps a stub so the row reads as seven days
    if (g_st.day_s[i] > 0) {
      char v[8];
      snprintf(v, sizeof v, "%d", minutes(g_st.day_s[i]));
      p.text_centered(x + kBarW / 2, base - h - kValueGap - p.line_h(Font::Small), v, Font::Small);
    }
    const int wd = ((g_st.weekday - (kBarCount - 1 - i)) % 7 + 7) % 7;
    p.text_centered(x + kBarW / 2, base + 6, kDay3[wd], today ? Font::SmallBold : Font::Small);
  }
  t.hline(L::MARGIN, base, L::CONTENT_W, 1);
}

void draw() {
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Reading stats");
  int y = L::TOP_H;
  if (!g_ok) {
    sysui::draw_para(p, L::MARGIN, y + 20, L::CONTENT_W, "Reading stats are stored on the SD card. Insert one first.");
    sysui::hint_bar(p, "back", "", "", "");
    return;
  }
  char buf[48], trail[40];
  y += sysui::draw_section(p, y, "Today");
  {
    sysui::Row row;
    fmt_min(buf, sizeof buf, minutes(g_st.today_s));
    snprintf(trail, sizeof trail, "%d %s", g_st.today_pages, g_st.today_pages == 1 ? "page" : "pages");
    row.icon = "chart";
    row.label = buf;
    row.trail = trail;
    row.chevron = false;
    row.rule = true;
    y += sysui::draw_row(p, y, row);
  }
  {
    char tot[16], head[40];
    fmt_min(tot, sizeof tot, minutes(g_st.week_s));
    snprintf(head, sizeof head, "This week \xC2\xB7 %s", tot);
    y += sysui::draw_section(p, y, head);
  }
  y += 8;
  draw_bars(p, y);
  y += kChartH + kLabelH + 8;
  {
    sysui::Row row;
    snprintf(buf, sizeof buf, "Streak");
    snprintf(trail, sizeof trail, "%d %s", g_st.streak, g_st.streak == 1 ? "day" : "days");
    row.icon = "flag";
    row.label = buf;
    row.trail = trail;
    row.chevron = false;
    row.rule = true;
    y += sysui::draw_row(p, y, row);
  }
  y += sysui::draw_section(p, y, "Top books");
  const int bottom = L::SCREEN_H - L::HINT_H;
  char labels[R::kTopBooks][R::kTitleCap + 8];
  char trails[R::kTopBooks][16];
  for (int i = 0; i < g_st.ntop && y + sysui::ROW1_H <= bottom; i++) {
    sysui::Row row;
    if (g_st.top[i].title[0]) snprintf(labels[i], sizeof labels[i], "%s", g_st.top[i].title);
    else snprintf(labels[i], sizeof labels[i], "Book %s", g_st.top[i].id8);
    fmt_min(trails[i], sizeof trails[i], minutes(g_st.top[i].seconds));
    row.icon = "book";
    row.label = labels[i];
    row.trail = trails[i];
    row.chevron = false;
    row.rule = true;
    y += sysui::draw_row(p, y, row);
  }
  if (g_st.ntop == 0)
    sysui::draw_para(p, L::MARGIN, y + 12, L::CONTENT_W, "No reading yet. Books you read are listed here.");
  sysui::hint_bar(p, "back", "", "", "");
}

}  // namespace
}  // namespace stats

namespace shell {
const ui::Screen stats_screen = {stats::enter, stats::key, nullptr, stats::draw, nullptr};
}  // namespace shell
}  // namespace apps
