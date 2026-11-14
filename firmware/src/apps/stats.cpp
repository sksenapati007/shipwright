// Reading Stats (Phase 8.5 N1): title "Reading Stats"; a boxed "All Books" section (Sessions, Reading Time, Pages/Min, Avg
// Session, Reading Streak, Books Read in a 3 x 2 grid), a boxed "Time of Day" section (four solid bars) and a boxed
// "Day of Week" section (seven bars, Mon..Sun). Back leaves, Ok goes Home. Figures come from sys::readstats::compute.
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

// Phase 8.5 layout: three boxed sections on the grid (all numbers here: ui/layout.h has none for this screen).
// ponytail: geometry lives here, upgrade path: move into ui/layout.h.
constexpr int kTop = 12;           // top bar to the first box
constexpr int kBoxGap = 12;        // between boxes
constexpr int kPad = 12;           // inside a box
constexpr int kHeadH = 36;         // heading band inside a box
constexpr int kBoxW = L::CONTENT_W;
constexpr int kInnerW = kBoxW - 2 * kPad;
constexpr int kCols = 3, kGridRowH = 64;
constexpr int kBarMax = 96;        // tallest bar
constexpr int kValueGap = 4;       // value label to bar top
constexpr int kBase = 2;           // empty bars keep a stub this tall
const char* const kWeek3[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};

int minutes(int s) { return (s + 30) / 60; }

void fmt_dur(char* out, size_t cap, int s) {
  const int m = minutes(s);
  if (m >= 60) snprintf(out, cap, "%dh %02dm", m / 60, m % 60);
  else snprintf(out, cap, "%dm", m);
}
// Short form for bar tops: "45m", "1.5h".
void fmt_short(char* out, size_t cap, int s) {
  const int m = minutes(s);
  if (m >= 60) snprintf(out, cap, "%d.%dh", m / 60, (m % 60) * 10 / 60);
  else snprintf(out, cap, "%dm", m);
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
  else if (k == input::Key::Ok) shell::stack().pop_to_root();  // Home
}

// A framed box with its heading; returns the y of the first row inside.
int box(Painter& p, int y, int h, const char* head) {
  p.target().frame(L::MARGIN, y, kBoxW, h, 2);
  p.text(L::MARGIN + kPad, y + L::center(kHeadH, p.line_h(Font::BodyBold)) + 2, head, Font::BodyBold);
  return y + kHeadH;
}

// A column chart inside a box: `n` solid bars, value on top, name below. Returns the box height.
int chart_h(Painter& p) {
  return kHeadH + p.line_h(Font::Small) + kValueGap + kBarMax + 8 + p.line_h(Font::Small) + kPad;
}
void draw_chart(Painter& p, int y0, int n, const int* v, const char* const* names, int bar_w) {
  gfx::Target& t = p.target();
  int mx = 0;
  for (int i = 0; i < n; i++) mx = v[i] > mx ? v[i] : mx;
  if (mx < 1) mx = 1;
  const int pitch = kInnerW / n;
  const int x0 = L::MARGIN + kPad + (kInnerW - pitch * n) / 2 + (pitch - bar_w) / 2;
  const int base = y0 + p.line_h(Font::Small) + kValueGap + kBarMax;
  for (int i = 0; i < n; i++) {
    const int x = x0 + i * pitch;
    int h = (int)((int64_t)v[i] * kBarMax / mx);
    if (v[i] > 0 && h < 3) h = 3;
    if (h > 0) t.fill(x, base - h, bar_w, h, gfx::Ink::Black);
    else t.fill(x, base - kBase, bar_w, kBase, gfx::Ink::Black);
    if (v[i] > 0) {
      char s[12];
      fmt_short(s, sizeof s, v[i]);
      p.text_centered(x + bar_w / 2, base - h - kValueGap - p.line_h(Font::Small), s, Font::Small);
    }
    p.text_centered(x + bar_w / 2, base + 8, names[i], Font::Small);
  }
  t.hline(L::MARGIN + kPad, base, kInnerW, 1);
}

void draw() {
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Reading Stats");
  int y = L::TOP_H;
  if (!g_ok) {
    sysui::draw_para(p, L::MARGIN, y + 20, L::CONTENT_W, "Reading stats are stored on the SD card. Insert one first.");
    sysui::hint_bar(p, "back", "home", "", "");
    return;
  }
  y += kTop;
  // ---- All Books: six figures, three across, two rows
  {
    const int h = kHeadH + 2 * kGridRowH + kPad - 4;
    int gy = box(p, y, h, "All Books");
    const char* const labels[6] = {"Sessions", "Reading Time", "Pages/Min", "Avg Session", "Reading Streak", "Books Read"};
    char val[6][24];
    snprintf(val[0], sizeof val[0], "%d", g_st.sessions);
    fmt_dur(val[1], sizeof val[1], g_st.total_s);
    if (g_st.total_s >= 60 && g_st.total_pages > 0) {
      const int ppm10 = (int)((int64_t)g_st.total_pages * 600 / g_st.total_s);
      snprintf(val[2], sizeof val[2], "%d.%d", ppm10 / 10, ppm10 % 10);
    } else {
      snprintf(val[2], sizeof val[2], "-");
    }
    if (g_st.sessions > 0) fmt_dur(val[3], sizeof val[3], g_st.avg_session_s);
    else snprintf(val[3], sizeof val[3], "-");
    snprintf(val[4], sizeof val[4], "%d %s", g_st.streak, g_st.streak == 1 ? "day" : "days");
    snprintf(val[5], sizeof val[5], "%d", g_st.books_finished);
    static const int kColX[kCols] = {0, 150, 300};  // "Reading Streak" is the widest label: columns are not equal
    for (int i = 0; i < 6; i++) {
      const int cx = L::MARGIN + kPad + kColX[i % kCols];
      const int cy = gy + (i / kCols) * kGridRowH;
      p.text(cx, cy, val[i], Font::BodyBold);
      p.text(cx, cy + p.line_h(Font::BodyBold), labels[i], Font::Small);
    }
    y += h + kBoxGap;
  }
  // ---- Time of Day: four bars
  {
    const int h = chart_h(p);
    const int gy = box(p, y, h, "Time of Day");
    static const char* const names[R::kTodCount] = {"Morning", "Afternoon", "Evening", "Night"};
    draw_chart(p, gy, R::kTodCount, g_st.tod_s, names, 56);
    y += h + kBoxGap;
  }
  // ---- Day of Week: Monday to Sunday
  {
    const int h = chart_h(p);
    const int gy = box(p, y, h, "Day of Week");
    int v[7];
    for (int i = 0; i < 7; i++) v[i] = g_st.wd_s[(i + 1) % 7];  // wd_s is Sunday first
    draw_chart(p, gy, 7, v, kWeek3, 36);
  }
  sysui::hint_bar(p, "back", "home", "", "");
}

}  // namespace
}  // namespace stats

namespace shell {
const ui::Screen stats_screen = {stats::enter, stats::key, nullptr, stats::draw, nullptr};
}  // namespace shell
}  // namespace apps
