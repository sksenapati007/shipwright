#include "apps/transfer.h"

#include "ui/widgets.h"

namespace apps {

Transfer::Action Transfer::key(input::Key k, bool) {
  switch (k) {
    case input::Key::Prev:
    case input::Key::Left: sel_ = (sel_ + COUNT - 1) % COUNT; break;
    case input::Key::Next:
    case input::Key::Right: sel_ = (sel_ + 1) % COUNT; break;
    case input::Key::Back: return Action::Back;
    case input::Key::Ok:
      if (sel_ == 0) return Action::OpenUsbDrive;
      break;  // ponytail: Wi-Fi transfer is a dead row until task 5C, upgrade by returning Action::OpenWifi
    default: break;
  }
  return Action::Stay;
}

void Transfer::draw(gfx::Target& t) const {
  using gfx::Font;
  t.clear();
  ui::widgets::draw_status(t, "Transfer");
  static const char* const names[COUNT] = {"USB drive", "Wi-Fi transfer (not available yet)"};
  int y = ui::widgets::STATUS_H + 16;
  const int rh = t.line_h(Font::Body) + 24;
  for (int i = 0; i < COUNT; i++) {
    if (i == sel_) t.fill(0, y, gfx::W, rh, gfx::Ink::Black);
    t.text(24, y + 12, names[i], Font::Body, i == sel_ ? gfx::Ink::White : (i == 0 ? gfx::Ink::Black : gfx::Ink::Gray));
    y += rh;
  }
  ui::widgets::draw_footer(t, "Prev/Next: move      Ok: open      Back: home");
}

}  // namespace apps
