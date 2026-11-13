// Shell screens for Transfer and USB Drive (plan 2.10): thin wrappers over apps::Transfer and apps::UsbDrive.
// UsbDrive::tick() runs from Screen::tick about every 100 ms. Portable.
#include "apps/shell.h"
#include "apps/transfer.h"
#include "apps/usbdrive.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/usb.h"
#include "ui/dl.h"
#include "ui/dl_render.h"

namespace apps {
namespace shell {
namespace {

Transfer g_tr;
UsbDrive g_usb;
ui::DisplayList g_dl;  // one arena for whichever of the two screens is on top
bool g_dl_ok = false;
uint32_t g_last_tick = 0;
hal::usb::Msc g_last_state = hal::usb::Msc::Idle;

void dl_open() { g_dl_ok = g_dl.alloc(); }
void dl_close() {
  g_dl.release();
  g_dl_ok = false;
}
void dl_show(const ui::DisplayList& dl) { ui::render(dl, hal::display::fb(), 0); }

void tr_enter() {
  dl_open();
  g_tr.enter();
  mark_dirty();
}
void tr_key(input::Key k, bool held) {
  switch (g_tr.key(k, held)) {
    case Transfer::Action::Back: pop(); break;
    case Transfer::Action::OpenUsbDrive: push(&usbdrive_screen); break;
    case Transfer::Action::Stay: mark_dirty(); break;
  }
}
void tr_draw() {
  if (!g_dl_ok) return;
  g_dl.clear();
  g_tr.build(g_dl);
  dl_show(g_dl);
}

void usb_enter() {
  dl_open();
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
  if (!g_dl_ok) return;
  g_dl.clear();
  g_usb.build(g_dl);
  dl_show(g_dl);
}

}  // namespace

const ui::Screen transfer_screen = {tr_enter, tr_key, nullptr, tr_draw, dl_close};
const ui::Screen usbdrive_screen = {usb_enter, usb_key, usb_tick, usb_draw, dl_close};

void transfer_reset() { dl_close(); }

bool usb_drive_active() {
  return stack().top() == &usbdrive_screen && g_usb.phase() == UsbDrive::Phase::Active;
}

}  // namespace shell
}  // namespace apps
