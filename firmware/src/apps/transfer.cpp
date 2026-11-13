#include "apps/transfer.h"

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

void Transfer::build(ui::DisplayList& dl) const {
  dl.status("Transfer");
  dl.item("USB drive", sel_ == 0);
  dl.item("Wi-Fi transfer", sel_ == 1, "soon");  // not available until task 5C
  dl.footer("Prev/Next move    Ok open    Back home");
}

}  // namespace apps
