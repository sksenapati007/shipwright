// Device USB Drive HAL. This file is the only one allowed to touch the USB peripheral (S4).
// Phase 1: only the boot-time PHY restore. The USB Drive itself is still a stub (Phase 2).
//
// usb_boot_restore_serial_jtag() is derived from CrossPoint Reader's handoffUsbOtgToSerialJtag()
// (src/platform/UsbSerialJtagHandoff.cpp, MIT). Only its register-clear lines are ported here; the pin driving, the
// bus-reset listener and the OTG teardown of the full handoff belong to Phase 2F. See NOTICE.
#include <esp_system.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/soc.h>
#include <soc/usb_serial_jtag_reg.h>

#include "hal/esp32/usb_boot.h"
#include "hal/usb.h"

void usb_boot_restore_serial_jtag() {
  // Deselect the software-selected PHY and the OTG pad, so the chip's default USB-Serial/JTAG owns the pins again.
  CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG,
                      RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL | RTC_CNTL_USB_PAD_ENABLE);
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_PHY_SEL | USB_SERIAL_JTAG_USB_PAD_ENABLE);
}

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
