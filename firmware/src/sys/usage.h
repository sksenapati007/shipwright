// Launch counts for Home's "Frequent" section (Phase 10, task H1). Every launch the user makes from Home adds one
// launch (1000 milli-launches) to that item's score; scores halve every 14 days (decayed lazily, whole days, integer
// math so the host tests and the device agree). At most 32 items are kept (the lowest score is dropped). The table lives
// in /data/usage.json, written atomically once per launch. It is NOT part of the settings backup (privacy), and a
// corrupt file reads as an empty table. Portable: hal + fsutil only.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

namespace sys::usage {

constexpr const char* PATH = "/data/usage.json";
constexpr int kMaxEntries = 32;
constexpr int kIdCap = 64;               // item id (built-in label or ship file name) including NUL
constexpr uint32_t kUnit = 1000;         // one launch, in milli-launches
constexpr uint32_t kHalfLifeDays = 14;
constexpr uint32_t kThreshold = 1500;    // an item needs 1.5 launches of decayed score to be "frequent"
constexpr uint32_t kScoreCap = 1000000;  // 1000 launches: bounds a hand-edited file

struct Entry {
  char id[kIdCap];
  uint32_t score;  // milli-launches as of `day`
  uint32_t day;    // unix day of the last update (0: the clock was not set)
  uint32_t seq;    // launch counter at the last launch: tie-break, larger = more recent
};

struct Table {
  Entry e[kMaxEntries];
  int n = 0;
  uint32_t seq = 0;  // last used launch counter
};

struct Ranked {
  char id[kIdCap];
  uint32_t score;  // decayed, milli-launches
};

// score * 0.5^(days / 14), floored. 0 days returns the score unchanged; 0 for a very old score.
uint32_t decay(uint32_t score, uint32_t days);
// The score of `e` on day `now_day` (no decay when either day is 0 or the clock went backwards).
uint32_t effective(const Entry& e, uint32_t now_day);

// Adds one launch of `id` on `now_day`: decays that entry, adds kUnit, stamps a new seq. A new id in a full table
// replaces the entry with the lowest decayed score (oldest seq on a tie). False for an empty or over-long id.
bool bump(Table& t, const char* id, uint32_t now_day);
// Items at or above kThreshold, best first (score, then most recent launch). Returns the count (<= cap).
int rank(const Table& t, uint32_t now_day, Ranked* out, int cap);

// JSON <-> table. parse() returns false (and an empty table) for anything that is not exactly the format
// serialize() writes; a bad file never half-loads.
bool parse(const char* text, size_t n, Table& t);
std::string serialize(const Table& t);

// Card file. load: false = no file or corrupt
// (table left empty). save: atomic; false without a card.
bool load(Table& t);
bool save(const Table& t);

// Unix day of now (0 while the RTC is not set).
uint32_t today();

// The whole launch: load, bump, save. One card write per call. False without a card or on a write failure.
bool record_launch(const char* id);
// Ranked() over the card file (empty when absent or corrupt).
int load_ranked(Ranked* out, int cap);

}  // namespace sys::usage
