#include "sys/usage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <string>

#include "hal/clock.h"
#include "hal/fs.h"
#include "sys/fsutil.h"

namespace sys::usage {
namespace {

// round(65536 * 2^(-r/14)), r = 0..13: the fraction of a half-life left after r whole days.
const uint32_t kStep[14] = {65536, 62370, 59358, 56490, 53761, 51165, 48693, 46341, 44102, 41972, 39945, 38015, 36179, 34431};

// Index of the entry to drop: lowest decayed score, oldest seq on a tie.
int weakest(const Table& t, uint32_t now_day) {
  int w = 0;
  for (int i = 1; i < t.n; i++) {
    const uint32_t a = effective(t.e[i], now_day), b = effective(t.e[w], now_day);
    if (a < b || (a == b && t.e[i].seq < t.e[w].seq)) w = i;
  }
  return w;
}

bool better(const Ranked& a, uint32_t aseq, const Ranked& b, uint32_t bseq) {
  return a.score != b.score ? a.score > b.score : aseq > bseq;
}

}  // namespace

uint32_t decay(uint32_t score, uint32_t days) {
  if (days == 0) return score;
  const uint32_t halves = days / kHalfLifeDays;
  if (halves >= 32) return 0;
  uint64_t s = (uint64_t)score >> halves;
  s = (s * kStep[days % kHalfLifeDays]) >> 16;
  return (uint32_t)s;
}

uint32_t effective(const Entry& e, uint32_t now_day) {
  if (e.day == 0 || now_day == 0 || now_day <= e.day) return e.score;
  return decay(e.score, now_day - e.day);
}

bool bump(Table& t, const char* id, uint32_t now_day) {
  if (!id || !id[0] || strlen(id) >= (size_t)kIdCap) return false;
  int at = -1;
  for (int i = 0; i < t.n; i++)
    if (!strcmp(t.e[i].id, id)) at = i;
  if (at < 0) {
    if (t.n < kMaxEntries) {
      at = t.n++;
    } else {
      at = weakest(t, now_day);
    }
    memset(&t.e[at], 0, sizeof t.e[at]);
    snprintf(t.e[at].id, kIdCap, "%s", id);
  }
  Entry& e = t.e[at];
  uint32_t s = effective(e, now_day) + kUnit;
  if (s > kScoreCap) s = kScoreCap;
  e.score = s;
  e.day = now_day ? now_day : e.day;  // an unset clock leaves the stamp alone (no decay is applied then either)
  e.seq = ++t.seq;
  return true;
}

int rank(const Table& t, uint32_t now_day, Ranked* out, int cap) {
  uint32_t seqs[kMaxEntries];
  int n = 0;
  for (int i = 0; i < t.n && n < cap; i++) {
    const uint32_t s = effective(t.e[i], now_day);
    if (s < kThreshold) continue;
    // insertion sort, best first
    Ranked r;
    snprintf(r.id, kIdCap, "%s", t.e[i].id);
    r.score = s;
    int j = n++;
    while (j > 0 && better(r, t.e[i].seq, out[j - 1], seqs[j - 1])) {
      out[j] = out[j - 1];
      seqs[j] = seqs[j - 1];
      j--;
    }
    out[j] = r;
    seqs[j] = t.e[i].seq;
  }
  return n;
}

// ---- JSON: {"v":1,"q":<seq>,"e":[["id",score,day,seq],...]} ----
namespace {
struct P {
  const char* s;
  size_t n, i = 0;
  bool eat(char c) {
    if (i < n && s[i] == c) {
      i++;
      return true;
    }
    return false;
  }
  bool num(uint32_t* v) {
    if (i >= n || s[i] < '0' || s[i] > '9') return false;
    uint64_t x = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
      x = x * 10 + (uint64_t)(s[i] - '0');
      if (x > 0xFFFFFFFFull) return false;
      i++;
    }
    *v = (uint32_t)x;
    return true;
  }
  bool str(char* out) {
    if (!eat('"')) return false;
    size_t k = 0;
    while (i < n && s[i] != '"') {
      char c = s[i++];
      if ((unsigned char)c < 0x20) return false;
      if (c == '\\') {
        if (i >= n || (s[i] != '"' && s[i] != '\\')) return false;
        c = s[i++];
      }
      if (k + 1 >= (size_t)kIdCap) return false;
      out[k++] = c;
    }
    if (!eat('"') || k == 0) return false;
    out[k] = 0;
    return true;
  }
  bool lit(const char* t) {
    const size_t l = strlen(t);
    if (i + l > n || memcmp(s + i, t, l) != 0) return false;
    i += l;
    return true;
  }
};
}  // namespace

