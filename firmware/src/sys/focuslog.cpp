#include "sys/focuslog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>

#include <new>

#include "hal/fs.h"
#include "hal/power.h"
#include "sys/fsutil.h"

namespace sys::focuslog {
namespace {
Task* g_tasks = nullptr;  // PSRAM (8M DRAM move)
bool alloc_tasks() {
  if (g_tasks) return true;
  void* m = hal::power::psram_alloc(sizeof(Task) * kMaxTasks);
  if (!m) return false;
  g_tasks = new (m) Task[kMaxTasks];
  return true;
}
int g_n = 0;
uint32_t g_next_id = 1;

void trim_to(char* dst, size_t cap, const char* src) {
  size_t n = strlen(src);
  if (n > cap - 1) {
    n = cap - 1;
    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;  // do not cut a UTF-8 sequence
  }
  memcpy(dst, src, n);
  dst[n] = 0;
}

void put_str(std::string& out, const char* s) {
  for (const char* p = s; *p; p++) {
    const unsigned char c = (unsigned char)*p;
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20) {
      char e[8];
      snprintf(e, sizeof e, "\\u%04x", c);
      out += e;
    } else out += (char)c;
  }
}

bool num_after(const std::string& line, const char* key, long long* v) {
  const size_t p = line.find(key);
  if (p == std::string::npos) return false;
  const char* s = line.c_str() + p + strlen(key);
  char* end = nullptr;
  *v = strtoll(s, &end, 10);
  return end != s;
}

bool str_after(const std::string& line, const char* key, std::string* t) {
  const size_t p = line.find(key);
  if (p == std::string::npos) return false;
  t->clear();
  for (size_t i = p + strlen(key); i < line.size(); i++) {
    const char c = line[i];
    if (c == '"') return true;
    if (c != '\\') {
      *t += c;
      continue;
    }
    if (++i >= line.size()) break;
    const char e = line[i];
    if (e == 'n' || e == 't') *t += ' ';
    else if (e == 'u' && i + 4 < line.size()) {
      const long u = strtol(line.substr(i + 1, 4).c_str(), nullptr, 16);
      *t += u > 0 && u < 0x80 ? (char)u : '?';
      i += 4;
    } else *t += e;
  }
  return true;  // an unterminated string keeps what it has
}

template <typename F>
void each_line(const std::string& all, F f) {
  for (size_t i = 0; i < all.size();) {
    size_t e = all.find('\n', i);
    if (e == std::string::npos) e = all.size();
    if (e > i) f(all.substr(i, e - i));
    i = e + 1;
  }
}

bool todo_save() {
  std::string out;
  for (int i = 0; i < g_n; i++) {
    char head[48];
    snprintf(head, sizeof head, "{\"id\":%u,\"d\":%d,\"t\":\"", (unsigned)g_tasks[i].id, g_tasks[i].done ? 1 : 0);
    out += head;
    put_str(out, g_tasks[i].title);
    out += "\"}\n";
  }
  return fsutil::write_atomic(TODO_PATH, out.data(), out.size());
}

void todo_sort() {
  std::stable_sort(g_tasks, g_tasks + g_n, [](const Task& a, const Task& b) { return !a.done && b.done; });
}
}  // namespace

bool append(const char* label, int64_t start, int minutes) {
  if (minutes < 1) return false;
  char lab[kLabelCap];
  trim_to(lab, sizeof lab, label && label[0] ? label : "Focus");
  std::string line = "{\"t\":\"";
  put_str(line, lab);
  char tail[48];
  snprintf(tail, sizeof tail, "\",\"s\":%lld,\"m\":%d}", (long long)start, minutes);
  line += tail;
  if (!fsutil::jsonl_append(LOG_PATH, line.c_str())) return false;
  std::string all;
  if (fsutil::read_file(LOG_PATH, all)) {
    int lines = 0;
    each_line(all, [&](const std::string&) { lines++; });
    if (lines > kKeepSessions + 40) fsutil::jsonl_trim(LOG_PATH, kKeepSessions);  // trim in batches, not every time
  }
  return true;
}

