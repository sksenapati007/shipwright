#include <climits>
#include "reader/search.h"
#include "text/deva.h"

#include <string.h>

#include "hal/power.h"
#include "sys/perf.h"
#include "sys/watchdog.h"

namespace reader {
namespace search {
namespace {

// Latin-1 letters C0..FF folded: the base letter, '1' = "ss" (sharp s), '2' = "ae", '3' = "th", '-' = keep as is.
//                         C0-C7     C8-CF     D0-D7     D8-DF     E0-E7     E8-EF     F0-F7     F8-FF
const char kL1[] = "aaaaaa2c" "eeeeiiii" "dnooooo-" "ouuuuy31" "aaaaaa2c" "eeeeiiii" "dnooooo-" "ouuuuy3y";
static_assert(sizeof kL1 - 1 == 64, "Latin-1 fold table");
// Latin Extended-A 0100..017F: base letter, '1' = "ij", '2' = "oe".
const char kLA[] =
    "aaaaaa" "cccccccc" "dddd" "eeeeeeeeee" "gggggggg" "hhhh" "iiiiiiiiii" "11" "jj" "kkk" "llllllllll" "nnnnnnnnn"
    "oooooo" "22" "rrrrrr" "ssssssss" "tttttt" "uuuuuuuuuuuu" "ww" "yyy" "zzzzzz" "s";
static_assert(sizeof kLA - 1 == 128, "Latin Extended-A fold table");

// Decodes one UTF-8 character at p (n bytes left); a bad sequence is one Latin-1 style byte.
uint32_t decode(const uint8_t* p, size_t n, size_t* len) {
  const uint8_t c = p[0];
  if (c < 0x80) { *len = 1; return c; }
  int extra = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
  if (extra < 0 || (size_t)extra >= n) { *len = 1; return c; }
  uint32_t cp = c & (0x3F >> extra);
  for (int i = 1; i <= extra; i++) {
    if ((p[i] & 0xC0) != 0x80) { *len = 1; return c; }
    cp = (cp << 6) | (p[i] & 0x3F);
  }
  *len = (size_t)extra + 1;
  return cp;
}
void encode(uint32_t cp, std::string* o) {
  if (cp < 0x80) *o += (char)cp;
  else if (cp < 0x800) { *o += (char)(0xC0 | (cp >> 6)); *o += (char)(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) { *o += (char)(0xE0 | (cp >> 12)); *o += (char)(0x80 | ((cp >> 6) & 0x3F)); *o += (char)(0x80 | (cp & 0x3F)); }
  else { *o += (char)(0xF0 | (cp >> 18)); *o += (char)(0x80 | ((cp >> 12) & 0x3F)); *o += (char)(0x80 | ((cp >> 6) & 0x3F)); *o += (char)(0x80 | (cp & 0x3F)); }
}
bool is_space(uint32_t cp) {
  return cp <= 0x20 || cp == 0x7F || cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 ||
         cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

}  // namespace

void fold(const char* in, size_t n, std::string* out, std::vector<uint32_t>* map) {
  out->clear();
  if (map) map->clear();
  bool last_space = false;
  auto emit = [&](const char* s, size_t k, size_t at) {
    for (size_t i = 0; i < k; i++) {
      *out += s[i];
      if (map) map->push_back((uint32_t)at);
    }
  };
  for (size_t i = 0; i < n;) {
    size_t len;
    const uint32_t cp = decode((const uint8_t*)in + i, n - i, &len);
    const size_t at = i;
    i += len;
    if (is_space(cp)) {
      if (!last_space) emit(" ", 1, at);
      last_space = true;
      continue;
    }
    if ((cp >= 0x300 && cp <= 0x36F) || cp == 0xAD || (cp >= 0x200B && cp <= 0x200D) || cp == 0xFEFF) continue;
    last_space = false;
    std::string f;
    if (cp < 0x80) {
      f += (char)(cp >= 'A' && cp <= 'Z' ? cp + 32 : cp);
    } else if (cp >= 0xC0 && cp <= 0xFF) {
      const char m = kL1[cp - 0xC0];
      if (m == '-') encode(cp, &f);
      else if (m == '1') f += "ss";
      else if (m == '2') f += "ae";
      else if (m == '3') f += "th";
      else f += m;
    } else if (cp >= 0x100 && cp <= 0x17F) {
      const char m = kLA[cp - 0x100];
      if (m == '1') f += "ij";
      else if (m == '2') f += "oe";
      else f += m;
    } else if (cp == 0x2018 || cp == 0x2019 || cp == 0x201B) {
      f += '\'';
    } else if (cp == 0x201C || cp == 0x201D) {
      f += '"';
    } else if (cp >= 0x391 && cp <= 0x3A9) {
      encode(cp + 32, &f);
    } else if (cp >= 0x410 && cp <= 0x42F) {
      encode(cp + 32, &f);
    } else if (cp >= 0x400 && cp <= 0x40F) {
      encode(cp + 80, &f);
    } else {
      encode(cp, &f);  // ponytail: no case folding beyond Latin, Greek and Cyrillic capitals; Vietnamese (U+1Exx) unfolded
    }
    emit(f.data(), f.size(), at);
  }
  if (map) map->push_back((uint32_t)n);
}

std::string fold_query(const char* s) {
  std::string f;
  fold(s ? s : "", s ? strlen(s) : 0, &f);
  size_t a = 0, b = f.size();
  while (a < b && f[a] == ' ') a++;
  while (b > a && f[b - 1] == ' ') b--;
  return f.substr(a, b - a);
}

bool contains_folded(const char* hay, const std::string& needle) {
  if (needle.empty()) return true;
  std::string f;
  fold(hay ? hay : "", hay ? strlen(hay) : 0, &f);
  return f.find(needle) != std::string::npos;
}

// ---------------------------------------------------------------------------------------------- engine

namespace {
// ponytail: Hit store is allocated per search from PSRAM; internal SRAM is never used for it (plan 1.6).
constexpr size_t kStoreBytes = sizeof(Hit) * MAX_RESULTS;
static_assert(kStoreBytes <= budget::READER_SEARCH_ARENA, "search hit store exceeds READER_SEARCH_ARENA");

// Joins the runs of a page into text. The layout emits one run per word, so runs on one baseline are separated by a
// space; at a new line a trailing hyphen is dropped and the word glued to the next (the hyphen is nearly always one the
// layout added at a soft break). ponytail: a real hyphen at a line end ("well-" / "known") also loses its hyphen and
// is found as "wellknown", upgrade path: a layout flag on runs that carry an added hyphen.
void page_text(const freeink::book::Page& pg, std::string* out) {
  out->clear();
  int last_y = INT_MIN;
  for (uint16_t i = 0; i < pg.runCount; i++) {
    const freeink::book::PageTextRun& r = pg.runs[i];
    if (!out->empty()) {
      if (r.baselineY == last_y) {
        *out += ' ';
      } else if (out->size() >= 2 && out->back() == '-' && (unsigned char)(*out)[out->size() - 2] > ' ' &&
                 (*out)[out->size() - 2] != '-') {
        out->pop_back();
      } else {
        *out += ' ';
      }
    }
    char buf[256];
    for (size_t off = 0; off < r.len;) {  // atoms (Devanagari syllables) back to Unicode, in bounded pieces
      size_t n = r.len - off > 64 ? 64 : r.len - off;
      while (off + n < r.len && ((unsigned char)r.text[off + n] & 0xC0) == 0x80) n++;  // never split a codepoint
      out->append(buf, deva::unfold_utf8(r.text + off, n, buf, sizeof buf));
      off += n;
    }
    last_y = r.baselineY;
  }
}

// Context around [s0, e0) of `t`: original spelling, "..." where cut, no half UTF-8 sequence.
void make_snippet(const std::string& t, size_t s0, size_t e0, char* out) {
  const size_t cap = SNIPPET_MAX - 1;
  size_t mlen = e0 - s0;
  if (mlen > cap - 8) mlen = cap - 8;
  const size_t room = cap - mlen - 6;  // two ellipses
  size_t before = room / 3, after = room - before;
  size_t a = s0 > before ? s0 - before : 0;
  while (a < s0 && ((unsigned char)t[a] & 0xC0) == 0x80) a++;
  if (a > 0) {  // start at a word boundary when one is close
    size_t w = a;
    while (w < s0 && t[w] != ' ') w++;
    if (w < s0 && w - a < 12) a = w + 1;
  }
  size_t b = s0 + mlen + after;
  if (b > t.size()) b = t.size();
  while (b < t.size() && ((unsigned char)t[b] & 0xC0) == 0x80) b--;
  std::string sn;
  if (a > 0) sn += "...";
  for (size_t i = a; i < b; i++) sn += (unsigned char)t[i] < 0x20 ? ' ' : t[i];
  if (b < t.size()) sn += "...";
  size_t n = sn.size() < cap ? sn.size() : cap;
  while (n > 0 && n < sn.size() && ((unsigned char)sn[n] & 0xC0) == 0x80) n--;
  memcpy(out, sn.data(), n);
  out[n] = 0;
}
}  // namespace

bool Search::begin(Session* s, const char* query) {
  release();
  q_ = fold_query(query);
  s_ = s;
  n_ = next_ = 0;
  capped_ = false;
  err_ = Err::Ok;
  have_carry_ = false;
  if (q_.empty() || q_.size() > QUERY_MAX || !s || !s->is_open()) return false;
  hits_ = (Hit*)hal::power::psram_alloc(kStoreBytes);
  if (!hits_) return false;
  total_ = s->spine_count();
  return true;
}

void Search::release() {
  if (hits_) hal::power::psram_free_block(hits_);
  hits_ = nullptr;
  n_ = 0;
}

void Search::scan_text(uint16_t spine, uint32_t ch, const std::string& text, size_t) {
  // T = carried tail of the previous page + " " + this page; only matches reaching into this page count.
  std::string t;
  size_t o_off = 0;
  if (have_carry_) {
    t = carry_orig_;
    t += ' ';
    o_off = t.size();
  }
  t += text;
  std::string f;
  std::vector<uint32_t> map;
  fold(t.data(), t.size(), &f, &map);
  for (size_t pos = f.find(q_); pos != std::string::npos && n_ < MAX_RESULTS; pos = f.find(q_, pos + 1)) {
    const size_t s0 = map[pos], e0 = map[pos + q_.size()];
    if (e0 <= o_off) continue;  // lies wholly in the carried tail: reported with the previous page
    Hit& h = hits_[n_++];
    h.spine = spine;
    h.ch = s0 < o_off ? carry_ch_ : ch;
    make_snippet(t, s0, e0, h.snippet);
  }
  if (n_ >= MAX_RESULTS) capped_ = true;
  // carry: the last bytes of this page's text
  const size_t keep = 2 * q_.size() + 8;
  size_t a = text.size() > keep ? text.size() - keep : 0;
  while (a < text.size() && ((unsigned char)text[a] & 0xC0) == 0x80) a++;
  carry_orig_ = text.substr(a);
  carry_ch_ = ch;
  have_carry_ = !carry_orig_.empty();
}

void Search::scan_chapter(uint16_t spine) {
  Err e = Err::Ok;
  const uint32_t pages = s_->chapter_pages(spine, &e);
  if (e != Err::Ok) {
    err_ = e;
    return;
  }
  have_carry_ = false;  // a match never straddles a chapter
  std::string text;
  for (uint32_t p = 0; p < pages && !capped_; p++) {
    sys::watchdog::feed();
    freeink::book::Page pg;
    e = s_->page(PagePos{spine, p}, &pg);
    if (e != Err::Ok) {
      err_ = e;
      return;
    }
    page_text(pg, &text);
    Position pos;
    if (s_->position_of(PagePos{spine, p}, &pos) != Err::Ok) pos.ch = pg.charStart;
    scan_text(spine, pos.ch, text, 0);
  }
}

bool Search::step() {
  if (!hits_ || next_ >= total_ || capped_ || err_ != Err::Ok) return false;
  sys::perf::Boost boost;
  sys::watchdog::feed();
  scan_chapter((uint16_t)next_);
  next_++;
  return next_ < total_ && !capped_ && err_ == Err::Ok;
}

}  // namespace search
}  // namespace reader
