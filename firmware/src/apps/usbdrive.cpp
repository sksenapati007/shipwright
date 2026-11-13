#include "apps/usbdrive.h"

#include "hal/ble.h"
#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "hal/usb.h"
#include "ui/widgets.h"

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

void UsbDrive::draw(gfx::Target& t) const {
  using gfx::Font;
  t.clear();
  ui::widgets::draw_status(t, "USB drive");
  int y = ui::widgets::STATUS_H + 24;
  const int lh = t.line_h(Font::Body) + 6;
  auto line = [&](const char* s, Font f = Font::Body) {
    t.text(24, y, s, f);
    y += t.line_h(f) + 6;
  };
  const char* footer = "";
  switch (phase_) {
    case Phase::Confirm:
      line("Share the card with a computer?", Font::Bold);
      y += lh / 2;
      line("Wi-Fi and Bluetooth are turned off.");
      line("The reader pauses until you eject.");
      line("It restarts when you are done.");
      footer = "Ok: start      Back: cancel";
      break;
    case Phase::Active: {
      line("USB drive is on", Font::Bold);
      y += lh / 2;
      const hal::usb::Msc s = hal::usb::msc_state();
      line(s == hal::usb::Msc::Connected ? "Connected to a computer." : "Waiting for a computer...");
      line("Eject the disk on the computer");
      line("when you are done.");
      footer = "Back: stop and restart";
      break;
    }
    case Phase::Failed:
      line("Could not start the USB drive", Font::Bold);
      y += lh / 2;
      line("The card is available again.");
      footer = "Ok or Back: return";
      break;
  }
  ui::widgets::draw_footer(t, footer);
}

}  // namespace apps