int summarize(Range r, int64_t now, const timeutil::Tz& tz, Total* out, int max, int* total_min) {
  if (total_min) *total_min = 0;
  if (max <= 0) return 0;
  const int64_t local = timeutil::local_time(tz, now);
  const int64_t offset = local - now;
  const int64_t day0 = local - (((local % 86400) + 86400) % 86400) - offset;  // UTC of local midnight
  const int64_t from = r == Range::Today ? day0 : day0 - 6 * 86400;
  Total rows[kMaxLabels * 2];
  int n = 0, total = 0;
  std::string all;
  if (fsutil::read_file(LOG_PATH, all)) {
    each_line(all, [&](const std::string& line) {
      long long s = 0, m = 0;
      std::string t;
      if (!num_after(line, "\"s\":", &s) || !num_after(line, "\"m\":", &m) || m <= 0 || !str_after(line, "\"t\":\"", &t))
        return;
      if (s < from || s > now + 86400) return;  // outside the range (a far-future start is a bad clock, ignored)
      total += (int)m;
      char lab[kLabelCap];
      trim_to(lab, sizeof lab, t.c_str());
      int i = 0;
      while (i < n && strcmp(rows[i].label, lab)) i++;
      if (i == n) {
        if (n == (int)(sizeof rows / sizeof rows[0])) return;
        snprintf(rows[n].label, sizeof rows[n].label, "%s", lab);
        n++;
      }
      rows[i].minutes += (int)m;
      rows[i].sessions++;
    });
  }
  std::stable_sort(rows, rows + n, [](const Total& a, const Total& b) { return a.minutes > b.minutes; });
  if (n > max) n = max;
  if (n > kMaxLabels) n = kMaxLabels;
  for (int i = 0; i < n; i++) out[i] = rows[i];
  if (total_min) *total_min = total;
  return n;
}

void todo_reset() {
  g_n = 0;
  g_next_id = 1;
  if (g_tasks) hal::power::psram_free_block(g_tasks);
  g_tasks = nullptr;
}

bool todo_load() {
  todo_reset();
  if (!alloc_tasks()) return false;
  if (!hal::fs::mounted()) return false;
  std::string all;
  if (!fsutil::read_file(TODO_PATH, all)) return true;  // no file yet: empty list
  each_line(all, [&](const std::string& line) {
    long long id = 0, d = 0;
    std::string t;
    if (g_n >= kMaxTasks || !num_after(line, "\"id\":", &id) || id <= 0 || !str_after(line, "\"t\":\"", &t)) return;
    num_after(line, "\"d\":", &d);
    Task& k = g_tasks[g_n++];
    k.id = (uint32_t)id;
    k.done = d != 0;
    trim_to(k.title, kLabelCap, t.c_str());
    if (k.id >= g_next_id) g_next_id = k.id + 1;
  });
  todo_sort();
  return true;
}

int todo_count() { return g_n; }
const Task* todo_at(int i) { return i >= 0 && i < g_n ? &g_tasks[i] : nullptr; }
const Task* todo_find(uint32_t id) {
  for (int i = 0; i < g_n; i++)
    if (g_tasks[i].id == id) return &g_tasks[i];
  return nullptr;
}

uint32_t todo_add(const char* title) {
  if (!title || !title[0] || g_n >= kMaxTasks || !alloc_tasks()) return 0;
  Task backup[kMaxTasks];
  memcpy(backup, g_tasks, sizeof(Task) * kMaxTasks);
  const int n = g_n;
  Task& t = g_tasks[g_n++];
  t = Task{};
  t.id = g_next_id;
  trim_to(t.title, kLabelCap, title);
  todo_sort();
  if (!todo_save()) {  // a failed write leaves memory = file
    memcpy(g_tasks, backup, sizeof(Task) * kMaxTasks);
    g_n = n;
    return 0;
  }
  return g_next_id++;
}

bool todo_toggle(uint32_t id) {
  if (!g_tasks) return false;
  Task backup[kMaxTasks];
  memcpy(backup, g_tasks, sizeof(Task) * kMaxTasks);
  bool found = false;
  for (int i = 0; i < g_n; i++)
    if (g_tasks[i].id == id) {
      g_tasks[i].done = !g_tasks[i].done;
      found = true;
    }
  if (!found) return false;
  todo_sort();
  if (!todo_save()) {
    memcpy(g_tasks, backup, sizeof(Task) * kMaxTasks);
    return false;
  }
  return true;
}

bool todo_remove(uint32_t id) {
  if (!g_tasks) return false;
  Task backup[kMaxTasks];
  memcpy(backup, g_tasks, sizeof(Task) * kMaxTasks);
  const int n = g_n;
  int j = 0;
  for (int i = 0; i < g_n; i++)
    if (g_tasks[i].id != id) g_tasks[j++] = g_tasks[i];
  if (j == g_n) return false;
  g_n = j;
  if (!todo_save()) {
    memcpy(g_tasks, backup, sizeof(Task) * kMaxTasks);
    g_n = n;
    return false;
  }
  return true;
}

}  // namespace sys::focuslog