bool parse(const char* text, size_t n, Table& t) {
  t = Table();
  Table w;
  P p{text, n};
  uint32_t v = 0;
  if (!p.lit("{\"v\":") || !p.num(&v) || v != 1 || !p.lit(",\"q\":") || !p.num(&w.seq) || !p.lit(",\"e\":[")) return false;
  if (!p.eat(']')) {
    for (;;) {
      if (w.n >= kMaxEntries) return false;
      Entry& e = w.e[w.n];
      memset(&e, 0, sizeof e);
      if (!p.eat('[') || !p.str(e.id) || !p.eat(',') || !p.num(&e.score) || !p.eat(',') || !p.num(&e.day) || !p.eat(',') ||
          !p.num(&e.seq) || !p.eat(']'))
        return false;
      if (e.score > kScoreCap || e.seq > w.seq) return false;
      for (int k = 0; k < w.n; k++)
        if (!strcmp(w.e[k].id, e.id)) return false;
      w.n++;
      if (p.eat(']')) break;
      if (!p.eat(',')) return false;
    }
  }
  if (!p.eat('}')) return false;
  while (p.i < n && (text[p.i] == '\n' || text[p.i] == '\r' || text[p.i] == ' ')) p.i++;
  if (p.i != n) return false;
  t = w;
  return true;
}

std::string serialize(const Table& t) {
  std::string o = "{\"v\":1,\"q\":" + std::to_string(t.seq) + ",\"e\":[";
  bool first = true;
  for (int i = 0; i < t.n; i++) {
    const Entry& e = t.e[i];
    bool ok = e.id[0] != 0;
    for (const char* c = e.id; *c; c++)
      if ((unsigned char)*c < 0x20) ok = false;
    if (!ok) continue;
    if (!first) o += ',';
    first = false;
    o += "[\"";
    for (const char* c = e.id; *c; c++) {
      if (*c == '"' || *c == '\\') o += '\\';
      o += *c;
    }
    o += "\"," + std::to_string(e.score) + "," + std::to_string(e.day) + "," + std::to_string(e.seq) + "]";
  }
  o += "]}\n";
  return o;
}

bool load(Table& t) {
  t = Table();
  if (!hal::fs::mounted()) return false;
  std::string text;
  if (!fsutil::read_file(PATH, text, 8 * 1024)) return false;
  return parse(text.data(), text.size(), t);
}

bool save(const Table& t) {
  if (!hal::fs::mounted()) return false;
  const std::string o = serialize(t);
  return fsutil::write_atomic(PATH, o.data(), o.size());
}

uint32_t today() { return hal::clock::rtc_ok() ? (uint32_t)(hal::clock::now() / 86400) : 0; }

bool record_launch(const char* id) {
  if (!hal::fs::mounted()) return false;
  Table* t = new (std::nothrow) Table();
  if (!t) return false;  // low heap: the launch goes on, it is just not counted
  bool ok = false;
  load(*t);  // missing or corrupt: start empty
  if (bump(*t, id, today())) ok = save(*t);
  delete t;
  return ok;
}

int load_ranked(Ranked* out, int cap) {
  Table* t = new (std::nothrow) Table();
  if (!t) return 0;
  int n = 0;
  if (load(*t)) n = rank(*t, today(), out, cap);
  delete t;
  return n;
}

}  // namespace sys::usage
