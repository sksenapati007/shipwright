#include "sys/shloka.h"

namespace sys::shloka {

int count() { return data::kEntryCount; }
const Entry* at(int index) { return index >= 0 && index < data::kEntryCount ? &data::kEntries[index] : nullptr; }

int day_number(int y, int m, int d) {
  if (m < 1 || m > 12 || d < 1 || y < 1970 || y > 9999) return -1;
  static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
  if (d > kDays[m - 1] + (m == 2 && leap ? 1 : 0)) return -1;
  // days from civil (Howard Hinnant), proleptic Gregorian
  y -= m <= 2;
  const int era = y / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int)doe - 719468;
}

int index_for(int y, int m, int d) {
  const int dn = day_number(y, m, d);
  return dn < 0 || data::kEntryCount <= 0 ? -1 : dn % data::kEntryCount;
}
const Entry* today(int y, int m, int d) { return at(index_for(y, m, d)); }

int scene_for(int y, int m, int d, int scenes) {
  const int dn = day_number(y, m, d);
  if (dn < 0 || scenes <= 0 || data::kEntryCount <= 0) return -1;
  return (dn + dn / data::kEntryCount) % scenes;
}

}  // namespace sys::shloka
