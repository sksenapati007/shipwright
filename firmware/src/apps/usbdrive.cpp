#include "apps/usbdrive.h"

#include "apps/sysui.h"
#include "hal/ble.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "sys/radio.h"
#include "hal/usb.h"

namespace apps {

void UsbDrive::enter() {
  phase_ = Phase::Confirm;
  suspended_ = false;
}

void UsbDrive::start() {
  // Radios first (they use heap and the SD-less bus is irrelevant to them), then the card, then the export.
  sys::radio::force_all_off();  // radios off and refcounts dropped (plan 1.7)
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

// Chrome frame (the shell screen draws this; build() below is the flow-layout form kept for tests and fallbacks).
void draw_usbdrive(const UsbDrive& u) {
  using ui::chrome::Font;
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "USB drive");
  const ui::chrome::Rect c = ui::chrome::Painter::content_rect();
  const int x = ui::chrome::MARGIN, w = gfx::W - 2 * ui::chrome::MARGIN;
  int y = c.y + 28;
  const char* heading = "";
  const char* l1 = "";
  const char* l2 = "";
  const char* l3 = "";
  switch (u.phase()) {
    case UsbDrive::Phase::Confirm:
      heading = "Share the card with a computer?";
      l1 = "Wi-Fi and Bluetooth are turned off.";
      l2 = "The reader pauses until you eject.";
      l3 = "It restarts when you are done.";
      sysui::hint_bar(p, "cancel", "start", "", "");
      break;
    case UsbDrive::Phase::Active:
      heading = "USB drive is on";
      l1 = hal::usb::msc_state() == hal::usb::Msc::Connected ? "Connected to a computer." : "Waiting for a computer...";
      l2 = "Eject the disk on the computer when you are done.";
      sysui::hint_bar(p, "stop", "", "", "");
      break;
    case UsbDrive::Phase::Failed:
      heading = "Could not start the USB drive";
      l1 = "The card is available again.";
      sysui::hint_bar(p, "back", "back", "", "");
      break;
  }
  sysui::draw_icon_ink(p.target(), x, y, "usb", false, 2);
  y += gfx::ICON_PX_2X + 20;
  y = sysui::draw_para(p, x, y, w, heading, Font::LargeBold) + 10;
  const char* const lines[3] = {l1, l2, l3};
  for (const char* l : lines)
    if (l[0]) y = sysui::draw_para(p, x, y, w, l, Font::Body) + 6;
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
