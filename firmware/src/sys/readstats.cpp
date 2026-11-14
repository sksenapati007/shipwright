#include "sys/readstats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "budget.h"
#include "hal/fs.h"
#include "sys/fsutil.h"

namespace sys::readstats {
namespace {
constexpr int64_t kMaxSessionS = 86400;  // a longer session is a bad clock

bool g_active = false;
char g_id[9] = "";
int64_t g_start = 0, g_last = 0;
int g_pages = 0;
char g_title_id[9] = "";
char g_title[kTitleCap] = "";
timeutil::Tz g_tz;
int g_lines = -1;  // lines in the log, kept incrementally; -1 = not counted yet (counted once from the file)

void copy_str(char* dst, size_t cap, const char* src) {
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
  return true;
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

int64_t floor_div(int64_t a, int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0); }

bool id_ok(const char* id) {
  if (!id || strlen(id) != 8) return false;
  for (int i = 0; i < 8; i++)
    if (id[i] == '"' || id[i] == '\\' || (unsigned char)id[i] < 0x21 || (unsigned char)id[i] > 0x7E) return false;
  return true;
}

void write_summary(int64_t now) {
  Stats st;
  if (!compute(now, g_tz, &st)) return;
  char head[200];
  snprintf(head, sizeof head,
           "{\"v\":1,\"u\":%lld,\"total_s\":%d,\"total_pages\":%d,\"sessions\":%d,\"streak\":%d,\"today_s\":%d,"
           "\"week_s\":%d,\"books\":[",
           (long long)now, st.total_s, st.total_pages, st.sessions, st.streak, st.today_s, st.week_s);
  std::string out = head;
  for (int i = 0; i < st.ntop; i++) {
    char b[80];
    snprintf(b, sizeof b, "%s{\"b\":\"%s\",\"s\":%d,\"p\":%d}", i ? "," : "", st.top[i].id8, st.top[i].seconds,
             st.top[i].pages);
    out += b;
  }
  out += "]}\n";
  fsutil::write_atomic(SUMMARY_PATH, out.data(), out.size());
}

// Ends the open session at `now` (the last page's reading time is capped at kIdleS).
void close_session(int64_t now) {
  if (!g_active) return;
  g_active = false;
  int64_t tail = now - g_last;
  if (tail < 0) tail = 0;
  if (tail > kIdleS) tail = kIdleS;
  const int64_t end = g_last + tail;
  if (g_pages < 1 || !hal::fs::mounted()) return;
  std::string line = "{\"b\":\"";
  line += g_id;
  line += "\"";
  if (!strcmp(g_title_id, g_id) && g_title[0]) {
    line += ",\"t\":\"";
    put_str(line, g_title);
    line += "\"";
  }
  char tail_s[64];
  snprintf(tail_s, sizeof tail_s, ",\"s\":%lld,\"e\":%lld,\"p\":%d}", (long long)g_start, (long long)end, g_pages);
  line += tail_s;
  if (!fsutil::jsonl_append(LOG_PATH, line.c_str())) return;
  if (g_lines < 0) {  // first session since boot: one read to count what is already there (the new line included)
    std::string all;
    g_lines = 0;
    if (fsutil::read_file(LOG_PATH, all)) each_line(all, [&](const std::string&) { g_lines++; });
  } else {
    g_lines++;
  }
  if (g_lines > kKeepSessions + 40) {  // trim in batches, not every time
    fsutil::jsonl_trim(LOG_PATH, kKeepSessions);
    g_lines = kKeepSessions;
  }
  write_summary(end);
}
}  // namespace

void on_page_turn(const char* id8, int64_t now) {
  if (now <= 0 || !id_ok(id8)) return;
  if (g_active && (strcmp(id8, g_id) != 0 || now - g_last >= kIdleS)) close_session(now);
  if (!g_active) {
    g_active = true;
    memcpy(g_id, id8, 8);
    g_id[8] = 0;
    g_start = now;
    g_pages = 0;
  }
  g_last = now;
  g_pages++;
}

void on_leave(int64_t now) {
  if (now <= 0) return;
  close_session(now);
}

void flush(int64_t now) {
  if (g_active && now - g_last >= kIdleS) close_session(now);
}

void set_title(const char* id8, const char* title) {
  if (!id_ok(id8) || !title) return;
  memcpy(g_title_id, id8, 8);
  g_title_id[8] = 0;
  copy_str(g_title, sizeof g_title, title);
}

void set_tz(const timeutil::Tz& tz) { g_tz = tz; }
bool active() { return g_active; }

void reset() {
  g_active = false;
  g_id[0] = g_title_id[0] = g_title[0] = 0;
  g_start = g_last = 0;
  g_pages = 0;
  g_tz = timeutil::Tz{};
  g_lines = -1;
}

namespace {
// Time-of-day bucket of a second-of-day, and the second-of-day where that bucket ends.
int tod_of(int sod) {
  const int h = sod / 3600;
  return h >= 21 || h < 5 ? kNight : h < 12 ? kMorning : h < 17 ? kAfternoon : kEvening;
}
int tod_end(int sod) {
  const int h = sod / 3600;
  return (h < 5 ? 5 : h < 12 ? 12 : h < 17 ? 17 : h < 21 ? 21 : 24) * 3600;
}

struct BookAgg {
  BookTotal t;
  int64_t first = 0, last = 0;
  std::vector<int64_t> days;  // local day of each session start (deduplicated at the end)
};
}  // namespace

int top_tod(const Stats& st) {
  int best = -1, bs = 0;
  for (int i = 0; i < kTodCount; i++)
    if (st.tod_s[i] > bs) {
      bs = st.tod_s[i];
      best = i;
    }
  return best;
}

bool compute(int64_t now, const timeutil::Tz& tz, Stats* out) { return compute_book(now, tz, nullptr, 0, out, nullptr); }

bool compute_book(int64_t now, const timeutil::Tz& tz, const char* id8, int pct, Stats* out, BookDetail* detail) {
  *out = Stats{};
  if (detail) *detail = BookDetail{};
  if (!hal::fs::mounted()) return false;
  const int64_t today = floor_div(now + timeutil::tz_offset_min(tz, now) * 60LL, 86400);
  out->weekday = (int)(((today + 4) % 7 + 7) % 7);  // day 0 (1970-01-01) was a Thursday
  std::map<int64_t, int> secs;
  std::map<int64_t, int> pages;
  std::string all;
  std::vector<BookAgg> books;
  if (fsutil::read_file(LOG_PATH, all)) {
    each_line(all, [&](const std::string& line) {
      long long s = 0, e = 0, p = 0;
      std::string b, t;
      if (!num_after(line, "\"s\":", &s) || !num_after(line, "\"e\":", &e) || !num_after(line, "\"p\":", &p) ||
          !str_after(line, "\"b\":\"", &b) || b.size() != 8)
        return;
      if (s <= 0 || e < s || e - s > kMaxSessionS || p < 0 || s > now + 86400) return;
      str_after(line, "\"t\":\"", &t);
      const int64_t off = timeutil::tz_offset_min(tz, s) * 60LL;
      for (int64_t cur = s; cur < e;) {
        const int64_t day = floor_div(cur + off, 86400);
        const int sod = (int)(cur + off - day * 86400);
        const int64_t seg_end = std::min(e, day * 86400 + tod_end(sod) - off);  // day edge or time-of-day edge
        const int n = (int)(seg_end - cur);
        secs[day] += n;
        out->tod_s[tod_of(sod)] += n;
        out->wd_s[(int)(((day + 4) % 7 + 7) % 7)] += n;
        cur = seg_end;
      }
      pages[floor_div(s + off, 86400)] += (int)p;
      out->total_s += (int)(e - s);
      out->total_pages += (int)p;
      out->sessions++;
      size_t i = 0;
      while (i < books.size() && strcmp(books[i].t.id8, b.c_str())) i++;
      if (i == books.size()) {
        BookAgg ba;
        copy_str(ba.t.id8, sizeof ba.t.id8, b.c_str());
        books.push_back(ba);
      }
      BookAgg& ba = books[i];
      ba.t.seconds += (int)(e - s);
      ba.t.pages += (int)p;
      ba.t.sessions++;
      if (!ba.first || s < ba.first) ba.first = s;
      if (e > ba.last) ba.last = e;
      ba.days.push_back(floor_div(s + off, 86400));
      if (!t.empty()) copy_str(ba.t.title, kTitleCap, t.c_str());  // the latest title wins
    });
  }
  for (int i = 0; i < 7; i++) {
    const int64_t d = today - 6 + i;
    out->day_s[i] = secs.count(d) ? secs[d] : 0;
    out->day_pages[i] = pages.count(d) ? pages[d] : 0;
    out->week_s += out->day_s[i];
  }
  out->today_s = out->day_s[6];
  out->today_pages = out->day_pages[6];
  auto qualifies = [&](int64_t d) { return secs.count(d) && secs[d] >= kStreakMin * 60; };
  int64_t d = today;
  if (!qualifies(d)) d--;  // today is not over: the streak is not broken yet
  while (qualifies(d)) {
    out->streak++;
    d--;
  }
  out->avg_session_s = out->sessions ? out->total_s / out->sessions : 0;
  out->books = (int)books.size();
  // Finished books: the progress is only in state.json (the log has no percent). Bounded by kMaxBooksChecked reads.
  for (size_t i = 0; i < books.size() && (int)i < kMaxBooksChecked; i++) {
    char sp[48];
    snprintf(sp, sizeof sp, "/data/books/%s/state.json", books[i].t.id8);
    std::string j;
    if (!fsutil::path_ok(sp) || !fsutil::read_file(sp, j, budget::STATE_JSON_MAX)) continue;
    const size_t m = j.find("\"marks\"");
    if (m != std::string::npos) j.resize(m);
    long long v = 0;
    if (num_after(j, "\"pct\":", &v) && v >= 100) out->books_finished++;
  }
  if (detail && id8) {
    for (BookAgg& ba : books) {
      if (strcmp(ba.t.id8, id8)) continue;
      std::sort(ba.days.begin(), ba.days.end());
      ba.days.erase(std::unique(ba.days.begin(), ba.days.end()), ba.days.end());
      BookDetail& bd = *detail;
      bd.found = true;
      bd.seconds = ba.t.seconds;
      bd.pages = ba.t.pages;
      bd.sessions = ba.t.sessions;
      bd.days = (int)ba.days.size();
      bd.first_read = ba.first;
      bd.last_read = ba.last;
      bd.pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
      bd.finished = bd.pct >= 100;
      if (bd.finished) bd.finished_at = ba.last;
      bd.daily_avg_s = bd.days ? bd.seconds / bd.days : 0;
      bd.ppm10 = bd.seconds >= 60 && bd.pages > 0 ? (int)((int64_t)bd.pages * 600 / bd.seconds) : 0;
      if (bd.finished) bd.left_s = 0;
      else if (bd.pct >= 1 && bd.seconds >= kEstimateMinS) bd.left_s = (int)((int64_t)bd.seconds * (100 - bd.pct) / bd.pct);
      if (!bd.finished && bd.left_s >= 0 && bd.daily_avg_s > 0) {
        const int64_t need = (bd.left_s + bd.daily_avg_s - 1) / bd.daily_avg_s;
        bd.est_finish = now + need * 86400;
      }
      break;
    }
  }
  std::stable_sort(books.begin(), books.end(),
                   [](const BookAgg& a, const BookAgg& b) { return a.t.seconds > b.t.seconds; });
  out->ntop = std::min<int>((int)books.size(), kTopBooks);
  for (int i = 0; i < out->ntop; i++) out->top[i] = books[i].t;
  return true;
}

}  // namespace sys::readstats
