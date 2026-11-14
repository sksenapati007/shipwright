// Transfer menu (plan 2.10, Phase 5C): the two methods, USB drive and Wi-Fi transfer, plus the Wi-Fi transfer screen
// (PIN, shipwright.local, files-sent line). Portable: the HTTP server is behind sys/transfer_http.h.
#pragma once
#include <stdint.h>

#include "input/keys.h"
#include "sys/transfer_logic.h"
#include "ui/dl.h"

namespace apps {

class Transfer {
 public:
  enum class Action : uint8_t { Stay, Back, OpenUsbDrive, OpenWifi };
  static constexpr int COUNT = 2;  // "USB drive", "Wi-Fi transfer"

  void enter() { sel_ = 0; }
  Action key(input::Key k, bool held);
  void build(ui::DisplayList& dl) const;  // the whole frame; the shell screen renders it with ui::render
  int selected() const { return sel_; }

 private:
  int sel_ = 0;
};

// Wi-Fi transfer: holds the Wi-Fi radio and runs the HTTP server while the screen is open, behind a fresh 4-digit PIN
// shown on the panel. Needs the card and an already joined Wi-Fi link. Leaving (Back, power) stops the server and
// releases the radio; the Wi-Fi idle timer of sys::radio then turns it off.
class WifiTransfer {
 public:
  enum class Phase : uint8_t { NoCard, NoWifi, Failed, Active };
  enum class Action : uint8_t { Stay, Close };

  void enter();  // acquires the radio and starts the server (phase says how it went)
  void leave();  // idempotent: stops the server, releases the radio
  Action key(input::Key k, bool held);
  void tick();   // call every loop pass: serves HTTP; returns true through dirty() when the panel text changed
  bool dirty();  // the status line or lock state changed since the last draw (clears the flag)

  Phase phase() const { return phase_; }
  const char* pin() const { return logic_.pin(); }
  const char* failure() const { return fail_; }  // Failed: user-facing line
  sys::transfer::Logic& logic() { return logic_; }
  const sys::transfer::Logic& logic() const { return logic_; }
  // "DRIVE  waiting", "1 file sent", "3 files sent", "LOCKED  wrong PIN x5".
  void status_text(char* out, size_t cap) const;

 private:
  Phase phase_ = Phase::NoCard;
  bool holding_ = false;
  const char* fail_ = "";
  int shown_sent_ = 0;
  bool shown_locked_ = false;
  sys::transfer::Logic logic_;
};

}  // namespace apps
