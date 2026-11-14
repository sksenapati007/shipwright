#include "sys/reminders.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>

#include <new>

#include "hal/fs.h"
#include "hal/power.h"
#include "sys/alarm.h"
#include "sys/fsutil.h"

namespace sys::reminders {
namespace {
Item* g_items = nullptr;  // PSRAM (8M DRAM move), allocated once by load()
int g_n = 0;
bool g_loaded = false;
uint32_t g_next_id = 1;

bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}

bool before(const Item& a, const Item& b) {
  if (a.done != b.done) return !a.done;
  const int64_t ea = effective_due(a), eb = effective_due(b);
  if (ea != eb) return ea < eb;
  return a.id < b.id;
}
void sort_items() { std::sort(g_items, g_items + g_n, before); }

void trim_to(char* dst, size_t cap, const char* src) {
  size_t n = strlen(src);
  if (n > cap - 1) {
    n = cap - 1;
    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;  // do not cut a UTF-8 sequence
  }
  memcpy(dst, src, n);
  dst[n] = 0;
}

void put_line(std::string& out, const Item& it) {
  char head[120];
  snprintf(head, sizeof head, "{\"id\":%u,\"due\":%lld,\"rep\":%d,\"done\":%d,\"sn\":%lld,\"t\":\"", (unsigned)it.id,
           (long long)it.due, (int)it.rep, it.done ? 1 : 0, (long long)it.snooze);
  out += head;
  for (const char* p = it.title; *p; p++) {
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
  out += "\"}\n";
}

bool num_after(const std::string& line, const char* key, long long* v) {
  const size_t p = line.find(key);
  if (p == std::string::npos) return false;
  const char* s = line.c_str() + p + strlen(key);
  char* end = nullptr;
  *v = strtoll(s, &end, 10);
  return end != s;
}

bool parse_line(const std::string& line, Item* it) {
  long long id = 0, due = 0, rep = 0, done = 0, sn = 0;
  if (!num_after(line, "\"id\":", &id) || id <= 0 || !num_after(line, "\"due\":", &due)) return false;
  num_after(line, "\"rep\":", &rep);
  num_after(line, "\"done\":", &done);
  num_after(line, "\"sn\":", &sn);
  const size_t p = line.find("\"t\":\"");
  if (p == std::string::npos) return false;
  std::string t;
  for (size_t i = p + 5; i < line.size(); i++) {
    const char c = line[i];
    if (c == '"') break;
    if (c != '\\') {
      t += c;
      continue;
    }
    if (++i >= line.size()) break;
    const char e = line[i];
    if (e == 'n') t += ' ';
    else if (e == 't') t += ' ';
    else if (e == 'u' && i + 4 < line.size()) {
      const long u = strtol(line.substr(i + 1, 4).c_str(), nullptr, 16);
      t += u > 0 && u < 0x80 ? (char)u : '?';
      i += 4;
    } else t += e;
  }
  *it = Item{};
  it->id = (uint32_t)id;
  trim_to(it->title, kTitleCap, t.c_str());
  it->due = due;
  it->rep = rep == 1 ? Repeat::Daily : rep == 2 ? Repeat::Weekly : Repeat::None;
  it->done = done != 0;
  it->snooze = sn;
  return true;
}

bool save() {
  std::string out;
  for (int i = 0; i < g_n; i++) put_line(out, g_items[i]);
  return fsutil::write_atomic(PATH, out.data(), out.size());
}

// Runs a mutation on a copy of the list; keeps it only when the save worked (a failed write leaves memory = file).
template <typename F>
bool mutate(F f) {
  if (!ensure_loaded()) return false;
  Item backup[kMax];
  const int bn = g_n;
  const uint32_t bid = g_next_id;
  memcpy(backup, g_items, sizeof(Item) * kMax);
  if (!f()) {
    return false;
  }
  sort_items();
  if (save()) return true;
  memcpy(g_items, backup, sizeof(Item) * kMax);
  g_n = bn;
  g_next_id = bid;
  return false;
}

Item* find_mut(uint32_t id) {
  for (int i = 0; i < g_n; i++)
    if (g_items[i].id == id) return &g_items[i];
  return nullptr;
}
}  // namespace

int days_in_month(int year, int month) {
  static const int d[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month < 1 || month > 12) return 30;
  return month == 2 && leap(year) ? 29 : d[month - 1];
}

int64_t unix_from_local(const timeutil::Tz& tz, const timeutil::Civil& c) {
  const int64_t local = days_from_civil(c.year, (unsigned)c.month, (unsigned)c.day) * 86400 + c.hour * 3600 +
                        c.minute * 60 + c.second;
  const int64_t guess = local - (int64_t)tz.offset_min * 60;
  const int32_t off = timeutil::tz_offset_min(tz, guess);
  return local - (int64_t)off * 60;
}

int64_t next_due_after(const timeutil::Tz& tz, int64_t due, Repeat rep, int64_t now) {
  if (rep == Repeat::None || due > now) return due;
  const int64_t step = rep == Repeat::Daily ? 86400 : 7 * 86400;
  const int64_t ldue = timeutil::local_time(tz, due), lnow = timeutil::local_time(tz, now);
  const int64_t k = (lnow - ldue) / step + 1;
  const int64_t lnext = ldue + k * step;
  const timeutil::Civil c = timeutil::civil_from_unix(lnext);
  int64_t u = unix_from_local(tz, c);
  while (u <= now) u += step;  // a DST edge can land the first guess a hair early
  return u;
}

int64_t effective_due(const Item& it) { return it.snooze > it.due ? it.snooze : it.due; }

void reset() {
  if (g_items) hal::power::psram_free_block(g_items);
  g_items = nullptr;
  g_n = 0;
  g_loaded = false;
  g_next_id = 1;
}
bool loaded() { return g_loaded; }

bool load() {
  g_n = 0;
  g_next_id = 1;
  g_loaded = false;
  if (!g_items) {
    void* m = hal::power::psram_alloc(sizeof(Item) * kMax);
    if (!m) return false;
    g_items = new (m) Item[kMax];
  }
  if (!hal::fs::mounted()) return false;
  std::string text;
  if (hal::fs::exists(PATH) || hal::fs::exists("/data/reminders.jsonl.tmp")) {
    if (!fsutil::read_file(PATH, text, 256 * 1024)) return false;
  }
  size_t pos = 0;
  while (pos < text.size() && g_n < kMax) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const std::string line = text.substr(pos, nl - pos);
    pos = nl + 1;
    Item it;
    if (!parse_line(line, &it)) continue;
    g_items[g_n++] = it;
    if (it.id >= g_next_id) g_next_id = it.id + 1;
  }
  sort_items();
  g_loaded = true;
  return true;
}
bool ensure_loaded() { return g_loaded || load(); }

