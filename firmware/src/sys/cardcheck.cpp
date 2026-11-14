#include "sys/cardcheck.h"

#include <string.h>

#include "hal/fs.h"

namespace sys {
namespace cardcheck {

uint64_t free_bytes() {
  uint64_t o;
  if (platform_free_override(&o)) return o;
  return hal::fs::free_bytes();
}

namespace {
bool root_lists() {
  return hal::fs::list("/", [](void*, const hal::fs::Ent&) { return false; }, nullptr) >= 0;
}
}  // namespace

State state() {
  if (!hal::fs::mounted()) return platform_presence() == Presence::Present ? State::Unreadable : State::NoCard;
  if (!root_lists()) return State::Unreadable;
  Info info;
  if (platform_info(&info) && info.known && info.total > 0 && free_bytes() < kFullMargin) return State::Full;
  return State::Ok;
}

bool has_room(uint64_t need) {
  if (!hal::fs::mounted()) return false;
  Info info;
  // Without a known capacity (free space unreadable) a write is allowed to try: it reports its own failure.
  if (!(platform_info(&info) && info.known && info.total > 0)) return true;
  return free_bytes() >= need + kFullMargin;
}

const char* title(State s) {
  switch (s) {
    case State::NoCard: return "No SD card";
    case State::Unreadable: return "SD card unreadable";
    case State::Full: return "SD card full";
    default: return "SD card ok";
  }
}

const char* hint(State s) {
  switch (s) {
    case State::NoCard:
      return "Insert a FAT32 card and restart. If a card is in, push it in again; a card the device cannot read also "
             "shows this.";
    case State::Unreadable:
      return "The card could not be read. Copy your files off it on a computer, format it as FAT32 and put the books "
             "and ships back.";
    case State::Full:
      return "Free some space: delete books or ships you do not need, or use a bigger card. Nothing is written until "
             "there is room.";
    default: return "";
  }
}

bool rw_test(const char** why) {
  const char* w = "";
  if (!why) why = &w;
  *why = "";
  if (!hal::fs::mounted()) {
    *why = "No card mounted";
    return false;
  }
  const char* kPath = "/data/.cardtest.tmp";
  hal::fs::mkdirs("/data");
  uint8_t buf[512], back[512];
  hal::fs::File* f = hal::fs::open(kPath, "w");
  if (!f) {
    *why = "Cannot create the test file";
    return false;
  }
  bool ok = true;
  for (int blk = 0; blk < 8 && ok; blk++) {
    for (int i = 0; i < 512; i++) buf[i] = (uint8_t)(i * 7 + blk * 13 + 1);
    ok = hal::fs::write(f, buf, 512) == 512;
  }
  hal::fs::close(f);
  if (!ok) {
    hal::fs::remove(kPath);
    *why = "Write failed";
    return false;
  }
  f = hal::fs::open(kPath, "r");
  if (!f) {
    *why = "Cannot read the test file back";
    return false;
  }
  for (int blk = 0; blk < 8 && ok; blk++) {
    for (int i = 0; i < 512; i++) buf[i] = (uint8_t)(i * 7 + blk * 13 + 1);
    ok = hal::fs::read(f, back, 512) == 512 && memcmp(buf, back, 512) == 0;
  }
  hal::fs::close(f);
  hal::fs::remove(kPath);
  if (!ok) *why = "Read-back differs";
  return ok;
}

}  // namespace cardcheck
}  // namespace sys
