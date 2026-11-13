// Time helpers (plan 2.6): timezone offsets, drift correction, wall-clock breakdown. Portable, no HAL.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace timeutil {

struct Tz {
  int32_t offset_min = 0;           // offset from UTC before next_change_unix
  int64_t next_change_unix = 0;     // 0 = no change known
  int32_t next_offset_min = 0;      // offset at and after next_change_unix
};

constexpr int32_t kMaxDriftPpm = 500;
constexpr int64_t kMinDriftSyncS = 6 * 3600;

int32_t tz_offset_min(const Tz& tz, int64_t utc);
int64_t local_time(const Tz& tz, int64_t utc);

int32_t clamp_ppm(int32_t ppm);
// ppm error of the clock over `elapsed_s` seconds when it was off by `error_s` (clock minus truth, in seconds).
// Returns false (and leaves *ppm) when elapsed_s is under 6 h. Result is clamped.
bool compute_drift_ppm(int64_t elapsed_s, int64_t error_s, int32_t* ppm);
// Correct a raw reading: subtract the accumulated error since the last sync.
int64_t apply_drift(int64_t raw_unix, int64_t last_sync_unix, int32_t ppm);

struct Civil {
  int year, month, day, hour, minute, second, weekday;  // weekday 0 = Sunday
};
Civil civil_from_unix(int64_t t);

// "HH:MM" into out (>= 6 bytes). When !rtc_ok writes "--:--".
void format_hhmm(int64_t local_unix, bool rtc_ok, char* out, size_t cap);

}  // namespace timeutil
