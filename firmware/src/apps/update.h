// On-device update (plan 2.8 "On-device update", S2/S5/S7; Settings > System > Update).
//
// Sources: the card file /update/shipwright.bin with its /update/shipwright.bin.sha256, or the firmware entry of the Dock
// catalogue (downloaded to that same card file first, so a failed download never touches a bank). The new image goes into
// the bank that is NOT running, which on this device is also the fallback firmware (CrossPoint), so the confirm screen
// says so and, in that case, needs a long press of Ok. USB update (tools/shipwright_flash.py) keeps the fallback.
//
// Order, each step failing closed (a failure leaves the running bank selected and otadata untouched):
//   1 sha256 of the whole file against the expected one      (before any bank write)
//   2 sys::imagecheck of the file with the board marker      (before any bank write)
//   3 stream into the other bank through hal::ota (the only flash writer, S2)
//   4 read the bank back: sha256 again, then imagecheck of the bank
//   5 sys::bootcommit::commit_update: re-checks the bank, selects it with state NEW (S5); the next boot self-tests and
//     confirms it, three unconfirmed boots or Back at boot return to the other bank.
// Power loss at any point before step 5 leaves the running bank selected (otadata is only written in step 5, by the
// verified erase-write-readback writer, S7). The work runs one chunk per step() call so the shell can draw progress.
// Large buffer: one budget::TRANSFER_IO_BUFFER block in PSRAM while Working. Portable: hal/* and portable modules only.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "hal/fs.h"
#include "hal/ota.h"
#include "input/keys.h"
#include "net/dock_client.h"
#include "ui/screen.h"

extern "C" {
#include "sha256.h"
}

namespace apps {

class Update {
 public:
  enum class Phase : uint8_t { Menu, Fetching, Confirm, Working, Done, Failed };
  enum class Source : uint8_t { Card, Dock };
  enum class Stage : uint8_t { Download, Hash, Precheck, Write, Verify, Switch };
  enum class Result : uint8_t { Stay, Close, Restart };  // Restart: the caller calls hal::power::restart()
  enum class Err : uint8_t {
    None, NoCard, NoFile, NoShaFile, TooBig, HashMismatch, BadImage, LowBattery, NoMemory, NoOtherBank, WriteFailed,
    VerifyFailed, SwitchFailed, Offline, NoDockFirmware, DownloadFailed, ReadFailed, OtherNotBootable,
  };
  enum Row : int { kRowCard = 0, kRowDock = 1, kRowOther = 2, kRows = 3 };

  static constexpr const char* kBinPath = "/update/shipwright.bin";
  static constexpr const char* kShaPath = "/update/shipwright.bin.sha256";
  static constexpr const char* kPartPath = "/update/shipwright.bin.part";
  static constexpr int kLowBatteryPct = 20;  // not charging and below this: refuse (power loss is safe, this is courtesy)

  void enter();
  void leave();  // frees the buffer, closes files, releases the radio (also reached when the shell drops the screen)
  // Menu: Prev/Left up, Next/Right down, Ok opens the row. Confirm: Back cancels; Ok continues (hold Ok when
  // fallback_warning()). Working: Back cancels until the first bank write, then it is ignored. Done: Ok or Back restarts.
  Result key(input::Key k, bool held);
  // One unit of work while Fetching or Working (one chunk, one check, one network call). Stay otherwise.
  Result step();
  bool take_dirty() {
    const bool d = dirty_;
    dirty_ = false;
    return d;
  }
  bool busy() const { return phase_ == Phase::Fetching || phase_ == Phase::Working || phase_ == Phase::Done; }
  bool past_point_of_no_return() const { return wrote_; }  // the other bank is partly or wholly rewritten

  Phase phase() const { return phase_; }
  Source source() const { return src_; }
  Stage stage() const { return stage_; }
  Err err() const { return err_; }
  int selected() const { return sel_; }
  int percent() const;
  // True on the Confirm screen when the other bank lacks the Shipwright board marker (it holds the fallback firmware).
  bool fallback_warning() const { return fallback_warn_; }
  bool row_enabled(int row) const;
  void draw();  // whole frame on hal::display::fb()
  static const char* message(Err e);

 private:
  void refresh_menu();
  void open_row(int row);
  Result start_card();
  void fail(Err e);
  void finish_work();
  void begin_stage(Stage s);
  bool dock_url(char* out, size_t cap) const;
  Result step_fetch();
  void step_download();
  void step_hash();
  void step_precheck();
  void step_write();
  void step_verify();
  void step_switch();
  bool load_sha_file();
  bool open_file();
  void close_file();
  void read_card_version();

  Phase phase_ = Phase::Menu;
  Source src_ = Source::Card;
  Stage stage_ = Stage::Hash;
  Err err_ = Err::None, card_err_ = Err::None;
  const char* detail_ = "";  // imagecheck result name for BadImage / VerifyFailed
  bool ota_open_ = false;
  int sel_ = 0;
  bool dirty_ = true, fresh_ = true, fallback_warn_ = false, wrote_ = false, radio_held_ = false;
  // menu
  bool card_ready_ = false, other_ok_ = false, other_marker_ = false;
  char card_sub_[48] = "", other_sub_[48] = "";
  uint32_t card_size_ = 0;
  // the update in flight
  char expect_[65] = "";  // lowercase hex sha256 of the file
  char version_[40] = "";  // shown on the confirm screen (card: from the image's app descriptor, Dock: catalogue)
  uint32_t size_ = 0, done_ = 0;
  int shown_pct_ = -1;
  int target_ = -1;  // index in hal::ota::banks() of the bank being written
  hal::ota::Bank bank_{};
  hal::fs::File* f_ = nullptr;
  uint8_t* buf_ = nullptr;
  SHA256_CTX sha_{};
  net::dock::Catalog cat_;
};

namespace shell {
extern const ui::Screen update_screen;  // push() it from Settings > System > Update
bool update_busy();                     // true while the update must not be interrupted by idle sleep
const Update& update_state();           // test hook
}  // namespace shell

}  // namespace apps
