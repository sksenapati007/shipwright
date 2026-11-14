// Settings (plan 2.6, 2.5): the knobs this phase has, as two-line rows (bold label, value under it) with icons on
// the Shipwright chrome, grouped General / Reading / System. Prev/Next (or Left/Right) move, Ok changes the value, Back
// returns. Reading keys (read by the reader): reader.font "mono"|"serif" (default mono), reader.spacing
// "normal"|"roomy" (default roomy). Every change is saved at once (no card: kept in memory only). "Calibrate fast ink" opens the calibration.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps/settings.h"

#include "apps/shell.h"
#include "apps/sysui.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/net.h"
#include "apps/wifi.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "ui/widgets.h"
#include "version.h"

namespace apps {
namespace shell {

// Manual timezone offset: the stored "tz" object keeps its next_change fields (Harbor writes them); only offset_min
// is edited here. ponytail: a hand-rolled number search in the raw JSON, fine for the three-field object we write.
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
  tz.offset_min = (int32_t)num("\"offset_min\"", 0);
  tz.next_change_unix = num("\"next_change_unix\"", 0);
  tz.next_offset_min = (int32_t)num("\"next_offset_min\"", 0);
  return tz;
}

void store_tz(const timeutil::Tz& tz) {
  char buf[128];
  snprintf(buf, sizeof buf, "{\"offset_min\":%ld,\"next_change_unix\":%lld,\"next_offset_min\":%ld}", (long)tz.offset_min,
           (long long)tz.next_change_unix, (long)tz.next_offset_min);
  sys::settings::set_raw("tz", buf);
}

namespace {

// ---- Time page (Settings > Time): time zone, 12/24-hour, set the clock over Wi-Fi ----
enum TimeRow { kTimeTz, kTimeFmt, kTimeSync, kTimeRows };
char g_tvals[kTimeRows][40];
char g_sync_msg[40];  // result of the last "Set from internet" this visit
ui::ListView g_tlist;

void tz_text(char* v, size_t n) {
  const int32_t m = load_tz().offset_min;
  snprintf(v, n, "UTC%c%02d:%02d", m < 0 ? '-' : '+', abs(m) / 60, abs(m) % 60);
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

void time_row(int i, ui::ListView::Row* out) {
  static const char* const labels[kTimeRows] = {"Time zone", "Clock format", "Set from internet"};
  out->label = labels[i];
  char* v = g_tvals[i];
  v[0] = 0;
  switch (i) {
    case kTimeTz: tz_text(v, sizeof g_tvals[0]); break;
    case kTimeFmt: snprintf(v, sizeof g_tvals[0], "%s", sys::settings::get_bool("clock.24h") ? "24-hour" : "12-hour"); break;
    case kTimeSync: snprintf(v, sizeof g_tvals[0], "%s", g_sync_msg[0] ? g_sync_msg : "Needs Wi-Fi"); break;
    default: break;
  }
  out->value = v;
}
void time_enter() {
  g_sync_msg[0] = 0;
  g_tlist.set(kTimeRows, [](void*, int i, ui::ListView::Row* o) { time_row(i, o); }, nullptr);
  mark_dirty();
}
void time_key(input::Key k, bool held) {
  if (held) return;
  if (k == input::Key::Back) {
    pop();
    return;
  }
  if (g_tlist.key(k)) mark_dirty();
  if (k != input::Key::Ok) return;
  switch (g_tlist.selected()) {
    case kTimeTz: {
      const timeutil::Tz tz = load_tz();
      store_tz(timeutil::with_manual_offset(tz, timeutil::next_manual_offset_min(tz.offset_min)));
      break;
    }
    case kTimeFmt: sys::settings::set_bool("clock.24h", !sys::settings::get_bool("clock.24h")); break;
    case kTimeSync: sync_now(); break;
    default: return;
  }
  sys::settings::save();
  mark_dirty();
}
void time_draw() {
  using ui::chrome::Painter;
  static const char* const kIcons[kTimeRows] = {"clock", "clock", "wifi"};
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Time");
  int y = Painter::content_rect().y;
  char now[24];
  clock_text(now, sizeof now);
  char z[16], line[64];
  tz_text(z, sizeof z);
  snprintf(line, sizeof line, "Now %s, %s", now, z);
  y = sysui::draw_para(p, ui::chrome::MARGIN, y + 8, gfx::W - 2 * ui::chrome::MARGIN, line) + 8;
  for (int i = 0; i < kTimeRows; i++) {
    ui::ListView::Row r;
    time_row(i, &r);
    sysui::Row sr;
    sr.icon = kIcons[i];
    sr.label = r.label;
    sr.sub = r.value;
    sr.two_line = true;
    sr.selected = i == g_tlist.selected();
    sr.chevron = false;
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  sysui::hint_bar(p, "back", "change", "up", "down");
}
const ui::Screen time_screen = {time_enter, time_key, nullptr, time_draw, nullptr};

constexpr int kIdleSteps[4] = {2, 5, 10, 30};  // minutes (plan 2.6)
constexpr int kCleanSteps[4] = {4, 8, 16, 30};

enum Row { kTime, kIdle, kUsb, kClean, kFast, kFont, kSpacing, kDiag, kAbout, kRows };

char g_vals[kRows][32];
ui::ListView g_list;  // selection only; the rows are drawn from a display list
bool g_active = false;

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

int next_step(const int* steps, int n, int cur) {
  for (int i = 0; i < n; i++)
    if (steps[i] == cur) return steps[(i + 1) % n];
  return steps[0];
}

void row(void*, int i, ui::ListView::Row* out) {
  static const char* const labels[kRows] = {"Time", "Sleep after", "Stay awake on USB", "Full refresh every",
                                            "Fast ink", "Font", "Line spacing", "Diagnostics", "About"};
  out->label = labels[i];
  char* v = g_vals[i];
  v[0] = 0;
  switch (i) {
    case kTime: {
      char z[16];
      tz_text(z, sizeof z);
      snprintf(v, sizeof g_vals[0], "%s, %s", z, sys::settings::get_bool("clock.24h") ? "24-hour" : "12-hour");
      break;
    }
    case kIdle: snprintf(v, sizeof g_vals[0], "%lu min", (unsigned long)idle_timeout_min()); break;
    case kUsb: snprintf(v, sizeof g_vals[0], "%s", sys::settings::get_int("sleep.usb_awake", 1) ? "on" : "off"); break;
    case kClean: snprintf(v, sizeof g_vals[0], "%d pages", (int)display_config().clean_every); break;
    case kFast: snprintf(v, sizeof g_vals[0], "%s, calibrate", sys::settings::get_bool("disp.fast") ? "on" : "off"); break;
    case kFont: snprintf(v, sizeof g_vals[0], "%s", serif() ? "Serif" : "Mono"); break;
    case kSpacing: snprintf(v, sizeof g_vals[0], "%s", roomy() ? "Roomy" : "Normal"); break;
    case kDiag: snprintf(v, sizeof g_vals[0], "Hardware and storage checks"); break;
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
    case kClean:
      sys::settings::set_int("disp.clean_every", next_step(kCleanSteps, 4, display_config().clean_every));
      policy().set_config(display_config());  // applies without a reboot
      break;
    case kFast:
      calibration().begin();
      push(&calibration_screen);
      return;
    case kFont: sys::settings::set_str("reader.font", serif() ? "mono" : "serif"); break;
    case kSpacing: sys::settings::set_str("reader.spacing", roomy() ? "normal" : "roomy"); break;
    case kDiag: push(&diagnostics_screen); return;
    default: return;
  }
  sys::settings::save();
  mark_dirty();
}

void enter() {
  g_active = true;
  g_list.set(kRows, row, nullptr);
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
  static const char* const kIcons[kRows] = {"clock", "moon", "usb", "sun", "settings", "book", "library", "gear", "anchor"};
  Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Settings");
  int y = Painter::content_rect().y;
  for (int i = 0; i < kRows; i++) {
    if (i == kTime) y += sysui::draw_section(p, y, "General");
    if (i == kFont) y += sysui::draw_section(p, y, "Reading");
    if (i == kDiag) y += sysui::draw_section(p, y, "System");
    ui::ListView::Row r;
    row(nullptr, i, &r);
    sysui::Row sr;
    sr.icon = kIcons[i];
    sr.label = r.label;
    sr.sub = r.value;
    sr.two_line = true;
    sr.selected = i == g_list.selected();
    sr.chevron = i == kTime || i == kFast || i == kDiag;
    sr.rule = true;
    y += sysui::draw_row(p, y, sr);
  }
  sysui::hint_bar(p, "back", "change", "up", "down");
}

}  // namespace

void settings_reset() {
  g_list = ui::ListView();
  g_tlist = ui::ListView();
  g_active = false;
}

const ui::Screen settings_screen = {enter, key, nullptr, draw, leave};

}  // namespace shell
}  // namespace apps
