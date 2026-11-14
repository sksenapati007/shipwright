// Reading statistics (Phase 7.5 R4). The reader reports page turns; sessions are recorded on the card:
//   /data/stats.jsonl  one finished session per line: {"b":"<id8>","t":"<title>","s":<start unix>,"e":<end unix>,"p":<pages>}
//   /data/stats.json   small summary rewritten after every session: totals, streak, today, per-book seconds and pages
// A session ends after kIdleS seconds without a page turn, when another book is turned, or when the reader is left.
// Its end is the last page turn plus the time spent on the last page, capped at kIdleS (the page you were reading when
// you left or fell idle). A streak day is a local day with at least kStreakMin minutes of reading.
// Phase 8.5 (Now Reading, Reading Stats): the same log also yields time-of-day buckets, weekday totals, sessions, average
// session, books finished and, for one book, the figures of the Now Reading screen (BookDetail below).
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
constexpr int kEstimateMinS = 120;  // reading time needed before time-left / finish estimates are shown
constexpr int kMaxBooksChecked = 300;  // state.json files read to count finished books (the log has <= 1000 sessions)
enum Tod { kMorning = 0, kAfternoon, kEvening, kNight, kTodCount };  // morning 05-12, afternoon 12-17, evening 17-21, night 21-05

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
  // Phase 8.5. Seconds per time of day over the whole log (local clock; a session crossing a boundary is split).
  int tod_s[kTodCount] = {};
  int wd_s[7] = {};       // seconds per weekday over the whole log, 0 = Sunday .. 6 = Saturday (by the day it was read)
  int avg_session_s = 0;  // total_s / sessions
  int books = 0;          // distinct books in the log
  int books_finished = 0; // of those, the ones whose state.json says 100 %
};
// The time of day with the most reading time (a Tod), or -1 with no reading at all. Ties go to the earlier one.
int top_tod(const Stats& st);

// One book's figures (the Now Reading screen). Every estimate is "unknown" (-1 / 0) until there is enough to go on.
struct BookDetail {
  bool found = false;       // the book has at least one session in the log
  int seconds = 0, pages = 0, sessions = 0;
  int days = 0;             // distinct local days it was read on
  int64_t first_read = 0;   // unix start of its first session still in the log (0 = none)
  int64_t last_read = 0;    // unix end of its last session
  int pct = 0;              // progress 0..100 as passed in (state.json)
  bool finished = false;    // pct >= 100
  int64_t finished_at = 0;  // end of the last session when finished
  int daily_avg_s = 0;      // seconds per day it was read on (seconds / days)
  int ppm10 = 0;            // pages per minute times 10 (0 = unknown: under a minute of reading or no pages)
  int left_s = -1;          // estimated reading time left, -1 = unknown
  int64_t est_finish = 0;   // estimated finishing day (unix, same time of day as `now`), 0 = unknown
};
// ESTIMATE (the only one in the app): the progress made while reading is taken as pct points from 0 (the book was read
// from the start), so a full book takes seconds * 100 / pct and what is left is  left_s = seconds * (100 - pct) / pct.
// That is the pages-left / pages-per-minute figure, the page size cancelling out. It needs pct >= 1 and at least
// kEstimateMinS of reading, else unknown. The finish day assumes reading on every day at the book's daily average:
// est_finish = now + ceil(left_s / daily_avg_s) days. A book opened half way (or re-read) makes both estimates pessimistic
// or optimistic; they are labelled "Est.".
// Reads the log. False with no card. Sessions that cross local midnight are split between the days; a session with an
// impossible clock (end before start, over a day long, or starting in the future) is ignored.
// ponytail: the day offset is taken at the session start and the log is read in full (<= 1000 lines), upgrade path is
// per-day totals kept in the summary file.
bool compute(int64_t now, const timeutil::Tz& tz, Stats* out);
// compute() and, from the same pass over the log, the figures of book `id8` (state.json progress `pct`). `detail` may be
// null. False with no card.
bool compute_book(int64_t now, const timeutil::Tz& tz, const char* id8, int pct, Stats* out, BookDetail* detail);

}  // namespace sys::readstats
