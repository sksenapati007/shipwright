#include "sys/bootcommit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/input.h"
#include "hal/kv.h"
#include "hal/ota.h"
#include "sys/log.h"
#include "sys/imagecheck.h"
#include "sys/otadata.h"

namespace sys::bootcommit {
namespace {
constexpr const char* NS = "sw";

int read_try() {
  char v[16];
  if (!hal::kv::get(NS, "boot_try", v, sizeof v)) return 0;
  int n = atoi(v);
  return n < 0 ? 0 : n;
}
bool g_write_failed = false;

// A failed write (NVS full) leaves the old counter in place, so the app-level count can stall. It is surfaced (log line and
// the Diagnostics line); the bootloader rollback (bank state NEW) and Back-at-boot remain the backstop.
void write_try(int n) {
  char v[16];
  snprintf(v, sizeof v, "%d", n);
  if (hal::kv::set(NS, "boot_try", v)) {
    g_write_failed = false;
    return;
  }
  g_write_failed = true;
  SW_LOG("bootcommit: boot_try write failed (NVS full?), bootloader rollback and Back at boot remain the backstop");
}

// Index of the bank that is not running, or -1; ok when it passes imagecheck (marker not required).
bool other_bank(hal::ota::Bank& out, int* idx) {
  hal::ota::Bank b[2];
  if (hal::ota::banks(b) != 2) return false;
  for (int i = 0; i < 2; i++) {
    if (b[i].running) {
      out = b[1 - i];
      *idx = 1 - i;
      return true;
    }
  }
  return false;
}
bool other_is_valid(hal::ota::Bank& other, int* idx) {
  if (!other_bank(other, idx)) return false;
  return sys::imagecheck::check_bank(other, {false}) == sys::imagecheck::Result::Ok;
}
}  // namespace

bool boot_try_write_failed() { return g_write_failed; }

Decision decide(const BootInputs& in) {
  Decision d{false, in.boot_try};
  if ((in.back_held || in.boot_try >= MAX_TRIES) && in.other_valid) {
    d.select_other = true;
    d.new_boot_try = 0;
    return d;
  }
  d.new_boot_try = in.boot_try < MAX_TRIES ? in.boot_try + 1 : MAX_TRIES;
  return d;
}

Action on_boot() {
  hal::ota::Bank other;
  int idx = -1;
  BootInputs in;
  in.back_held = (hal::input::raw() & hal::input::Back) != 0;
  in.boot_try = read_try();
  in.other_valid = false;
  // Only pay for the image check when it can matter.
  if (in.back_held || in.boot_try >= MAX_TRIES) in.other_valid = other_is_valid(other, &idx);
  Decision d = decide(in);
  if (d.select_other) {
    if (sys::otadata::select_bank(idx, sys::otadata::Valid) == sys::otadata::Result::Ok) {
      write_try(0);
      return Action::Restart;
    }
    // Could not switch: fall through and keep booting; count the try.
    d.new_boot_try = in.boot_try < MAX_TRIES ? in.boot_try + 1 : MAX_TRIES;
  }
  write_try(d.new_boot_try);
  return Action::Continue;
}

void confirm() {
  hal::ota::mark_valid();
  write_try(0);
}

Action on_selftest_fail(const char* reason) {
  hal::kv::set(NS, "last_fail", reason ? reason : "unknown");
  hal::ota::Bank other;
  int idx = -1;
  if (!other_is_valid(other, &idx)) return Action::Continue;
  if (sys::otadata::select_bank(idx, sys::otadata::Valid) != sys::otadata::Result::Ok) return Action::Continue;
  write_try(0);
  return Action::Restart;
}

const char* switch_name(Switch r) {
  switch (r) {
    case Switch::Ok: return "ok";
    case Switch::NoOtherBank: return "no other bank";
    case Switch::Refused: return "image refused";
    case Switch::WriteFailed: return "otadata write failed";
  }
  return "?";
}

Switch boot_other() {
  hal::ota::Bank other;
  int idx = -1;
  if (!other_bank(other, &idx)) return Switch::NoOtherBank;
  if (sys::imagecheck::check_bank(other, {false}) != sys::imagecheck::Result::Ok) return Switch::Refused;
  if (sys::otadata::select_bank(idx, sys::otadata::Valid) != sys::otadata::Result::Ok) return Switch::WriteFailed;
  write_try(0);
  return Switch::Ok;
}

Switch commit_update(int bank_index) {
  hal::ota::Bank b[2];
  if (hal::ota::banks(b) != 2 || bank_index < 0 || bank_index > 1) return Switch::NoOtherBank;
  if (b[bank_index].running) return Switch::NoOtherBank;
  if (sys::imagecheck::check_bank(b[bank_index], {true}) != sys::imagecheck::Result::Ok) return Switch::Refused;
  if (sys::otadata::select_bank(bank_index, sys::otadata::New) != sys::otadata::Result::Ok) return Switch::WriteFailed;
  write_try(0);
  return Switch::Ok;
}

}  // namespace sys::bootcommit