int count() { return ensure_loaded() ? g_n : 0; }
const Item* at(int i) { return ensure_loaded() && i >= 0 && i < g_n ? &g_items[i] : nullptr; }
const Item* find(uint32_t id) { return ensure_loaded() ? find_mut(id) : nullptr; }

uint32_t add(const char* title, int64_t due, Repeat rep) {
  if (!title || !title[0]) return 0;
  uint32_t id = 0;
  const bool ok = mutate([&]() {
    if (g_n >= kMax) return false;
    Item it;
    it.id = id = g_next_id++;
    trim_to(it.title, kTitleCap, title);
    it.due = due;
    it.rep = rep;
    g_items[g_n++] = it;
    return true;
  });
  return ok ? id : 0;
}

bool mark_done(uint32_t id, int64_t now, const timeutil::Tz& tz) {
  return mutate([&]() {
    Item* it = find_mut(id);
    if (!it) return false;
    it->snooze = 0;
    if (it->rep == Repeat::None) it->done = true;
    else it->due = next_due_after(tz, it->due, it->rep, now);
    return true;
  });
}

bool snooze(uint32_t id, int64_t now, int minutes) {
  return mutate([&]() {
    Item* it = find_mut(id);
    if (!it) return false;
    it->snooze = now + (int64_t)minutes * 60;
    return true;
  });
}

bool remove(uint32_t id) {
  return mutate([&]() {
    Item* it = find_mut(id);
    if (!it) return false;
    *it = g_items[--g_n];
    return true;
  });
}

void sync_alarm() {
  if (!ensure_loaded()) return;  // no card: leave the alarm slot alone (it holds the last known state)
  const Item* best = nullptr;
  for (int i = 0; i < g_n; i++) {
    if (g_items[i].done) continue;
    if (!best || effective_due(g_items[i]) < effective_due(*best)) best = &g_items[i];
  }
  if (!best) {
    alarm::clear(alarm::Kind::Reminder);
    return;
  }
  alarm::Alarm a;
  a.due = effective_due(*best);
  a.at = best->due;
  a.arg = best->id;
  trim_to(a.text, sizeof a.text, best->title[0] ? best->title : "Reminder");
  alarm::set(alarm::Kind::Reminder, a);
}

}  // namespace sys::reminders
