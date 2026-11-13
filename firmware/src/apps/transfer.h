// Transfer menu (plan 2.10, Phase 5C). Phase 2 shell: lists the transfer methods and opens USB Drive. The Wi-Fi
// page is added by task 5C. Portable.
#pragma once
#include <stdint.h>

#include "input/keys.h"
#include "ui/dl.h"

namespace apps {

class Transfer {
 public:
  enum class Action : uint8_t { Stay, Back, OpenUsbDrive };
  static constexpr int COUNT = 2;  // "USB drive", "Wi-Fi transfer" (not available yet)

  void enter() { sel_ = 0; }
  Action key(input::Key k, bool held);
  void build(ui::DisplayList& dl) const;  // the whole frame; the shell screen renders it with ui::render
  int selected() const { return sel_; }

 private:
  int sel_ = 0;
};

}  // namespace apps
