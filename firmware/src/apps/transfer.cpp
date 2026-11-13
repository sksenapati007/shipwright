#include "apps/transfer.h"

#include "apps/sysui.h"
#include "hal/display.h"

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

// Chrome frame (the shell screen draws this; build() below is the flow-layout form kept for tests and fallbacks).
void draw_transfer(const Transfer& t) {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Transfer");
  int y = ui::chrome::Painter::content_rect().y;
  sysui::Row r;
  r.two_line = true;
  r.rule = true;
  r.icon = "usb";
  r.label = "USB drive";
  r.sub = "Share the card with a computer";
  r.selected = t.selected() == 0;
  y += sysui::draw_row(p, y, r);
  r.icon = "wifi";
  r.label = "Wi-Fi transfer";
  r.sub = "Coming soon";
  r.selected = t.selected() == 1;
  r.chevron = false;
  y += sysui::draw_row(p, y, r);
  sysui::hint_bar(p, "back", "open", "up", "down");
}

void Transfer::build(ui::DisplayList& dl) const {
  dl.status("Transfer");
  dl.item("USB drive", sel_ == 0);
  dl.item("Wi-Fi transfer", sel_ == 1, "soon");  // not available until task 5C
  dl.footer("Prev/Next move    Ok open    Back home");
}

}  // namespace apps
