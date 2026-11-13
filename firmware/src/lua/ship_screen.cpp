#include <climits>  // first: Phase 0 finding for files that include Lua headers

#include "lua/ship_screen.h"

#include <stdio.h>
#include <string.h>

#include "apps/settings.h"
#include "apps/shell.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "ui/dl.h"
#include "ui/dl_render.h"

namespace lua::ship_screen {
namespace {

char g_path[128] = {0};
bool g_want_open = false;
bool g_painted = false;  // the frame from the last draw() has been handed to the panel
bool g_live = false;     // a ship (or its error) is on this screen
int g_scroll = 0;
ui::DisplayList g_dl;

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

void shut() {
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
    api::open(g_path);  // a failure latches api::failed(); draw() shows the error
    g_live = true;
    g_scroll = 0;
    g_painted = false;
    if (api::exit_requested()) {
      leave_ship();
      return;
    }
  }
  g_painted = false;
  apps::shell::mark_dirty();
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
  const char* name = key_name(k);
  if (!name) return;
  g_painted = false;
  api::press(name, held);
  if (api::exit_requested()) {
    leave_ship();
    return;
  }
  apps::shell::mark_dirty();
}

void tick() {
  if (!g_live || api::failed()) return;
  bool changed = false;
  if (g_painted && api::has_later()) {
    g_painted = false;
    api::run_later();
    changed = true;
  }
  if (!api::failed() && api::pulse_due(hal::clock::millis())) {
    g_painted = false;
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
  g_dl.footer("Back leave");
}

void draw() {
  if (!g_live) return;
  if (!api::failed()) {
    g_dl.clear();
    api::render(g_dl);
  }
  if (api::failed()) build_error_frame();
  const ui::RenderInfo info = ui::render(g_dl, hal::display::fb(), g_scroll);
  g_scroll = info.scroll;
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
