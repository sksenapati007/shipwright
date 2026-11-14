#include "sys/timeutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string>

#include "hal/clock.h"
#include "hal/net.h"
#include "sys/settings.h"
#include <string.h>

namespace timeutil {

namespace {

int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}
bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
int month_days(int y, int m) {
  static const int8_t d[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return m == 2 && leap(y) ? 29 : d[m - 1];
}

struct Rule {
  char kind = 'M';  // 'M' month.week.day, 'J' Julian day 1..365 (no Feb 29), 'N' zero-based day 0..365
  int m = 0, w = 0, d = 0, n = 0;
  int32_t time_s = 7200;
};
struct Posix {
  int32_t std_s = 0, dst_s = 0;  // seconds east of UTC
  bool has_dst = false;
  Rule start, end;
};

bool skip_name(const char*& p) {
  if (*p == '<') {
    const char* q = strchr(p, '>');
    if (!q || q - p < 4) return false;  // "<>" and shorter than 3 chars are invalid
    p = q + 1;
    return true;
  }
  int n = 0;
  while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) p++, n++;
  return n >= 3;
}
bool num(const char*& p, int* out, int maxv) {
  if (*p < '0' || *p > '9') return false;
  int v = 0;
  while (*p >= '0' && *p <= '9') {
    v = v * 10 + (*p - '0');
    if (v > 100000) return false;
    p++;
  }
  *out = v;
  return v <= maxv;
}
// [+-]hh[:mm[:ss]] in seconds (sign kept).
bool hms(const char*& p, int32_t* out) {
  int sign = 1;
  if (*p == '+' || *p == '-') sign = *p++ == '-' ? -1 : 1;
  int h, m = 0, s = 0;
  if (!num(p, &h, 167)) return false;
  if (*p == ':') {
    p++;
    if (!num(p, &m, 59)) return false;
    if (*p == ':') {
      p++;
      if (!num(p, &s, 59)) return false;
    }
  }
  *out = sign * (h * 3600 + m * 60 + s);
  return true;
}
bool parse_rule(const char*& p, Rule* r) {
  if (*p == 'M') {
    p++;
    r->kind = 'M';
    if (!num(p, &r->m, 12) || r->m < 1 || *p++ != '.') return false;
    if (!num(p, &r->w, 5) || r->w < 1 || *p++ != '.') return false;
    if (!num(p, &r->d, 6)) return false;
  } else if (*p == 'J') {
    p++;
    r->kind = 'J';
    if (!num(p, &r->n, 365) || r->n < 1) return false;
  } else {
    r->kind = 'N';
    if (!num(p, &r->n, 365)) return false;
  }
  if (*p == '/') {
    p++;
    if (!hms(p, &r->time_s)) return false;
  }
  return true;
}
bool parse_posix(const char* s, Posix* o) {
  const char* p = s;
  if (!skip_name(p)) return false;
  int32_t v;
  if (!hms(p, &v)) return false;
  o->std_s = -v;
  o->dst_s = o->std_s;
  if (*p == 0) return true;
  if (!skip_name(p)) return false;
  o->has_dst = true;
  o->dst_s = o->std_s + 3600;
  if (*p != ',' && *p != 0) {
    if (!hms(p, &v)) return false;
    o->dst_s = -v;
  }
  if (*p == 0) {  // no rule: the US default
    o->start = Rule{'M', 3, 2, 0, 0, 7200};
    o->end = Rule{'M', 11, 1, 0, 0, 7200};
    return true;
  }
  if (*p++ != ',') return false;
  if (!parse_rule(p, &o->start) || *p++ != ',' || !parse_rule(p, &o->end)) return false;
  return *p == 0;
}
// Local wall-clock seconds (as if UTC) at which `r` fires in `year`.
int64_t rule_local(int year, const Rule& r) {
  int64_t day;
  if (r.kind == 'M') {
    const int64_t d1 = days_from_civil(year, (unsigned)r.m, 1);
    const int dow1 = (int)(((d1 % 7) + 11) % 7);  // 0 = Sunday
    int dom = 1 + (r.d - dow1 + 7) % 7 + (r.w - 1) * 7;
    while (dom > month_days(year, r.m)) dom -= 7;
    day = d1 + dom - 1;
  } else if (r.kind == 'J') {
    day = days_from_civil(year, 1, 1) + (r.n - 1) + (leap(year) && r.n >= 60 ? 1 : 0);
  } else {
    day = days_from_civil(year, 1, 1) + r.n;
  }
  return day * 86400 + r.time_s;
}

}  // namespace

bool posix_offset_min(const char* posix, int64_t utc, int32_t* off_min) {
  Posix z;
  if (!posix || !parse_posix(posix, &z)) return false;
  int32_t s = z.std_s;
  if (z.has_dst) {
    const int year = civil_from_unix(utc + z.std_s).year;
    const int64_t st = rule_local(year, z.start) - z.std_s;
    const int64_t en = rule_local(year, z.end) - z.dst_s;
    const bool in_dst = st < en ? (utc >= st && utc < en) : !(utc >= en && utc < st);
    if (in_dst) s = z.dst_s;
  }
  *off_min = s / 60;
  return true;
}

Tz with_posix(const Tz& tz, const char* posix, const char* city, int64_t now) {
  Tz o = tz;
  snprintf(o.posix, sizeof o.posix, "%s", posix ? posix : "");
  snprintf(o.city, sizeof o.city, "%s", city ? city : "");
  int32_t m = 0;
  if (posix_offset_min(o.posix, now, &m)) o.offset_min = m;
  o.next_change_unix = 0;
  o.next_offset_min = o.offset_min;
  return o;
}

int32_t tz_offset_min(const Tz& tz, int64_t utc) {
  int32_t m;
  if (tz.posix[0] && posix_offset_min(tz.posix, utc, &m)) return m;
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
  o.posix[0] = 0;
  o.city[0] = 0;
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
