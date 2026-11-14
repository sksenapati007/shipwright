// Reading statistics (Phase 7.5 R4). The reader reports page turns; sessions are recorded on the card:
//   /data/stats.jsonl  one finished session per line: {"b":"<id8>","t":"<title>","s":<start unix>,"e":<end unix>,"p":<pages>}
//   /data/stats.json   small summary rewritten after every session: totals, streak, today, per-book seconds and pages
// A session ends after kIdleS seconds without a page turn, when another book is turned, or when the reader is left.
// Its end is the last page turn plus the time spent on the last page, capped at kIdleS (the page you were reading when
// you left or fell idle). A streak day is a local day with at least kStreakMin minutes of reading.
// Portable: hal/* and sys/*.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "sys/timeutil.h"

namespace sys::readstats {

constexpr const char* LOG_PATH = "/data/stats.jsonl";
constexpr const char* SUMMARY_PATH = "/data/stats.json";
constexpr int kIdleS = 120;
constexpr int kStreakMin = 5;
constexpr int kKeepSessions = 1000;
constexpr int kTopBooks = 5;
constexpr size_t kTitleCap = 40;

// The reader calls these (id8 as sys::fsutil::id8 makes it; now = hal::clock::now()). A clock that is not set (now <= 0)
// is ignored.
void on_page_turn(const char* id8, int64_t now);
void on_leave(int64_t now);
// Closes a session that has been idle for kIdleS (the stats screen and sleep call this); an active one stays open.
void flush(int64_t now);
// Optional: the display title of the book being read, stored with its next session.
void set_title(const char* id8, const char* title);
// Time zone used for the summary file's day boundaries (the stats screen passes the tz it computes with).
void set_tz(const timeutil::Tz& tz);
bool active();    // a session is open in memory
void reset();     // forget the in-memory session and tz (tests); the files stay

struct BookTotal {
  char id8[9] = "";
  char title[kTitleCap] = "";
  int seconds = 0;
  int pages = 0;
  int sessions = 0;
};
struct Stats {
  int today_s = 0, today_pages = 0;
  int day_s[7] = {};      // the last 7 local days, oldest first; [6] is today
  int day_pages[7] = {};
  int week_s = 0;
  int streak = 0;         // consecutive days with >= kStreakMin minutes; today counts once it qualifies
  int total_s = 0, total_pages = 0, sessions = 0;
  BookTotal top[kTopBooks];  // most seconds first
  int ntop = 0;
  int weekday = 0;        // 0 = Sunday, of today (labels the bars)
};
// Reads the log. False with no card. Sessions that cross local midnight are split between the days; a session with an
// impossible clock (end before start, over a day long, or starting in the future) is ignored.
// ponytail: the day offset is taken at the session start and the log is read in full (<= 1000 lines), upgrade path is
// per-day totals kept in the summary file.
bool compute(int64_t now, const timeutil::Tz& tz, Stats* out);

}  // namespace sys::readstats
