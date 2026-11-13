#include "apps/usbdrive.h"

#include "hal/ble.h"
#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "hal/usb.h"

namespace apps {

void UsbDrive::enter() {
  phase_ = Phase::Confirm;
  suspended_ = false;
}

void UsbDrive::start() {
  // Radios first (they use heap and the SD-less bus is irrelevant to them), then the card, then the export.
  hal::net::wifi_off();
  hal::ble::stop();
  hal::fs::unmount();
  if (hal::usb::msc_start()) {
    phase_ = Phase::Active;
    suspended_ = false;
    return;
  }
  hal::fs::mount();  // the card is ours again
  phase_ = Phase::Failed;
}

UsbDrive::Result UsbDrive::key(input::Key k, bool) {
  switch (phase_) {
    case Phase::Confirm:
      if (k == input::Key::Ok) start();
      else if (k == input::Key::Back) return Result::Close;
      break;
    case Phase::Active:
      if (k == input::Key::Back) hal::usb::msc_stop_and_restart();
      break;
    case Phase::Failed:
      if (k == input::Key::Ok || k == input::Key::Back) return Result::Close;
      break;
  }
  return Result::Stay;
}

UsbDrive::Result UsbDrive::tick() {
  if (phase_ != Phase::Active) return Result::Stay;
  const hal::usb::Msc s = hal::usb::msc_state();
  if (s == hal::usb::Msc::Ejected || s == hal::usb::Msc::Error) hal::usb::msc_stop_and_restart();
  if (hal::usb::msc_host_suspended()) {
    const uint32_t now = hal::clock::millis();
    if (!suspended_) {
      suspended_ = true;
      suspended_since_ = now;
    } else if (now - suspended_since_ >= SUSPEND_LIMIT_MS) {
      hal::usb::msc_stop_and_restart();
    }
  } else {
    suspended_ = false;
  }
  return Result::Stay;
}

void UsbDrive::build(ui::DisplayList& dl) const {
  dl.status("USB drive");
  switch (phase_) {
    case Phase::Confirm:
      dl.heading("Share the card with a computer?");
      dl.space(12);
      dl.para("Wi-Fi and Bluetooth are turned off.");
      dl.para("The reader pauses until you eject.");
      dl.para("It restarts when you are done.");
      dl.footer("Ok start    Back cancel");
      break;
    case Phase::Active:
      dl.heading("USB drive is on");
      dl.space(12);
      dl.para(hal::usb::msc_state() == hal::usb::Msc::Connected ? "Connected to a computer."
                                                                : "Waiting for a computer...");
      dl.para("Eject the disk on the computer when you are done.");
      dl.footer("Back stop and restart");
      break;
    case Phase::Failed:
      dl.heading("Could not start the USB drive");
      dl.space(12);
      dl.para("The card is available again.");
      dl.footer("Ok or Back return");
      break;
  }
}

}  // namespace apps
