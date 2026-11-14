// Focus log and todo store (Phase 7G). Two small jsonl files on the card, both written through sys/fsutil:
//   /data/focus.jsonl       one completed focus session per line: {"t":"label","s":<start unix>,"m":<minutes>}
//   /data/focus_todo.jsonl  the todo list, rewritten atomically:   {"id":3,"d":0,"t":"Write report"}
// The session log is appended (and trimmed to the last kKeepSessions lines). Portable: hal/* and sys/*.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "sys/timeutil.h"

namespace sys::focuslog {

constexpr const char* LOG_PATH = "/data/focus.jsonl";
constexpr const char* TODO_PATH = "/data/focus_todo.jsonl";
constexpr size_t kLabelCap = 40;
constexpr int kKeepSessions = 400;
constexpr int kMaxTasks = 32;
constexpr int kMaxLabels = 16;  // rows a summary can return

// Appends a finished focus session. False with no card, an empty label is stored as "Focus".
bool append(const char* label, int64_t start, int minutes);

struct Total {
  char label[kLabelCap] = "";
  int minutes = 0;
  int sessions = 0;
};
enum class Range : uint8_t { Today, Week };
// Productive minutes per label for the local day of `now` (Today) or the last 7 local days including today (Week),
// most minutes first. Returns the rows written (at most max); *total_min covers every label.
// ponytail: the week is a rolling 7 days and more than kMaxLabels labels drop the smallest, upgrade path: week-start
// setting and an "Other" row.
int summarize(Range r, int64_t now, const timeutil::Tz& tz, Total* out, int max, int* total_min);

struct Task {
  uint32_t id = 0;
  char title[kLabelCap] = "";
  bool done = false;
};
void todo_reset();           // forget the memory copy (tests); the file stays
bool todo_load();            // false with no card; a missing file is an empty list
int todo_count();
const Task* todo_at(int i);  // open tasks first (oldest first), then done ones
const Task* todo_find(uint32_t id);
uint32_t todo_add(const char* title);  // 0 when full, empty or the write failed
bool todo_toggle(uint32_t id);
bool todo_remove(uint32_t id);

}  // namespace sys::focuslog
