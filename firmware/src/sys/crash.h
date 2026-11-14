// Crash reports (Phase 5.5b). The ESP-IDF core dump partition is read, never erased or written (S2: partition writes
// belong to ota_esp32.cpp only). At boot, once the card is mounted, report_if_new() turns a dump that has not been
// reported yet into a short text file /data/crash/<yyyymmdd-hhmmss>.txt (panic reason, PC and backtrace addresses,
// firmware version, time of the report). The dump's fingerprint is remembered in NVS ("sw"/"crash_id") so one dump
// yields one report; the dump itself stays in flash until the next crash overwrites it. The newest 5 reports are listed
// in Settings > Crash reports. Portable: the dump access is the two functions below, implemented per platform
// (hal/esp32/crash_esp32.cpp, hal/host/crash_host.cpp with a fake summary hook).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace sys {
namespace crash {

constexpr const char* kDir = "/data/crash";
constexpr int kKeep = 20;      // reports kept on the card (oldest are removed)
constexpr int kListMax = 5;    // reports shown by the UI
constexpr size_t kNameCap = 40;

struct Summary {
  char reason[80];    // panic reason, e.g. "LoadProhibited"
  char task[20];      // task that crashed
  uint32_t pc;        // faulting program counter
  uint32_t cause;     // exception cause (Xtensa EXCCAUSE)
  uint32_t vaddr;     // exception virtual address
  uint8_t depth;      // valid entries in bt
  bool bt_corrupt;
  uint32_t bt[16];
  char elf_sha[20];   // first 16 hex digits of the crashing image's ELF SHA256 ("" when unknown)
};

// ---- platform seam (read-only) ----
// A valid core dump is present in the partition. *id is a fingerprint of that dump (never 0 when true).
bool dump_present(uint64_t* id);
// Fills the summary of the present dump. False when it cannot be parsed.
bool dump_summary(Summary* out);

// ---- portable ----
// Text of a report (pure; tests). Returns the length written (always NUL-terminated within cap).
size_t format_report(const Summary& s, const char* version, const char* when, char* out, size_t cap);

// Writes the report for an unreported dump. True when a new file was written. False: no dump, already reported, no
// card or card full (then the dump stays unreported and is retried at the next boot). name_out (optional) = file name.
bool report_if_new(char* name_out = nullptr, size_t cap = 0);

// Newest first, at most max (and kListMax by convention) file names (no directory).
int list_reports(char names[][kNameCap], int max);
// Reads the first cap-1 bytes of a report by name. False when missing or the name is not a plain report name.
bool read_report(const char* name, char* out, size_t cap);
// First line the UI shows for a report: "reason  pc 0x...".
bool report_headline(const char* name, char* out, size_t cap);

}  // namespace crash
}  // namespace sys
