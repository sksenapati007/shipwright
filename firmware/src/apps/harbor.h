// Harbor screen (plan 3.2, Phase 6B): the BLE sync screen. While it is open the device advertises as Shipwright-XXXX
// (last two MAC bytes), shows a random 6-digit passkey in big digits, and runs hsync::Server for the one connection.
//  - Opening acquires BLE through sys::radio (refused in safe mode and at very low battery: a note says why). Leaving
//    releases it, unless keep-link ("harbor.keep", toggled with Ok) is on: then BLE stays up and harbor_background_tick()
//    (called by the shell loop) keeps serving.
//  - Everything that touches the Server runs on the main loop. The BLE stack calls only rx_cb / conn_cb, which push into
//    a single-producer single-consumer byte ring and set atomics; tick() drains them.
//  - BLE on-time is recorded by sys::powerlog (it asks sys::radio::ble_up()); light sleep is refused while BLE is up.
//  - Transfers redraw at most every kProgressRedrawMs and only when the percentage moves (e-ink refreshes are slow and
//    the loop must keep draining the ring).
// Portable: hal/*, sys/*, sync/*, ui/*.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "input/keys.h"
#include "ui/screen.h"

namespace apps {

class Harbor {
 public:
  enum class Phase : uint8_t { NoCard, Blocked, Failed, Waiting, Linked, Idle };
  enum class Action : uint8_t { Stay, Close };

  static constexpr uint32_t kProgressRedrawMs = 3000;  // minimum time between two progress redraws
  static constexpr size_t kRingBytes = 80 * 1024;      // window (64 KiB) plus frame headers and slack
  static constexpr const char* kKeepKey = "harbor.keep";

  void enter();  // acquires BLE (phase says how it went); a screen re-entered while kept simply shows the live state
  void leave();  // keep-link off: stops the session and releases BLE (idempotent). On: BLE stays, only the screen goes.
  Action key(input::Key k, bool held);
  void tick();    // main loop pass: link edges, rx ring, GET pump, idle stop
  bool dirty();   // the picture changed since the last draw (clears the flag)
  void reset();   // drop everything without touching the radio (shell::reset, tests after sys::radio::reset)
  void stop();    // full stop whatever keep-link says (sleep, reset): session ended, BLE released

  Phase phase() const { return phase_; }
  bool holding() const { return holding_; }
  bool linked() const { return linked_; }       // a Harbor client is connected and authenticated
  bool busy() const;                            // linked (any transfer may follow): the shell must not idle-sleep
  bool keep_link() const;                       // the setting
  const char* name() const { return name_; }    // "Shipwright-A1B2"
  const char* passkey() const { return pass_; } // "004271"
  const char* failure() const { return fail_; } // Failed / Blocked: user-facing line
  bool transfer_active() const;
  int progress_pct() const;                     // 0..100 of the running transfer, -1 when idle
  const char* last_transfer() const { return last_; }  // name of the last finished transfer, "" if none
  // "ADVERTISING  waiting", "LINKED  idle", "RECEIVING  41%", ...; also the keep-link note.
  void status_text(char* out, size_t cap) const;

  // Draws the whole frame on the native framebuffer (also used by the screen's draw callback).
  void draw() const;

 private:
  void teardown_link();
  void note_activity();
  bool start_session();

  Phase phase_ = Phase::NoCard;
  bool holding_ = false;
  bool linked_ = false;
  bool dirty_ = true;
  char name_[24] = "";
  char pass_[8] = "";
  char id_[24] = "";
  const char* fail_ = "";
  char last_[40] = "";
  char cur_name_[40] = "";
  uint32_t last_activity_ms_ = 0;
  uint32_t seen_bytes_ = 0;
  uint32_t seen_edges_ = 0;
  uint32_t last_draw_pct_ = 0xFFFFFFFF;
  uint32_t last_progress_draw_ms_ = 0;
  bool seen_xfer_ = false;
};

namespace shell {
extern const ui::Screen harbor_screen;
Harbor& harbor();  // the one instance behind the screen (tests, status queries)
// True while a Harbor client is linked (screen open or kept in the background): idle sleep would drop the transfer.
bool harbor_busy();
// Keep-link: call every loop pass; serves the link when the Harbor screen is not the top screen. No-op otherwise.
void harbor_background_tick();
void harbor_reset();  // forget the Harbor state without touching the radio (shell::reset, tests)
void harbor_stop();   // sleep_now / reset: end the session and release BLE even with keep-link on
}  // namespace shell

}  // namespace apps
