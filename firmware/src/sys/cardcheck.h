// SD card states and the "Check card" diagnostics (Phase 5.5b). One vocabulary for every screen that needs the card:
//   NoCard      nothing mounted (no card, or one the board cannot talk to)
//   Unreadable  mount failed with a card present, or the mounted card cannot list its root
//   Full        free space under kFullMargin (checked again whenever something is about to be written: has_room)
// title()/hint() give the text every screen shows. Portable: hal::fs plus two platform probes (read-only) in
// hal/esp32/cardinfo_esp32.cpp and hal/host/cardinfo_host.cpp.
// ponytail: the frozen hal::fs cannot tell an absent card from one that failed to mount, so on the device a failed
// mount reports NoCard with a hint that covers both; upgrade path: a presence call in hal::fs.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace sys {
namespace cardcheck {

enum class State : uint8_t { Ok, NoCard, Unreadable, Full };
constexpr uint64_t kFullMargin = 1u << 20;  // writes need this much free space on top of their own size

struct Info {
  bool known;       // total / fs are valid
  uint64_t total;   // card capacity in bytes
  char fs[12];      // "FAT32", "FAT16", "exFAT", "unknown"
};
enum class Presence : uint8_t { Unknown, Absent, Present };

// ---- platform seam (read-only) ----
bool platform_info(Info* out);
Presence platform_presence();
// A host test can pretend the card has this much free space; the device never overrides.
bool platform_free_override(uint64_t* out);

// ---- portable ----
uint64_t free_bytes();
State state();
bool has_room(uint64_t need);  // free >= need + kFullMargin
const char* title(State s);    // "No SD card" ...
const char* hint(State s);     // what to do, one paragraph
// Writes /data/.cardtest.tmp (4 KiB pattern), reads it back, removes it. On failure *why names the step.
bool rw_test(const char** why);

}  // namespace cardcheck
}  // namespace sys
