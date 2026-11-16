#include "sys/moon.h"

#include <math.h>

namespace sys {
namespace moon {

namespace {
constexpr double kPi = 3.14159265358979323846;
// Days since 1970-01-01 of a civil date (Hinnant).
int64_t days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const int64_t yoe = y - era * 400;
  const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}
}  // namespace

Info at(int64_t unix_utc) {
  Info o;
  double age = fmod((double)(unix_utc - kRefNewMoonUnix) / 86400.0, kSynodicDays);
  if (age < 0) age += kSynodicDays;
  o.age_days = age;
  o.fraction = age / kSynodicDays;
  o.waxing = o.fraction < 0.5;
  const double lit = (1.0 - cos(2.0 * kPi * o.fraction)) / 2.0;
  o.illum_pct = (int)lround(lit * 100.0);
  // Eight equal segments centred on the new, quarter and full moons.
  o.phase = (Phase)(((int)floor(o.fraction * 8.0 + 0.5)) % 8);
  return o;
}

Info on_date(int y, int m, int d) { return at(days_from_civil(y, m, d) * 86400 + 12 * 3600); }

const char* phase_name(Phase p) {
  static const char* const kNames[8] = {"New moon",       "Waxing crescent", "First quarter", "Waxing gibbous",
                                        "Full moon",      "Waning gibbous",  "Last quarter",  "Waning crescent"};
  const int i = (int)p;
  return i >= 0 && i < 8 ? kNames[i] : kNames[0];
}

}  // namespace moon
}  // namespace sys
