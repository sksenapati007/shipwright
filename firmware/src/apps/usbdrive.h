// USB Drive (plan 2.10, S4): exports the SD card to a computer as a USB disk. Entered only from Transfer, only
// after a confirm screen. Starting it releases the radios and unmounts the filesystem first. Every exit (Back,
// host eject, host suspended for 180 s, error) goes through hal::usb::msc_stop_and_restart(), which hands USB back to
// Serial/JTAG and restarts, so those calls never return. A failed start remounts the card and shows an error.
// Portable: only hal/* and gfx.
#pragma once
#include <stdint.h>

#include "input/keys.h"
#include "ui/dl.h"

namespace apps {

class UsbDrive {
 public:
  enum class Phase : uint8_t { Confirm, Active, Failed };
  enum class Result : uint8_t { Stay, Close };  // Close: return to the Transfer menu
  static constexpr uint32_t SUSPEND_LIMIT_MS = 180000;

  void enter();
  // Confirm: Ok starts the drive, Back closes. Active: Back stops and restarts (does not return). Failed: Ok or Back close.
  Result key(input::Key k, bool held);
  // Call about every 100 ms while open. In Active, an ejected or errored drive, or a host suspended for
  // SUSPEND_LIMIT_MS, stops and restarts (does not return).
  Result tick();
  void build(ui::DisplayList& dl) const;  // the whole frame; the shell screen renders it with ui::render
  Phase phase() const { return phase_; }

 private:
  void start();
  Phase phase_ = Phase::Confirm;
  bool suspended_ = false;
  uint32_t suspended_since_ = 0;
};

}  // namespace apps
