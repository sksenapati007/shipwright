// Reminder store (Phase 7F): /data/reminders.jsonl, one JSON object per line, written atomically. Also owns the link to
// the alarm service: sync_alarm() arms Kind::Reminder for the earliest active reminder. Portable: hal/* and sys/*.
//   {"id":3,"due":1767268800,"rep":1,"done":0,"sn":0,"t":"Take the pills"}
// rep: 0 none, 1 daily, 2 weekly. sn: snooze-until (0 = none), the effective time is the later of due and sn.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "sys/timeutil.h"

namespace sys::reminders {

constexpr const char* PATH = "/data/reminders.jsonl";
constexpr int kMax = 64;
constexpr size_t kTitleCap = 48;
constexpr int kSnoozeMin = 10;

enum class Repeat : uint8_t { None = 0, Daily = 1, Weekly = 2 };

struct Item {
  uint32_t id = 0;
  char title[kTitleCap] = "";
  int64_t due = 0;  // UTC unix seconds
  Repeat rep = Repeat::None;
  bool done = false;
  int64_t snooze = 0;
};

void reset();           // forget the memory copy (tests, shell reset); the file stays
bool load();            // reads the file; a missing file is an empty list. False with no card or a corrupt-only file
bool loaded();
bool ensure_loaded();   // load() once

int count();
const Item* at(int i);           // active reminders by effective time, then done ones; null out of range
const Item* find(uint32_t id);
int64_t effective_due(const Item& it);

// Each mutation saves; false (and no change visible to the caller's next at()) when the card write failed.
uint32_t add(const char* title, int64_t due, Repeat rep);  // new id, 0 when full / no title / write failed
// None: marks done. Daily/Weekly: moves due to the next slot after `now` (kept in local wall time across DST).
bool mark_done(uint32_t id, int64_t now, const timeutil::Tz& tz);
bool snooze(uint32_t id, int64_t now, int minutes = kSnoozeMin);
bool remove(uint32_t id);

// Arms (or clears) alarm::Kind::Reminder for the earliest active reminder.
void sync_alarm();

// Local wall clock <-> UTC. The local time is civil fields; DST follows the Tz's single known change.
int64_t unix_from_local(const timeutil::Tz& tz, const timeutil::Civil& c);
int days_in_month(int year, int month);
// Next due after `now` for a repeating reminder (due itself when it is still in the future or the rule is None).
int64_t next_due_after(const timeutil::Tz& tz, int64_t due, Repeat rep, int64_t now);

}  // namespace sys::reminders
