// Hourly memory log (Phase 11). One line in /log.txt per hour of awake time, and one at a wake from deep sleep when the last
// line is an hour old or older:
//   mem: heap <free> largest <block> psram <free> largest <block> up <minutes>
// so a slow leak shows up as a trend in the log, with no serial cable. Numbers come from hal::power (heap_free, heap_largest,
// psram_free, psram_largest); "up" is the minutes awake in this boot.
// Cost: one SW_LOG line per hour (one card append, rolled by sys/log.h like every line), one NVS write per line (the wall-clock
// time of the last line, kept so that a wake within the hour of the last line stays silent). tick() itself reads the clock only.
// Nothing here starts the radio, wakes the device or draws. The shell calls tick() once per loop pass.
// ponytail: with the RTC not set a wake cannot know how long it slept, so it logs nothing; the awake-hour line still comes.
// Portable: hal/* and sys/log.h only.
#pragma once
#include <stdint.h>

namespace sys::memlog {

constexpr uint32_t kPeriodMs = 60u * 60u * 1000u;
constexpr const char* kNs = "sw";
constexpr const char* kKey = "mem_t";  // wall-clock unix seconds of the last line, decimal

// Call every loop pass. Cheap: a compare, except on the first call of a boot and once an hour.
void tick();
// Tests, shell::reset: forget the per-boot state (the NVS stamp stays, like a real sleep).
void reset();

}  // namespace sys::memlog
