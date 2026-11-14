// Time helpers (plan 2.6): timezone offsets, drift correction, wall-clock breakdown, NTP sync (hal::net, hal::clock,
// settings keys clock.drift_ppm / clock.last_sync). Portable.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace timeutil {

constexpr size_t kPosixCap = 48;  // POSIX TZ rule, NUL included
constexpr size_t kCityCap = 32;   // display name of the chosen city, NUL included

struct Tz {
  int32_t offset_min = 0;           // offset from UTC before next_change_unix (fallback when posix is empty)
  int64_t next_change_unix = 0;     // 0 = no change known (Harbor TIME sync writes these)
  int32_t next_offset_min = 0;      // offset at and after next_change_unix
  char posix[kPosixCap] = {};       // POSIX TZ rule, e.g. "GMT0BST,M3.5.0/1,M10.5.0"; "" = use the offsets above
  char city[kCityCap] = {};         // chosen city ("London, GB"), "" for a manual offset
};

constexpr int32_t kMaxDriftPpm = 500;
constexpr int64_t kMinDriftSyncS = 6 * 3600;

// Offset from UTC at `utc`, minutes: the POSIX rule (daylight saving applies by itself) when tz.posix parses, else the
// stored offsets.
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

// Relative age for status lines ("updated " + this). `now`/`then` are UTC unix seconds; now <= 0 means the clock is not
// set. 'just now' (<60 s), 'N min ago', 'an hour ago', 'N hours ago', 'yesterday', 'N days ago' (2-6 d), 'Nw ago'
// (7-34 d), 'Nmo ago', 'Ny ago'; 'time unknown' when the clock is unset, then <= 0, or then > now + 5 min.
void format_age(int64_t now, int64_t then, char* out, size_t cap);

// POSIX TZ rule "STDoffset[DST[offset][,start[/time],end[/time]]]" (names plain or <+05>; rules Mm.w.d, Jn, n; times may be
// negative or past 24 h) evaluated at `utc`. False (and *off_min untouched) when the string does not parse.
// ponytail: whole-minute offsets and one rule pair, no historical changes; upgrade path is a compiled transition list.
bool posix_offset_min(const char* posix, int64_t utc, int32_t* off_min);
// A city's rule: offset_min is set to the offset at `now`, the next-change fields are cleared (the rule decides).
Tz with_posix(const Tz& tz, const char* posix, const char* city, int64_t now);

// Manual timezone: whole-hour steps -12..+14 wrapping; a manual offset drops any known DST change, rule and city.
int32_t next_manual_offset_min(int32_t offset_min);
Tz with_manual_offset(const Tz& tz, int32_t offset_min);

struct SyncResult {
  bool ok = false;            // NTP answered; the system clock and the RTC now hold network time
  int64_t error_s = 0;        // old clock minus network time, seconds
  bool drift_updated = false; // clock.drift_ppm was recomputed (needs >= 6 h since the previous sync)
  int32_t drift_ppm = 0;      // the stored value after this call
};
// Needs Wi-Fi already joined. On success hal::net::ntp has set clock + RTC; this then stores clock.last_sync and,
// when the previous sync is old enough, clock.drift_ppm (saved to the card when there is one).
// ponytail: drift is measured from raw error since the last sync and replaces the old value, upgrade path is
// averaging several syncs.
SyncResult sync_ntp(uint32_t timeout_ms);

}  // namespace timeutil
