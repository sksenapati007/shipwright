// Host-only hooks for the Phase 5.5b reliability HALs (core dump summary, SD card probes). Tests call
// reliability_reset() in setUp. Never included from portable code.
#pragma once
#include <stdint.h>

#include "sys/cardcheck.h"
#include "sys/crash.h"

namespace hal::host {

void reliability_reset();

// Pretend a core dump with this fingerprint and summary sits in the partition (id 0 clears it).
void crash_set(uint64_t id, const sys::crash::Summary& s);
void crash_set_summary_fails(bool v);  // dump present but its summary cannot be parsed
void crash_clear();

void cardinfo_set(bool known, uint64_t total, const char* fs);
void cardinfo_set_presence(sys::cardcheck::Presence p);
void cardinfo_set_free(bool override_on, uint64_t free_bytes);

}  // namespace hal::host
