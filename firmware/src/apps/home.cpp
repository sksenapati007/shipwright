// Home: the built-in apps as a list (plan 2.4). Ships join this list in Phase 4; entries whose app lands in a later
// phase are shown with "soon" so the layout is the final one.
#include <stdio.h>

#include "apps/shell.h"
#include "gfx/target.h"
#include "hal/display.h"
#include "ui/widgets.h"
#include "version.h"

namespace apps {
namespace shell {
namespace {

struct Item {
  const char* label;
  const ui::Screen* screen;  // nullptr: not built yet
  bool needs_card;
};

// ponytail: static table, Library/Ships are placeholders until Phases 3-5; replace by a registry the apps add to.
const Item kItems[] = {
    {"Library", &library_screen, true}, {"Ships", nullptr, true},          {"Transfer", &transfer_screen, true},
    {"Settings", &settings_screen, false}, {"Diagnostics", &diagnostics_screen, false},
};
constexpr int kCount = (int)(sizeof kItems / sizeof kItems[0]);

ui::ListView g_list;

void row(void*, int i, ui::ListView::Row* out) {
  const Item& it = kItems[i];
  out->label = it.label;
  const bool blocked = it.needs_card && !has_card();
  out->value = blocked ? "needs SD card" : (it.screen ? nullptr : "soon");
}

void enter() {
  g_list.set(kCount, row, nullptr);
  mark_dirty();
}

void key(input::Key k, bool held) {
  if (held) return;
  if (g_list.key(k)) mark_dirty();
  if (k == input::Key::Ok) {
    const Item& it = kItems[g_list.selected()];
    if (it.screen && !(it.needs_card && !has_card())) push(it.screen);
  }
}

void draw() {
  ui::Canvas c(hal::display::fb());
  gfx::Target t(hal::display::fb());
  t.clear();
  char st[64];
  status_text(st, sizeof st);
  ui::widgets::draw_status(t, st);
  int y = ui::widgets::STATUS_H + 12;
  if (!has_card()) {
    t.frame(16, y, gfx::W - 32, 78, 2);
    t.text(32, y + 10, "No SD card", gfx::Font::Bold);
    t.text(32, y + 42, "Insert a card to use Library and Ships.", gfx::Font::Small);
    y += 94;
  }
  g_list.draw(c, 8, y, gfx::W - 16, gfx::H - ui::widgets::FOOTER_H - y);
  ui::widgets::draw_footer(t, "Ok open    Prev/Next move    Power sleep");
}

}  // namespace

void home_reset() {
  g_list = ui::ListView();
  library_reset();
}

const ui::Screen home_screen = {enter, key, nullptr, draw, nullptr};

}  // namespace shell
}  // namespace apps
