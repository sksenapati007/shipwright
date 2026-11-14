// Calendar store (plan 3.2 data schemas, Phase 7B): reads /data/calendar.jsonl as a stream and keeps only a compact
// index of up to 2000 events (24 bytes each, one PSRAM block); titles, places and notes are read back from the card on
// demand, so a 2000-event file never sits in RAM and is never read whole.
//   line 1: {"v":1,"synced":unix,"source":"google|ics"}
//   then:   {"s":unix,"e":unix,"all":false,"t":"title","loc":"","d":"500 chars or less"}   (sorted by s)
// All-day events: s is the local midnight that opens the first day and e the (exclusive) local midnight after the
// last one, the Google / ICS convention (ponytail: Harbor must send local midnights; floating dates are not guessed).
// Times are UTC unix seconds; day numbers are local days (floor((utc + offset) / 86400)), so an event that crosses
// local midnight shows on every day it touches. Portable: hal/* and timeutil only.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "sys/timeutil.h"

namespace sys::calstore {

constexpr const char* PATH = "/data/calendar.jsonl";
constexpr int MAX_EVENTS = 2000;
constexpr size_t LINE_CAP = 4096;     // longer lines are skipped (a 500-char note with every character escaped fits)
constexpr size_t CHUNK = 512;         // card read size
constexpr int TITLE_CAP = 96, LOC_CAP = 64, DESC_CAP = 512;
constexpr int DAY_LIST_MAX = 64;      // ponytail: a day shows its first 64 events, upgrade path is a paged day list

enum class State : uint8_t { NoFile, Ok, Unreadable };

struct Detail {
  char title[TITLE_CAP];
  char loc[LOC_CAP];
  char desc[DESC_CAP];
};

// Reads the file and builds the index with the timezone `tz` (call again after a timezone or file change).
// NoFile: no card or no file. Unreadable: the card file exists but no line parsed as an event or header.
State load(const timeutil::Tz& tz);
void unload();  // frees the index block
State state();
bool loaded();
int count();
bool truncated();          // the file held more than MAX_EVENTS events: the rest were dropped
int skipped();             // lines that were not events or were too long
int64_t synced();          // header "synced", 0 when absent
const char* source();      // "google", "ics" or ""

// Event i (index order = file order): UTC start and end, all-day flag, first and last local day number.
struct Info {
  int64_t s, e;
  bool all;
  int32_t day0, day1;
};
Info info(int i);

// ---- calendar arithmetic (local days) ----
int32_t days_from_civil(int y, int m, int d);   // days since 1970-01-01
void civil_from_days(int32_t days, int* y, int* m, int* d);
int weekday_of_days(int32_t days);              // 0 = Sunday
int days_in_month(int y, int m);
int32_t local_day(const timeutil::Tz& tz, int64_t utc);

// Events per local day for `ndays` days starting at `first_day` (saturating at 255): the month grid's dots.
void day_counts(int32_t first_day, int ndays, uint8_t* out);
// Indexes of the events that touch `day`: all-day events first, then by start. Returns how many (at most `max`).
int events_on(int32_t day, int* out, int max);

// Streamed from the card (the line at the stored offset). False when the card read fails.
bool title(int i, char* out, size_t cap);
bool detail(int i, Detail* out);

}  // namespace sys::calstore
