// Settings (plan 2.6, 2.5): the knobs this phase has. Prev/Next (or Left/Right) move, Ok changes the value, Back
// returns. Every change is saved at once (no card: kept in memory only). "Calibrate fast ink" opens the calibration.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps/settings.h"

#include "apps/shell.h"
#include "gfx/target.h"
#include "hal/display.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "ui/dl.h"
#include "ui/dl_render.h"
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

constexpr int kIdleSteps[4] = {2, 5, 10, 30};  // minutes (plan 2.6)
constexpr int kCleanSteps[4] = {4, 8, 16, 30};

enum Row { kTz, kIdle, kUsb, kClean, kFast, kDiag, kAbout, kRows };

char g_vals[kRows][32];
ui::ListView g_list;  // selection only; the rows are drawn from a display list
ui::DisplayList g_dl;
bool g_dl_ok = false;
int g_scroll = 0;

int next_step(const int* steps, int n, int cur) {
  for (int i = 0; i < n; i++)
    if (steps[i] == cur) return steps[(i + 1) % n];
  return steps[0];
}

void row(void*, int i, ui::ListView::Row* out) {
  static const char* const labels[kRows] = {"Time zone", "Sleep after", "Stay awake on USB", "Full refresh every",
                                            "Fast ink", "Diagnostics", "About"};
  out->label = labels[i];
  char* v = g_vals[i];
  v[0] = 0;
  switch (i) {
    case kTz: {
      const int32_t m = load_tz().offset_min;
      snprintf(v, sizeof g_vals[0], "UTC%c%02d:%02d", m < 0 ? '-' : '+', abs(m) / 60, abs(m) % 60);
      break;
    }
    case kIdle: snprintf(v, sizeof g_vals[0], "%lu min", (unsigned long)idle_timeout_min()); break;
    case kUsb: snprintf(v, sizeof g_vals[0], "%s", sys::settings::get_int("sleep.usb_awake", 1) ? "on" : "off"); break;
    case kClean: snprintf(v, sizeof g_vals[0], "%d pages", (int)display_config().clean_every); break;
    case kFast: snprintf(v, sizeof g_vals[0], "%s, calibrate", sys::settings::get_bool("disp.fast") ? "on" : "off"); break;
    case kAbout: snprintf(v, sizeof g_vals[0], "%s", version::VERSION); break;
    default: break;
  }
  out->value = v[0] ? v : nullptr;
}

void activate(int i) {
  switch (i) {
    case kTz: {  // whole hours, -12..+14, wrapping
      timeutil::Tz tz = load_tz();
      int h = tz.offset_min / 60 + 1;
      if (h > 14) h = -12;
      tz.offset_min = h * 60;
      tz.next_change_unix = 0;  // a manual change drops Harbor's DST schedule
      tz.next_offset_min = tz.offset_min;
      store_tz(tz);
      break;
    }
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
    case kDiag: push(&diagnostics_screen); return;
    default: return;
  }
  sys::settings::save();
  mark_dirty();
}

void enter() {
  g_dl_ok = g_dl.alloc();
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

void leave() {
  g_dl.release();
  g_dl_ok = false;
}

void draw() {
  if (!g_dl_ok) return;  // no PSRAM for the frame: the shell stays usable, Back still works
  g_dl.clear();
  g_dl.status("Settings");
  for (int i = 0; i < kRows; i++) {
    ui::ListView::Row r;
    row(nullptr, i, &r);
    g_dl.item(r.label, i == g_list.selected(), r.value);
  }
  g_dl.footer("Ok change    Back home");
  g_scroll = ui::render(g_dl, hal::display::fb(), g_scroll).scroll;
}

}  // namespace

void settings_reset() {
  g_list = ui::ListView();
  g_dl.release();
  g_dl_ok = false;
  g_scroll = 0;
}

const ui::Screen settings_screen = {enter, key, nullptr, draw, leave};

}  // namespace shell
}  // namespace apps
