#include "sys/timeutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string>

#include "hal/clock.h"
#include "hal/net.h"
#include "sys/settings.h"
#include <string.h>

namespace timeutil {

int32_t tz_offset_min(const Tz& tz, int64_t utc) {
  if (tz.next_change_unix != 0 && utc >= tz.next_change_unix) return tz.next_offset_min;
  return tz.offset_min;
}
int64_t local_time(const Tz& tz, int64_t utc) { return utc + (int64_t)tz_offset_min(tz, utc) * 60; }

int32_t clamp_ppm(int32_t ppm) {
  if (ppm > kMaxDriftPpm) return kMaxDriftPpm;
  if (ppm < -kMaxDriftPpm) return -kMaxDriftPpm;
  return ppm;
}

static int64_t div_round(int64_t n, int64_t d) { return n >= 0 ? (n + d / 2) / d : -((-n + d / 2) / d); }

bool compute_drift_ppm(int64_t elapsed_s, int64_t error_s, int32_t* ppm) {
  if (elapsed_s < kMinDriftSyncS) return false;
  int64_t v = div_round(error_s * 1000000, elapsed_s);
  if (v > kMaxDriftPpm) v = kMaxDriftPpm;
  if (v < -kMaxDriftPpm) v = -kMaxDriftPpm;
  *ppm = (int32_t)v;
  return true;
}

int64_t apply_drift(int64_t raw_unix, int64_t last_sync_unix, int32_t ppm) {
  ppm = clamp_ppm(ppm);
  const int64_t since = raw_unix - last_sync_unix;
  if (since <= 0) return raw_unix;
  return raw_unix - div_round(since * ppm, 1000000);
}

Civil civil_from_unix(int64_t t) {
  int64_t days = t / 86400;
  int64_t rem = t % 86400;
  if (rem < 0) {
    rem += 86400;
    days--;
  }
  // Howard Hinnant's civil_from_days.
  const int64_t z = days + 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t y = (int64_t)yoe + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1;
  const unsigned m = mp < 10 ? mp + 3 : mp - 9;
  if (m <= 2) y++;
  Civil c;
  c.year = (int)y;
  c.month = (int)m;
  c.day = (int)d;
  c.hour = (int)(rem / 3600);
  c.minute = (int)(rem % 3600 / 60);
  c.second = (int)(rem % 60);
  c.weekday = (int)(((days % 7) + 11) % 7);  // 1970-01-01 was a Thursday (4)
  return c;
}

void format_hhmm(int64_t local_unix, bool rtc_ok, char* out, size_t cap) {
  if (cap == 0) return;
  if (!rtc_ok) {
    snprintf(out, cap, "--:--");
    return;
  }
  const Civil c = civil_from_unix(local_unix);
  snprintf(out, cap, "%02d:%02d", c.hour, c.minute);
}

void format_age(int64_t now, int64_t then, char* out, size_t cap) {
  if (cap == 0) return;
  // now <= 0: callers pass 0 when the clock is not set.
  if (now <= 0 || then <= 0 || then > now + 300) {
    snprintf(out, cap, "time unknown");
    return;
  }
  int64_t d = now - then;
  if (d < 0) d = 0;  // up to 5 min in the future reads as just now
  const int64_t min = d / 60, hr = d / 3600, day = d / 86400;
  if (min < 1) snprintf(out, cap, "just now");
  else if (min < 60) snprintf(out, cap, "%d min ago", (int)min);
  else if (hr < 2) snprintf(out, cap, "an hour ago");
  else if (hr < 24) snprintf(out, cap, "%d hours ago", (int)hr);
  else if (hr < 48) snprintf(out, cap, "yesterday");
  else if (day < 7) snprintf(out, cap, "%d days ago", (int)day);
  else if (day < 35) snprintf(out, cap, "%dw ago", (int)(day / 7));
  else if (day < 365) {
    // ponytail: 30-day months, so 360..364 days clamp to 11mo instead of rolling to 12mo.
    int m = (int)(day / 30);
    snprintf(out, cap, "%dmo ago", m > 11 ? 11 : m);
  } else snprintf(out, cap, "%dy ago", (int)(day / 365));
}

int32_t next_manual_offset_min(int32_t offset_min) {
  int h = (int)(offset_min / 60) + 1;
  if (h > 14) h = -12;
  return h * 60;
}

Tz with_manual_offset(const Tz& tz, int32_t offset_min) {
  Tz o = tz;
  o.offset_min = offset_min;
  o.next_change_unix = 0;
  o.next_offset_min = offset_min;
  return o;
}

SyncResult sync_ntp(uint32_t timeout_ms) {
  SyncResult r;
  const int64_t before = hal::clock::now();
  if (!hal::net::ntp(timeout_ms)) return r;
  const int64_t truth = hal::clock::now();
  r.ok = true;
  r.error_s = before - truth;
  std::string raw;
  const int64_t last = sys::settings::get_raw("clock.last_sync", raw) ? strtoll(raw.c_str(), nullptr, 10) : 0;
  int32_t ppm = 0;
  if (last > 0 && compute_drift_ppm(truth - last, r.error_s, &ppm)) {
    sys::settings::set_int("clock.drift_ppm", ppm);
    r.drift_updated = true;
  }
  r.drift_ppm = sys::settings::get_int("clock.drift_ppm");
  char buf[24];
  snprintf(buf, sizeof buf, "%lld", (long long)truth);
  sys::settings::set_raw("clock.last_sync", buf);
  sys::settings::save();
  return r;
}

}  // namespace timeutil
