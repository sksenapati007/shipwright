#include <climits>  // first: Phase 0 finding for files that include Lua headers

#include "lua/ship_screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps/connections.h"
#include "apps/settings.h"
#include "apps/shell.h"
#include "gfx/sbm.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "lua/ship_meta.h"
#include "sys/timeutil.h"
#include "ui/chrome.h"
#include "ui/dl.h"
#include "ui/dl_render.h"
#include "input/keys.h"
#include "sys/tilt.h"

namespace lua::ship_screen {
namespace {

char g_path[128] = {0};
bool g_want_open = false;
bool g_painted = false;  // the frame from the last draw() has been handed to the panel
bool g_live = false;     // a ship (or its error) is on this screen
int g_scroll = 0;
char g_title[budget::SHIP_NAME_MAX + 1] = {0};  // @ship name for the top bar
ui::DisplayList g_dl;

// Pulse throttle: with no key press for kQuietAfterMs, ship.every pulses arrive at most once per kQuietPulseMs; the
// next key press restores the ship's own rate. A skipped pulse stays due (pulse_due is not consulted), so the first
// one after the gap is delivered once, not once per missed interval.
constexpr uint32_t kQuietAfterMs = 60000;
constexpr uint32_t kQuietPulseMs = 5000;
uint32_t g_last_key_ms = 0;
uint32_t g_last_pulse_ms = 0;

// Reads the first KB of the ship file and takes the @ship name (file stem when there is none).
void load_title(const char* path) {
  g_title[0] = 0;
  char head[1024];
  size_t n = 0;
  hal::fs::File* f = hal::fs::open(path, "r");
  if (f) {
    n = hal::fs::read(f, head, sizeof head);
    hal::fs::close(f);
  }
  ship_meta::Meta m;
  if (n > 0 && ship_meta::parse(head, n, &m)) {
    snprintf(g_title, sizeof g_title, "%s", m.name);
    return;
  }
  const char* base = strrchr(path, '/');
  base = base ? base + 1 : path;
  snprintf(g_title, sizeof g_title, "%s", base);
  char* dot = strrchr(g_title, '.');
  if (dot) *dot = 0;
}

const char* key_name(input::Key k) {
  switch (k) {
    case input::Key::Ok: return "ok";
    case input::Key::Left: return "left";
    case input::Key::Right: return "right";
    case input::Key::Prev: return "up";
    case input::Key::Next: return "down";
    default: return nullptr;
  }
}

// ui.picture(name): /ships/art/<name>.sbm, read on demand into one heap buffer that is freed when the ship closes.
// ponytail: one picture cached at a time (the render pass asks for the same name twice, measure then draw; a frame with
// two different pictures re-reads the card for each), no dithering or scaling; upgrade path: a small LRU in PSRAM.
uint8_t* g_pic = nullptr;
size_t g_pic_cap = 0;
char g_pic_name[48] = {0};
gfx::Sbm g_pic_sbm;
bool g_pic_ok = false;

void pic_free() {
  if (g_pic) hal::power::psram_free_block(g_pic);
  g_pic = nullptr;
  g_pic_cap = 0;
  g_pic_name[0] = 0;
  g_pic_ok = false;
}

const gfx::Sbm* load_picture(const char* name) {
  if (!name || !*name) return nullptr;
  if (g_pic_name[0] && !strcmp(name, g_pic_name)) return g_pic_ok ? &g_pic_sbm : nullptr;
  g_pic_ok = false;
  snprintf(g_pic_name, sizeof g_pic_name, "%s", name);
  if (strlen(name) >= sizeof g_pic_name || strchr(name, '/') || strchr(name, '.')) return nullptr;
  char path[96];
  snprintf(path, sizeof path, "/ships/art/%s.sbm", name);
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return nullptr;
  const size_t sz = hal::fs::size(f);
  if (sz < (size_t)gfx::SBM_HEADER || sz > gfx::sbm_size(gfx::SBM_MAX_W, gfx::SBM_MAX_H)) {
    hal::fs::close(f);
    return nullptr;
  }
  if (sz > g_pic_cap) {
    if (g_pic) hal::power::psram_free_block(g_pic);
    g_pic = nullptr;
    g_pic = (uint8_t*)hal::power::psram_alloc(sz);  // plan 1.6: app-owned large buffers go to PSRAM explicitly
    g_pic_cap = g_pic ? sz : 0;
  }
  const bool read_ok = g_pic && hal::fs::read(f, g_pic, sz) == sz;
  hal::fs::close(f);
  g_pic_ok = read_ok && gfx::sbm_parse(g_pic, sz, &g_pic_sbm);
  return g_pic_ok ? &g_pic_sbm : nullptr;
}

void shut() {
  pic_free();
  api::close();
  g_dl.release();
  g_live = false;
}

// Back, ship.exit(): the OS calls ship.dock() and leaves.
void leave_ship() {
  if (api::active() && !api::failed()) api::dock();
  shut();
  apps::shell::pop();
}

void enter() {
  if (g_want_open) {
    g_want_open = false;
    if (!g_dl.alloc()) {  // no memory for even the frame: leave rather than draw nothing
      apps::shell::pop();
      return;
    }
    api::set_tz(apps::shell::load_tz());
    ui::set_picture_loader(load_picture);
    pic_free();
    load_title(g_path);
    api::open(g_path);  // a failure latches api::failed(); draw() shows the error
    g_live = true;
    g_scroll = 0;
    g_painted = false;
    g_last_key_ms = g_last_pulse_ms = hal::clock::millis();
    if (api::exit_requested()) {
      leave_ship();
      return;
    }
  }
  g_painted = false;
  apps::shell::mark_dirty();
}

// ship.link(name): the ship asked to connect an account. Open Connections (the 8A screen lists acct.<name>).
void open_link_request() {
  char name[16];
  if (api::take_link(name, sizeof name)) apps::shell::push(&apps::shell::connections_screen);
}

void key(input::Key k, bool held) {
  if (!g_live) return;
  if (api::failed()) {
    if (k == input::Key::Back || k == input::Key::Ok) leave_ship();
    return;
  }
  if (k == input::Key::Back) {
    leave_ship();
    return;
  }
  // The arrow keys arrive on key-down (input::Keys); their hold is not sent, so a ship sees one press for one hold,
  // as before. held=true reaches a ship only for "ok".
  if (held && input::press_on_down(k)) return;
  g_last_key_ms = hal::clock::millis();
  const char* name = key_name(k);
  if (!name) return;
  g_painted = false;
  api::press(name, held);
  if (api::exit_requested()) {
    leave_ship();
    return;
  }
  open_link_request();
  apps::shell::mark_dirty();
}

void tick() {
  if (!g_live || api::failed()) return;
  sys::tilt::service::tick();  // idempotent with the shell loop's own call
  bool changed = false;
  if (g_painted && api::has_later()) {
    g_painted = false;
    api::run_later();
    open_link_request();
    changed = true;
  }
  const uint32_t now = hal::clock::millis();
  const bool quiet = (uint32_t)(now - g_last_key_ms) >= kQuietAfterMs;
  if (!api::failed() && !(quiet && (uint32_t)(now - g_last_pulse_ms) < kQuietPulseMs) && api::pulse_due(now)) {
    g_painted = false;
    g_last_pulse_ms = now;
    api::pulse();
    changed = true;
  }
  if (api::exit_requested() && !api::failed()) {
    leave_ship();
    return;
  }
  if (changed || api::failed()) apps::shell::mark_dirty();
}

void build_error_frame() {
  g_dl.clear();
  g_dl.heading("Ship stopped");
  g_dl.space(8);
  g_dl.para(api::error());
  g_dl.space(16);
  g_dl.note("The ship stopped. Saved data is untouched.");
  g_dl.footer("leave\tleave");
}

// Splits the frame's footer text into the four chrome hint labels. ui.hints joins labels with TAB; a footer written
// with ui.footer has no TAB and is drawn as one centred line.
struct Hints {
  char label[ui::chrome::HINT_SLOTS][40];
  char line[96];
  bool tabbed;
};
void split_hints(const char* text, Hints* h) {
  memset(h, 0, sizeof *h);
  if (!text) return;
  if (!strchr(text, '\t') && text[0]) {
    snprintf(h->line, sizeof h->line, "%s", text);
    return;
  }
  h->tabbed = true;
  int slot = 0;
  size_t n = 0;
  for (const char* p = text; *p && slot < ui::chrome::HINT_SLOTS; p++) {
    if (*p == '\t') {
      slot++;
      n = 0;
    } else if (n + 1 < sizeof h->label[0]) {
      h->label[slot][n++] = *p;
    }
  }
}

void paint_chrome(const Hints& h, const char* status_text) {
  ui::chrome::Painter p(hal::display::fb());
  ui::chrome::TopBar bar;
  bar.title = g_title;
  const hal::power::Batt b = hal::power::battery();
  if (b.ok) {
    bar.battery_pct = b.pct;
    bar.charging = b.charging;
  }
  if (hal::clock::rtc_ok()) {
    const timeutil::Civil c = timeutil::civil_from_unix(timeutil::local_time(apps::shell::load_tz(), hal::clock::now()));
    bar.hour = c.hour;
    bar.minute = c.minute;
  } else {
    bar.show_clock = false;
  }
  p.top_bar(bar);
  const char* labels[ui::chrome::HINT_SLOTS] = {h.label[0], h.label[1], h.label[2], h.label[3]};
  p.hint_bar(h.tabbed ? labels : nullptr);
  if (h.line[0]) {
    char t[96];
    p.fit(h.line, ui::chrome::Font::Small, gfx::W - 2 * ui::chrome::MARGIN, t, sizeof t);
    p.text((gfx::W - p.text_width(t, ui::chrome::Font::Small)) / 2,
           gfx::H - ui::chrome::HINT_H + 1 + (ui::chrome::HINT_H - 1 - p.line_h(ui::chrome::Font::Small)) / 2, t,
           ui::chrome::Font::Small);
  }
  if (status_text && status_text[0]) p.status_line(status_text);
}

void draw() {
  if (!g_live) return;
  if (!api::failed()) {
    g_dl.clear();
    api::render(g_dl);
  }
  if (api::failed()) build_error_frame();
  // The last ui.status and ui.footer/ui.hints of the frame drive the chrome; the display list always reserves both
  // bands so content never runs under the bars.
  char status_text[96] = {0};
  Hints hints;
  const char* footer = nullptr;
  bool has_status = false, has_footer = false;
  for (size_t i = 0; i < g_dl.count(); i++) {
    const ui::Entry& e = g_dl.at(i);
    if (e.op == ui::Op::Status) {
      has_status = true;
      snprintf(status_text, sizeof status_text, "%s", g_dl.str(e.s0) ? g_dl.str(e.s0) : "");
    } else if (e.op == ui::Op::Footer) {
      has_footer = true;
      footer = g_dl.str(e.s0);
    }
  }
  split_hints(has_footer ? footer : nullptr, &hints);
  if (!has_status) g_dl.status("");
  if (!has_footer) g_dl.footer("");
  const ui::chrome::Rect cr = ui::chrome::Painter::content_rect(has_status);
  const ui::Band band = {cr.y + 6, cr.y + cr.h};  // 6 px of air under the title bar
  const ui::RenderInfo info = ui::render(g_dl, hal::display::fb(), g_scroll, &band);
  g_scroll = info.scroll;
  paint_chrome(hints, status_text);
  g_painted = true;  // the shell shows the framebuffer right after draw(); later() runs on the next tick
}

void leave() {}

}  // namespace

const ui::Screen screen = {enter, key, tick, draw, leave};

void set_ship(const char* path) {
  snprintf(g_path, sizeof g_path, "%s", path ? path : "");
  g_want_open = true;
}

void reset() {
  g_want_open = false;
  g_painted = false;
  shut();
}

void dock_for_sleep() {
  if (!g_live) return;
  if (api::active() && !api::failed()) api::dock();
  shut();
}

bool active() { return g_live; }
api::Refresh take_refresh() { return api::take_refresh(); }

}  // namespace lua::ship_screen
