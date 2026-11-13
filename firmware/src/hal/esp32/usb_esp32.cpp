// Device USB Drive HAL. Phase 0 stub. This file is the only one allowed to touch the USB peripheral (S4).
#include <esp_system.h>

#include "hal/usb.h"

namespace hal::usb {
bool msc_start() { return false; }  // ponytail: stub, Phase 2 wraps UsbMassStorage behind its confirm screen
Msc msc_state() { return Msc::Idle; }
bool msc_host_suspended() { return false; }
[[noreturn]] void msc_stop_and_restart() {
  // ponytail: plain restart, Phase 2 hands USB back to Serial/JTAG first (CrossPoint handoff function, see NOTICE)
  esp_restart();
  for (;;) {
  }
}
}  // namespace hal::usb
