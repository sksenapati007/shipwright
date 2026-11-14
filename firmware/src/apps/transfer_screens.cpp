// Shell screens for Transfer and USB Drive (plan 2.10): thin wrappers over apps::Transfer and apps::UsbDrive.
// Drawn on the Shipwright chrome (sysui), no display-list arena. UsbDrive::tick() runs from Screen::tick about every 100 ms. Portable.
#include "apps/shell.h"
#include "apps/sysui.h"
#include "apps/transfer.h"
#include "apps/usbdrive.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/usb.h"

namespace apps {
namespace shell {
extern const ui::Screen wifitransfer_screen;
namespace {

Transfer g_tr;
WifiTransfer g_wifi;
UsbDrive g_usb;
uint32_t g_last_tick = 0;
hal::usb::Msc g_last_state = hal::usb::Msc::Idle;

void tr_enter() {
  g_tr.enter();
  mark_dirty();
}
void tr_key(input::Key k, bool held) {
  switch (g_tr.key(k, held)) {
    case Transfer::Action::Back: pop(); break;
    case Transfer::Action::OpenUsbDrive: push(&usbdrive_screen); break;
    case Transfer::Action::OpenWifi: push(&wifitransfer_screen); break;
    case Transfer::Action::Stay: mark_dirty(); break;
  }
}
void tr_draw() {
  draw_transfer(g_tr);
}

void wifi_enter() {
  g_wifi.enter();
  mark_dirty();
}
void wifi_key(input::Key k, bool held) {
  if (g_wifi.key(k, held) == WifiTransfer::Action::Close) {
    home_refresh();  // uploads may have added ships (pop() runs wifi_leave: server stopped, radio released)
    pop();
  } else {
    mark_dirty();
  }
}
void wifi_tick() {
  g_wifi.tick();
  if (g_wifi.dirty()) mark_dirty();
}
void wifi_draw() {
  draw_wifitransfer(g_wifi);
}
void wifi_leave() {
  g_wifi.leave();  // also reached when the shell drops the screen (sleep, reset)
}

void usb_enter() {
  g_usb.enter();
  g_last_tick = hal::clock::millis();
  g_last_state = hal::usb::Msc::Idle;
  mark_dirty();
}
void usb_key(input::Key k, bool held) {
  if (g_usb.key(k, held) == UsbDrive::Result::Close) pop();
  else mark_dirty();
}
void usb_tick() {
  if (g_usb.phase() != UsbDrive::Phase::Active) return;
  const uint32_t now = hal::clock::millis();
  if (now - g_last_tick < 100) return;
  g_last_tick = now;
  if (g_usb.tick() == UsbDrive::Result::Close) {
    pop();
    return;
  }
  const hal::usb::Msc s = hal::usb::msc_state();
  if (s != g_last_state) {
    g_last_state = s;
    mark_dirty();  // "Waiting" <-> "Connected"
  }
}
void usb_draw() {
  draw_usbdrive(g_usb);
}

}  // namespace

const ui::Screen transfer_screen = {tr_enter, tr_key, nullptr, tr_draw, nullptr};
const ui::Screen wifitransfer_screen = {wifi_enter, wifi_key, wifi_tick, wifi_draw, wifi_leave};
const ui::Screen usbdrive_screen = {usb_enter, usb_key, usb_tick, usb_draw, nullptr};

void transfer_reset() {}  // no frame arena any more (the screens draw on the framebuffer)

// True while the Wi-Fi transfer server is serving: the shell should not idle-sleep then (request: shell.h/shell.cpp).
bool wifi_transfer_active() {
  return stack().top() == &wifitransfer_screen && g_wifi.phase() == WifiTransfer::Phase::Active;
}

bool usb_drive_active() {
  return stack().top() == &usbdrive_screen && g_usb.phase() == UsbDrive::Phase::Active;
}

}  // namespace shell
}  // namespace apps
