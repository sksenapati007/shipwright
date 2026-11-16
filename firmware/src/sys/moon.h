// Moon phase from the date, no network (Weather app). Mean synodic month 29.530588853 days from the reference new moon
// 2000-01-06 18:14 UTC. The mean model drifts from the real moon by up to about 14 hours (the real month varies a
// little around its mean), which is plenty for "Waxing gibbous, 78 %". Pure, portable.
#pragma once
#include <stdint.h>

namespace sys {
namespace moon {

constexpr double kSynodicDays = 29.530588853;
constexpr int64_t kRefNewMoonUnix = 947182440;  // 2000-01-06 18:14:00 UTC

enum class Phase : uint8_t { New, WaxingCrescent, FirstQuarter, WaxingGibbous, Full, WaningGibbous, LastQuarter, WaningCrescent };

struct Info {
  double age_days = 0;   // 0 at new moon .. kSynodicDays
  double fraction = 0;   // age / month, 0..1 (0.5 = full)
  int illum_pct = 0;     // lit part of the disc, 0..100
  Phase phase = Phase::New;
  bool waxing = true;    // fraction < 0.5
};

// Phase at a UTC unix time (any value, also before 2000).
Info at(int64_t unix_utc);
// Same for a civil date (UTC noon of that day): y, m 1..12, d 1..31.
Info on_date(int y, int m, int d);
const char* phase_name(Phase p);  // "New moon", "Waxing crescent", "First quarter", "Waxing gibbous", "Full moon", ...

}  // namespace moon
}  // namespace sys
