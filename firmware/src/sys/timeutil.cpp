#include "sys/timeutil.h"

#include <stdio.h>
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

}  // namespace timeutil
