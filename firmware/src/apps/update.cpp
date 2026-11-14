#include "apps/update.h"

#include <stdio.h>
#include <string.h>

#include "apps/sysui.h"
#include "apps/wifi.h"
#include "apps/shell.h"
#include "budget.h"
#include "hal/display.h"
#include "hal/net.h"
#include "hal/power.h"
#include "sys/bootcommit.h"
#include "sys/imagecheck.h"
#include "sys/radio.h"
#include "sys/watchdog.h"
#include "ui/layout.h"
#include "version.h"
#include "input/keys.h"

namespace apps {
namespace {

namespace L = ui::layout;
using ui::chrome::Font;

constexpr uint32_t kChunk = (uint32_t)budget::TRANSFER_IO_BUFFER;

struct FileCtx {
  hal::fs::File* f;
};
bool file_read_cb(void* ctx, uint32_t off, uint8_t* p, size_t n) {
  hal::fs::File* f = static_cast<FileCtx*>(ctx)->f;
  sys::watchdog::feed();
  if (!hal::fs::seek(f, off)) return false;
  return hal::fs::read(f, p, n) == n;
}

struct DlCtx {
  hal::fs::File* f;
  uint32_t got, size;
  bool io_fail, over;
};
bool dl_sink(void* c, const uint8_t* p, size_t n) {
  DlCtx* d = static_cast<DlCtx*>(c);
  if ((uint64_t)d->got + n > d->size) {
    d->over = true;
    return false;
  }
  if (hal::fs::write(d->f, p, n) != n) {
    d->io_fail = true;
    return false;
  }
  d->got += (uint32_t)n;
  sys::watchdog::feed();
  return true;
}

void hex_of(const uint8_t h[32], char out[65]) {
  static const char* x = "0123456789abcdef";
  for (int k = 0; k < 32; k++) {
    out[2 * k] = x[h[k] >> 4];
    out[2 * k + 1] = x[h[k] & 15];
  }
  out[64] = 0;
}

bool is_http(const char* s) { return !strncmp(s, "http://", 7) || !strncmp(s, "https://", 8); }

void size_text(uint32_t bytes, char* out, size_t cap) { net::dock::size_label(bytes, out, cap); }

// The other bank (not running), or false.
bool pick_other(hal::ota::Bank* out, int* idx) {
  hal::ota::Bank b[2];
  if (hal::ota::banks(b) != 2) return false;
  for (int i = 0; i < 2; i++)
    if (b[i].running) {
      *out = b[1 - i];
      *idx = 1 - i;
      return true;
    }
  return false;
}

// DRAM: one static Update (the Dock catalogue buffer and the 64 KiB I/O block live in PSRAM, budget.h names).
static_assert(sizeof(Update) <= 2048, "apps::Update is static DRAM: keep it small (gate: 130,000 B, 4,000 B margin)");
Update g_up;

}  // namespace

const char* Update::message(Err e) {
  switch (e) {
    case Err::None: return "";
    case Err::NoCard: return "No card. Insert the card that holds the update.";
    case Err::NoFile: return "No update file. Put shipwright.bin in the update folder on the card.";
    case Err::NoShaFile: return "The checksum file shipwright.bin.sha256 is missing next to the update.";
    case Err::TooBig: return "The update file is empty or too big for the firmware bank.";
    case Err::HashMismatch: return "The update does not match its checksum. Nothing was changed.";
    case Err::BadImage: return "This is not a valid Shipwright image for this board. Nothing was changed.";
    case Err::LowBattery: return "The battery is too low. Charge it first, or plug in USB.";
    case Err::NoMemory: return "Not enough memory to update.";
    case Err::NoOtherBank: return "There is no other firmware bank to write.";
    case Err::WriteFailed: return "Writing the firmware failed.";
    case Err::VerifyFailed: return "The written firmware did not verify, so it was not selected.";
    case Err::SwitchFailed: return "The new firmware could not be selected. This firmware keeps running.";
    case Err::Offline: return "Could not reach the Dock. Check Wi-Fi and try again.";
    case Err::NoDockFirmware: return "The Dock has no firmware for this board.";
    case Err::DownloadFailed: return "The download failed. Nothing was changed.";
    case Err::ReadFailed: return "Reading the update file failed.";
    case Err::OtherNotBootable: return "The other firmware is not bootable, so it was not selected.";
  }
  return "";
}

int Update::percent() const {
  if (!size_) return 0;
  const uint64_t p = (uint64_t)done_ * 100 / size_;
  return p > 100 ? 100 : (int)p;
}

bool Update::row_enabled(int row) const {
  switch (row) {
    case kRowCard: return card_ready_;
    case kRowOther: return other_ok_;
    default: return true;
  }
}

bool Update::load_sha_file() {
  hal::fs::File* f = hal::fs::open(kShaPath, "r");
  if (!f) return false;
  char t[130];
  const size_t n = hal::fs::read(f, t, sizeof t - 1);
  hal::fs::close(f);
  if (n < 64) return false;
  for (int i = 0; i < 64; i++) {
    char c = t[i];
    if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    expect_[i] = c;
  }
  if (n > 64 && t[64] != ' ' && t[64] != '\n' && t[64] != '\r' && t[64] != '\t') return false;  // longer than a sha256
  expect_[64] = 0;
  return true;
}

void Update::refresh_menu() {
  card_ready_ = false;
  card_err_ = Err::None;
  card_size_ = 0;
  hal::ota::Bank other;
  int oi = -1;
  hal::ota::Bank bank{};
  const bool have_other = pick_other(&other, &oi);
  bank = other;
  if (!hal::fs::mounted()) {
    card_err_ = Err::NoCard;
    snprintf(card_sub_, sizeof card_sub_, "No card");
  } else if (hal::fs::File* f = hal::fs::open(kBinPath, "r")) {
    card_size_ = hal::fs::size(f);
    hal::fs::close(f);
    if (card_size_ == 0 || (have_other && card_size_ > bank.size)) {
      card_err_ = Err::TooBig;
      snprintf(card_sub_, sizeof card_sub_, "File is empty or too big");
    } else if (!hal::fs::exists(kShaPath)) {
      card_err_ = Err::NoShaFile;
      snprintf(card_sub_, sizeof card_sub_, "Checksum file missing");
    } else {
      card_ready_ = true;
      char sz[16];
      size_text(card_size_, sz, sizeof sz);
      snprintf(card_sub_, sizeof card_sub_, "shipwright.bin, %s", sz);
    }
  } else {
    card_err_ = Err::NoFile;
    snprintf(card_sub_, sizeof card_sub_, "No update/shipwright.bin");
  }
  other_ok_ = other_marker_ = false;
  if (!have_other) {
    snprintf(other_sub_, sizeof other_sub_, "Not available");
  } else {
    const sys::imagecheck::Result r = sys::imagecheck::check_bank(other, {true});
    other_marker_ = r == sys::imagecheck::Result::Ok;
    other_ok_ = other_marker_ || r == sys::imagecheck::Result::NoMarker || r == sys::imagecheck::Result::MultipleMarkers;
    if (other_marker_) snprintf(other_sub_, sizeof other_sub_, "Restart into Shipwright");
    else if (other_ok_) snprintf(other_sub_, sizeof other_sub_, "Restart into the fallback firmware");
    else snprintf(other_sub_, sizeof other_sub_, "Not bootable");
  }
}

void Update::enter() {
  finish_work();
  phase_ = Phase::Menu;
  err_ = Err::None;
  detail_ = "";
  wrote_ = false;
  ota_open_ = false;  // a stale handle (reboot, power loss) is not ours to close
  sel_ = 0;
  shown_pct_ = -1;
  refresh_menu();
  dirty_ = true;
}

void Update::leave() {
  if (ota_open_) {
    hal::ota::end();
    ota_open_ = false;
  }
  finish_work();
}

void Update::close_file() {
  if (f_) hal::fs::close(f_);
  f_ = nullptr;
}

void Update::finish_work() {
  close_file();
  if (buf_) hal::power::psram_free_block(buf_);
  buf_ = nullptr;
  cat_.release();
  if (radio_held_) sys::radio::wifi_release();
  radio_held_ = false;
}

void Update::fail(Err e) {
  if (ota_open_) {
    hal::ota::end();  // closes the HAL handle; the bank stays unselected
    ota_open_ = false;
  }
  if (src_ == Source::Dock && (e == Err::HashMismatch || e == Err::BadImage)) {
    close_file();
    hal::fs::remove(kBinPath);  // a bad download is not left lying around as if it were the user's file
  }
  finish_work();
  err_ = e;
  phase_ = Phase::Failed;
  dirty_ = true;
}

void Update::begin_stage(Stage s) {
  close_file();  // every stage opens the file afresh at offset 0
  stage_ = s;
  done_ = 0;
  shown_pct_ = -1;
  fresh_ = true;
  dirty_ = true;
  if (s == Stage::Hash || s == Stage::Verify) sha256_init(&sha_);
}

bool Update::open_file() {
  if (f_) return true;
  f_ = hal::fs::open(kBinPath, "r");
  return f_ != nullptr;
}

void Update::read_card_version() {
  version_[0] = 0;
  hal::fs::File* f = hal::fs::open(kBinPath, "r");
  if (!f) return;
  uint8_t d[48];
  if (hal::fs::seek(f, 32) && hal::fs::read(f, d, sizeof d) == sizeof d && d[0] == 0x32 && d[1] == 0x54 && d[2] == 0xCD &&
      d[3] == 0xAB) {  // esp_app_desc_t magic 0xABCD5432, version string at +16
    memcpy(version_, d + 16, 32);
    version_[32] = 0;
    for (int i = 0; version_[i]; i++)
      if ((unsigned char)version_[i] < 0x20 || (unsigned char)version_[i] > 0x7E) version_[i] = '?';
  }
  hal::fs::close(f);
}

Update::Result Update::start_card() {
  src_ = Source::Card;
  hal::ota::Bank other;
  int oi = -1;
  if (!pick_other(&other, &oi)) {
    fail(Err::NoOtherBank);
    return Result::Stay;
  }
  if (!load_sha_file()) {
    fail(Err::NoShaFile);
    return Result::Stay;
  }
  size_ = card_size_;
  read_card_version();
  fallback_warn_ = sys::imagecheck::check_bank(other, {true}) != sys::imagecheck::Result::Ok;
  phase_ = Phase::Confirm;
  dirty_ = true;
  return Result::Stay;
}

void Update::open_row(int row) {
  if (row == kRowCard) {
    if (!card_ready_) {
      fail(card_err_ == Err::None ? Err::NoFile : card_err_);
      return;
    }
    start_card();
  } else if (row == kRowDock) {
    src_ = Source::Dock;
    if (!hal::fs::mounted()) {
      fail(Err::NoCard);
      return;
    }
    phase_ = Phase::Fetching;
    fresh_ = true;
    dirty_ = true;
  }
}

Update::Result Update::key(input::Key k, bool held) {
  using input::Key;
  switch (phase_) {
    case Phase::Menu:
      if (held && input::press_on_down(k)) break;  // the arrow already moved on key-down
      if (k == Key::Prev || k == Key::Left) {
        sel_ = (sel_ + kRows - 1) % kRows;
        dirty_ = true;
      } else if (k == Key::Next || k == Key::Right) {
        sel_ = (sel_ + 1) % kRows;
        dirty_ = true;
      } else if (k == Key::Back) {
        return Result::Close;
      } else if (k == Key::Ok) {
        if (sel_ == kRowOther) {
          const sys::bootcommit::Switch r = other_ok_ ? sys::bootcommit::boot_other() : sys::bootcommit::Switch::Refused;
          if (r == sys::bootcommit::Switch::Ok) return Result::Restart;
          fail(r == sys::bootcommit::Switch::WriteFailed ? Err::SwitchFailed : Err::OtherNotBootable);
        } else {
          open_row(sel_);
        }
      }
      break;
    case Phase::Fetching:
      if (k == Key::Back) {
        finish_work();
        phase_ = Phase::Menu;
        dirty_ = true;
      }
      break;
    case Phase::Confirm:
      if (k == Key::Back) {
        finish_work();
        phase_ = Phase::Menu;
        refresh_menu();
        dirty_ = true;
      } else if (k == Key::Ok) {
        if (fallback_warn_ && !held) break;  // replacing the fallback needs a deliberate long press
        // Battery: power loss is safe, but a flat battery mid-write wastes the fallback for nothing.
        const hal::power::Batt b = hal::power::battery();
        if (b.ok && !b.charging && !hal::power::usb_host() && b.pct < kLowBatteryPct) {
          fail(Err::LowBattery);
          break;
        }
        if (!pick_other(&bank_, &target_)) {
          fail(Err::NoOtherBank);
          break;
        }
        buf_ = (uint8_t*)hal::power::psram_alloc(kChunk);
        if (!buf_) {
          fail(Err::NoMemory);
          break;
        }
        wrote_ = false;
        phase_ = Phase::Working;
        if (src_ == Source::Dock) {
          begin_stage(Stage::Download);
        } else {
          size_ = card_size_;
          begin_stage(Stage::Hash);
        }
      }
      break;
    case Phase::Working:
      if (k == Key::Back && !wrote_ && stage_ != Stage::Switch) {  // cancel before the first bank write
        finish_work();
        phase_ = Phase::Menu;
        refresh_menu();
        dirty_ = true;
      }
      break;
    case Phase::Done:
      if (k == Key::Ok || k == Key::Back) return Result::Restart;
      break;
    case Phase::Failed:
      if (k == Key::Back) return Result::Close;
      if (k == Key::Ok) {
        phase_ = Phase::Menu;
        refresh_menu();
        dirty_ = true;
      }
      break;
  }
  return Result::Stay;
}

bool Update::dock_url(char* out, size_t cap) const {
  const net::dock::Firmware& fw = cat_.fw;
  if (is_http(fw.path)) {
    if (strlen(fw.path) >= cap) return false;
    strcpy(out, fw.path);
    return true;
  }
  const char* base = is_http(cat_.base) ? cat_.base : cat_.fallback_base;
  if (!is_http(base)) return false;
  const char* rel = fw.path;
  while (*rel == '/') rel++;
  size_t n = strlen(base);
  if (n + 1 + strlen(rel) + 1 > cap) return false;
  memcpy(out, base, n);
  if (n && out[n - 1] != '/') out[n++] = '/';
  strcpy(out + n, rel);
  return true;
}

Update::Result Update::step_fetch() {
  if (fresh_) {  // let "Contacting the Dock" reach the screen before the blocking calls
    fresh_ = false;
    return Result::Stay;
  }
  if (!pick_other(&bank_, &target_)) {
    fail(Err::NoOtherBank);
    return Result::Stay;
  }
  if (sys::radio::wifi_acquire() != sys::radio::Status::Ok) {
    fail(Err::Offline);
    return Result::Stay;
  }
  radio_held_ = true;
  if (!hal::net::joined() && !apps::wifi::autojoin()) {
    fail(Err::Offline);
    return Result::Stay;
  }
  char url[512];
  net::dock::catalog_url(url, sizeof url);
  if (net::dock::fetch(url, cat_) != net::dock::Err::Ok) {
    fail(Err::Offline);
    return Result::Stay;
  }
  const net::dock::Firmware& fw = cat_.fw;
  if (!fw.present) {
    fail(Err::NoDockFirmware);
    return Result::Stay;
  }
  if (fw.size > bank_.size) {
    fail(Err::TooBig);
    return Result::Stay;
  }
  memcpy(expect_, fw.sha, 65);
  snprintf(version_, sizeof version_, "%s", fw.version);
  size_ = fw.size;
  fallback_warn_ = sys::imagecheck::check_bank(bank_, {true}) != sys::imagecheck::Result::Ok;
  phase_ = Phase::Confirm;
  dirty_ = true;
  return Result::Stay;
}

void Update::step_download() {
  char url[512];
  if (!dock_url(url, sizeof url)) {
    fail(Err::DownloadFailed);
    return;
  }
  hal::fs::mkdirs("/update");
  hal::fs::remove(kPartPath);
  hal::fs::File* f = hal::fs::open(kPartPath, "w");
  if (!f) {
    fail(Err::DownloadFailed);
    return;
  }
  DlCtx d{f, 0, size_, false, false};
  hal::net::Req rq = {};
  rq.method = "GET";
  rq.url = url;
  const int st = hal::net::http(rq, dl_sink, &d, size_);
  hal::fs::close(f);
  if (st != 200 || d.got != size_ || d.io_fail || d.over) {
    hal::fs::remove(kPartPath);
    fail(Err::DownloadFailed);
    return;
  }
  hal::fs::remove(kBinPath);
  if (!hal::fs::rename(kPartPath, kBinPath)) {
    hal::fs::remove(kPartPath);
    fail(Err::DownloadFailed);
    return;
  }
  cat_.release();  // 1 MiB catalogue buffer and the radio are not needed any more
  if (radio_held_) sys::radio::wifi_release();
  radio_held_ = false;
  card_size_ = size_;
  begin_stage(Stage::Hash);
}

void Update::step_hash() {
  if (!open_file()) {
    fail(Err::ReadFailed);
    return;
  }
  const uint32_t n = size_ - done_ < kChunk ? size_ - done_ : kChunk;
  if (hal::fs::read(f_, buf_, n) != n) {
    fail(Err::ReadFailed);
    return;
  }
  sha256_update(&sha_, buf_, n);
  done_ += n;
  sys::watchdog::feed();
  const int pct = percent();
  if (pct / 10 != shown_pct_ / 10) dirty_ = true;
  shown_pct_ = pct;
  if (done_ < size_) return;
  uint8_t h[32];
  char hex[65];
  sha256_final(&sha_, h);
  hex_of(h, hex);
  if (strcmp(hex, expect_) != 0) {
    fail(Err::HashMismatch);  // before any bank write
    return;
  }
  begin_stage(Stage::Precheck);
}

void Update::step_precheck() {
  if (!open_file()) {
    fail(Err::ReadFailed);
    return;
  }
  FileCtx c{f_};
  uint32_t len = 0;
  const sys::imagecheck::Result r = sys::imagecheck::check(file_read_cb, &c, bank_.size, {true}, &len);
  if (r != sys::imagecheck::Result::Ok || len > size_) {
    detail_ = r == sys::imagecheck::Result::Ok ? "length" : sys::imagecheck::name(r);
    fail(Err::BadImage);  // before any bank write
    return;
  }
  begin_stage(Stage::Write);
}

void Update::step_write() {
  if (!ota_open_) {
    wrote_ = true;  // conservative: from here on the other bank may be damaged
    if (!hal::ota::begin(bank_)) {
      fail(Err::WriteFailed);
      return;
    }
    ota_open_ = true;
    fresh_ = true;  // begin() erases: show "Writing" first, then stream
    dirty_ = true;
    return;
  }
  if (!open_file()) {
    fail(Err::ReadFailed);
    return;
  }
  const uint32_t n = size_ - done_ < kChunk ? size_ - done_ : kChunk;
  if (hal::fs::read(f_, buf_, n) != n) {
    fail(Err::ReadFailed);
    return;
  }
  if (!hal::ota::write(buf_, n)) {
    fail(Err::WriteFailed);
    return;
  }
  done_ += n;
  sys::watchdog::feed();
  const int pct = percent();
  if (pct / 10 != shown_pct_ / 10) dirty_ = true;
  shown_pct_ = pct;
  if (done_ < size_) return;
  close_file();
  const bool ok = hal::ota::end();  // device: the HAL validates the image digest here
  ota_open_ = false;
  if (!ok) {
    fail(Err::WriteFailed);
    return;
  }
  begin_stage(Stage::Verify);
}

void Update::step_verify() {
  const uint32_t n = size_ - done_ < kChunk ? size_ - done_ : kChunk;
  if (!hal::ota::read(bank_, done_, buf_, n)) {
    fail(Err::VerifyFailed);
    return;
  }
  sha256_update(&sha_, buf_, n);
  done_ += n;
  sys::watchdog::feed();
  const int pct = percent();
  if (pct / 10 != shown_pct_ / 10) dirty_ = true;
  shown_pct_ = pct;
  if (done_ < size_) return;
  uint8_t h[32];
  char hex[65];
  sha256_final(&sha_, h);
  hex_of(h, hex);
  if (strcmp(hex, expect_) != 0) {
    detail_ = "checksum";
    fail(Err::VerifyFailed);
    return;
  }
  const sys::imagecheck::Result r = sys::imagecheck::check_bank(bank_, {true});
  if (r != sys::imagecheck::Result::Ok) {
    detail_ = sys::imagecheck::name(r);
    fail(Err::VerifyFailed);
    return;
  }
  begin_stage(Stage::Switch);
}

void Update::step_switch() {
  // commit_update re-checks the bank with the marker and writes otadata with state NEW, erase-write-readback (S7).
  if (sys::bootcommit::commit_update(target_) != sys::bootcommit::Switch::Ok) {
    fail(Err::SwitchFailed);
    return;
  }
  finish_work();
  phase_ = Phase::Done;
  dirty_ = true;
}

Update::Result Update::step() {
  if (phase_ == Phase::Fetching) return step_fetch();
  if (phase_ != Phase::Working) return Result::Stay;
  if (fresh_) {  // the stage heading is drawn before its (possibly long) first step
    fresh_ = false;
    return Result::Stay;
  }
  switch (stage_) {
    case Stage::Download: step_download(); break;
    case Stage::Hash: step_hash(); break;
    case Stage::Precheck: step_precheck(); break;
    case Stage::Write: step_write(); break;
    case Stage::Verify: step_verify(); break;
    case Stage::Switch: step_switch(); break;
  }
  return Result::Stay;
}

// ---------------------------------------------------------------------------------------------------- drawing
void Update::draw() {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Update");
  const ui::chrome::Rect c = ui::chrome::Painter::content_rect();
  char l1[200], l2[200], l3[200];
  l1[0] = l2[0] = l3[0] = 0;
  switch (phase_) {
    case Phase::Menu: {
      int y = c.y + L::INTRO_GAP;
      y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, "Installs into the other firmware bank. Updating over USB with the PC tool is the safer default.") +
          L::INTRO_GAP;
      char dock_sub[48];
      snprintf(dock_sub, sizeof dock_sub, "Needs Wi-Fi, now %s", version::VERSION);
      const char* labels[kRows] = {"Update from the card", "Update from the Dock", "Boot other firmware"};
      const char* icons[kRows] = {"folder", "download", "flag"};
      const char* subs[kRows] = {card_sub_, dock_sub, other_sub_};
      for (int i = 0; i < kRows; i++) {
        sysui::Row r;
        r.icon = icons[i];
        r.label = labels[i];
        r.sub = subs[i];
        r.two_line = true;
        r.selected = i == sel_;
        r.rule = true;
        y += sysui::draw_row(p, y, r);
      }
      sysui::hint_bar(p, "back", "open", "prev", "next");
      break;
    }
    case Phase::Fetching:
      sysui::draw_note(p, c, "download", "Contacting the Dock", "Looking for firmware for this board.");
      sysui::hint_bar(p, "cancel", "", "", "");
      break;
    case Phase::Confirm: {
      char sz[16];
      size_text(size_, sz, sizeof sz);
      if (version_[0]) snprintf(l2, sizeof l2, "Update: version %s, %s.", version_, sz);
      else snprintf(l2, sizeof l2, "Update: %s.", sz);
      if (fallback_warn_) {
        snprintf(l1, sizeof l1,
                 "This replaces the fallback firmware (CrossPoint). The PC backup and revert are the way back. Updating over USB keeps it.");
        snprintf(l3, sizeof l3, "Hold Ok to replace it. Back cancels.");
        sysui::draw_note(p, c, "info", "Replace the fallback?", l1, l2, l3);
        sysui::hint_bar(p, "cancel", "replace", "", "");
      } else {
        snprintf(l1, sizeof l1, "It goes into the other bank. This version stays as the fallback.");
        snprintf(l3, sizeof l3, "It restarts when done and checks itself on the first start.");
        sysui::draw_note(p, c, "download", "Install the update?", l2, l1, l3);
        sysui::hint_bar(p, "cancel", "install", "", "");
      }
      break;
    }
    case Phase::Working: {
      const char* head = "Working";
      switch (stage_) {
        case Stage::Download: head = "Downloading"; break;
        case Stage::Hash: head = "Checking the file"; break;
        case Stage::Precheck: head = "Checking the image"; break;
        case Stage::Write: head = "Writing the firmware"; break;
        case Stage::Verify: head = "Verifying"; break;
        case Stage::Switch: head = "Selecting the update"; break;
      }
      int y = c.y + L::NOTE_TOP;
      y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, head, Font::LargeBold) + L::NOTE_HEAD_GAP;
      if (stage_ == Stage::Hash || stage_ == Stage::Write || stage_ == Stage::Verify) {
        const int pct = percent();
        constexpr int kBarH = 24;
        p.target().frame(L::MARGIN, y, L::CONTENT_W, kBarH, 2);
        p.target().fill(L::MARGIN + 4, y + 4, (L::CONTENT_W - 8) * pct / 100, kBarH - 8, gfx::Ink::Black);
        y += kBarH + L::NOTE_LINE_GAP;
        char t[16];
        snprintf(t, sizeof t, "%d%%", pct);
        p.text_centered(L::SCREEN_W / 2, y, t, Font::Body);
        y += p.line_h(Font::Body) + L::BLOCK_GAP;
      }
      if (stage_ == Stage::Download) y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, "This takes a minute or two.") + L::NOTE_LINE_GAP;
      y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, "Do not turn the device off.") + L::NOTE_LINE_GAP;
      sysui::hint_bar(p, !wrote_ && stage_ != Stage::Switch ? "cancel" : "", "", "", "");
      break;
    }
    case Phase::Done:
      sysui::draw_note(p, c, "info", "Update installed",
                       "Restart to run it. The first start checks the new firmware; if that fails the device returns to the other firmware.");
      sysui::hint_bar(p, "restart", "restart", "", "");
      break;
    case Phase::Failed:
      if (err_ == Err::BadImage || err_ == Err::VerifyFailed) snprintf(l1, sizeof l1, "%s (%s)", message(err_), detail_);
      else snprintf(l1, sizeof l1, "%s", message(err_));
      if (wrote_)
        snprintf(l2, sizeof l2, "The other bank was partly rewritten. This firmware still starts normally. Restore the fallback with a USB update.");
      sysui::draw_note(p, c, "info", "Update failed", l1, l2);
      sysui::hint_bar(p, "back", "menu", "", "");
      break;
  }
}

// ---------------------------------------------------------------------------------------------------- shell screen
namespace shell {
namespace {

void up_enter() {
  g_up.enter();
  mark_dirty();
}
void up_key(input::Key k, bool held) {
  const Update::Result r = g_up.key(k, held);
  if (r == Update::Result::Close) pop();
  else if (r == Update::Result::Restart) hal::power::restart();
  else if (g_up.take_dirty()) mark_dirty();
}
void up_tick() {
  const Update::Result r = g_up.step();
  if (r == Update::Result::Restart) hal::power::restart();
  if (g_up.take_dirty()) mark_dirty();
}
void up_draw() { g_up.draw(); }
void up_leave() { g_up.leave(); }
}  // namespace

const ui::Screen update_screen = {up_enter, up_key, up_tick, up_draw, up_leave};

const Update& update_state() { return g_up; }

bool update_busy() { return stack().top() == &update_screen && g_up.busy(); }

}  // namespace shell
}  // namespace apps
