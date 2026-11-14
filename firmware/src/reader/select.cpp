#include "reader/select.h"

#include <climits>
#include <stdlib.h>
#include <string.h>

#include "budget.h"
#include "gfx/target.h"
#include "hal/power.h"
#include "reader/dict.h"
#include "text/deva.h"

namespace reader {
namespace select {

static_assert((size_t)MAX_WORDS * sizeof(Word) + POOL_BYTES <= budget::READER_SELECT_BYTES, "selector block exceeds READER_SELECT_BYTES");

using freeink::book::FontChain;
using freeink::book::Page;
using freeink::book::PageTextRun;

namespace {

// UTF-8 decode (the renderer's decodeUtf8 is private to the SDK); malformed bytes count as one codepoint each.
uint32_t next_cp(const char* s, uint32_t len, uint32_t* i) {
  const unsigned char c = (unsigned char)s[*i];
  uint32_t n = 1, cp = c;
  if (c >= 0xF0) { n = 4; cp = c & 0x07; }
  else if (c >= 0xE0) { n = 3; cp = c & 0x0F; }
  else if (c >= 0xC0) { n = 2; cp = c & 0x1F; }
  if (n == 1 || *i + n > len) {
    (*i)++;
    return c;
  }
  for (uint32_t k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)s[*i + k] & 0x3F);
  *i += n;
  return cp;
}

void invert_rect(uint8_t* fb, int x, int y, int w, int h, bool black) {
  for (int yy = y < 0 ? 0 : y; yy < y + h && yy < gfx::H; yy++)
    for (int xx = x < 0 ? 0 : x; xx < x + w && xx < gfx::W; xx++) {
      int nx, ny;
      if (!gfx::to_native(xx, yy, board::UI_ORIENTATION, &nx, &ny)) continue;
      uint8_t& b = fb[ny * gfx::NATIVE_STRIDE + (nx >> 3)];
      const uint8_t m = (uint8_t)(0x80u >> (nx & 7));
      if (black) b &= (uint8_t)~m;
      else b ^= m;
    }
}

}  // namespace

bool Selector::begin(const Page& page, FontChain& fonts, uint16_t spine) {
  end();
  constexpr size_t words_bytes = (size_t)MAX_WORDS * sizeof(Word);
  uint8_t* mem = (uint8_t*)hal::power::psram_alloc(words_bytes + POOL_BYTES);
  if (!mem) return false;
  words_ = (Word*)mem;
  pool_ = (char*)(mem + words_bytes);
  size_t pool_n = 0;
  n_ = 0;
  spine_ = spine;
  uint32_t ch = page.charStart;
  int line = -1;
  int16_t last_base = INT16_MIN;
  bool prev_space = true;  // the previous run ended in a space (or there was none)
  for (uint16_t r = 0; r < page.runCount && n_ < MAX_WORDS; r++) {
    const PageTextRun& run = page.runs[r];
    const bool new_line = r == 0 || run.baselineY != last_base;
    if (new_line) line++;
    if (r > 0 && !prev_space && run.len && run.text[0] != ' ') ch++;  // swallowed gap between runs / lines
    last_base = run.baselineY;
    int32_t pen = run.x;
    uint32_t i = 0, prev = 0;
    int32_t wx0 = 0;
    uint32_t wcs = 0, wstart_byte = 0, count = 0;  // codepoints seen in this run
    bool in_word = false;
    const int16_t asc = fonts.ascent(run.sizePx), lh = fonts.lineHeight(run.sizePx);
    auto close_word = [&](uint32_t end_byte, int32_t x1) {
      if (!in_word || n_ >= MAX_WORDS) {
        in_word = false;
        return;
      }
      // The stored text is real Unicode: Devanagari atoms of the baked page are unfolded here (text/deva.h). Whole
      // codepoints only, at most WORD_TEXT_MAX bytes (longer words are cut, as before).
      char tmp[WORD_TEXT_MAX + 1];
      const size_t tl = deva::unfold_utf8(run.text + wstart_byte, end_byte - wstart_byte, tmp, WORD_TEXT_MAX);
      if (pool_n + tl + 1 <= POOL_BYTES) {
        Word& w = words_[n_++];
        memcpy(pool_ + pool_n, tmp, tl);
        pool_[pool_n + tl] = 0;
        w.toff = (uint16_t)pool_n;
        w.tlen = (uint8_t)tl;
        pool_n += tl + 1;
        w.x = (int16_t)wx0;
        w.w = (int16_t)(x1 - wx0);
        w.y = (int16_t)(run.baselineY - asc);
        w.h = lh;
        w.cs = wcs;
        w.ce = ch + count;
        w.line = (uint16_t)line;
      }
      in_word = false;
    };
    while (i < run.len) {
      const uint32_t at = i;
      const uint32_t cp = next_cp(run.text, run.len, &i);
      if (prev != 0) pen += fonts.kerning(prev, cp, run.sizePx, run.styleFlags);
      if (cp == ' ') {
        close_word(at, pen);
      } else if (!in_word) {
        in_word = true;
        wx0 = pen;
        wcs = ch + count;
        wstart_byte = at;
      }
      pen += fonts.advance(cp, run.sizePx, run.styleFlags);
      prev = cp;
      count += (uint32_t)deva::source_chars(cp);  // a Devanagari atom stands for several source characters
    }
    close_word(run.len, pen);
    ch += count;
    prev_space = run.len > 0 && run.text[run.len - 1] == ' ';
  }
  if (n_ == 0) {
    end();
    return false;
  }
  cur_ = anchor_ = 0;
  extending_ = false;
  update_cur();
  return true;
}

void Selector::end() {
  if (words_) hal::power::psram_free_block(words_);
  words_ = nullptr;
  pool_ = nullptr;
  n_ = cur_ = anchor_ = 0;
  extending_ = false;
  cur_text_[0] = 0;
}

const char* Selector::word_text(int i) const { return i >= 0 && i < n_ ? pool_ + words_[i].toff : ""; }

void Selector::update_cur() {
  cur_text_[0] = 0;
  if (!words_) return;
  size_t n = 0;
  const char* t = dict::trim_punct(word_text(cur_), strlen(word_text(cur_)), &n);
  memcpy(cur_text_, t, n);
  cur_text_[n] = 0;
}

bool Selector::move(Dir d) {
  if (!words_) return false;
  int to = cur_;
  if (d == Dir::Left) {
    to = cur_ - 1;
  } else if (d == Dir::Right) {
    to = cur_ + 1;
  } else {
    const int want = (int)words_[cur_].line + (d == Dir::Up ? -1 : 1);
    const int cx = 2 * words_[cur_].x + words_[cur_].w;  // twice the centre
    int best = -1, best_dx = INT_MAX;
    for (int i = 0; i < n_; i++) {
      if ((int)words_[i].line != want) continue;
      const int dx = abs(2 * words_[i].x + words_[i].w - cx);
      if (dx < best_dx) {
        best_dx = dx;
        best = i;
      }
    }
    if (best < 0) return false;
    to = best;
  }
  if (to < 0 || to >= n_ || to == cur_) return false;
  cur_ = to;
  if (!extending_) anchor_ = cur_;
  update_cur();
  return true;
}

Event Selector::key(input::Key k, bool held) {
  if (!words_) return Event::None;
  switch (k) {
    case input::Key::Left: return move(Dir::Left) ? Event::Moved : Event::None;
    case input::Key::Right: return move(Dir::Right) ? Event::Moved : Event::None;
    case input::Key::Prev: return move(Dir::Up) ? Event::Moved : Event::None;
    case input::Key::Next: return move(Dir::Down) ? Event::Moved : Event::None;
    case input::Key::Ok:
      if (held) {
        if (extending_) return Event::None;
        extending_ = true;
        anchor_ = cur_;
        return Event::ExtendStart;
      }
      if (extending_) {
        extending_ = false;  // range() keeps anchor..cursor until the next move
        return Event::RangeDone;
      }
      anchor_ = cur_;
      return Event::Selected;
    case input::Key::Back:
      if (extending_) {
        extending_ = false;
        anchor_ = cur_;
        return Event::Cancelled;
      }
      return Event::None;
    default: return Event::None;
  }
}

Range Selector::range() const {
  Range r;
  if (!words_) return r;
  const int lo = anchor_ < cur_ ? anchor_ : cur_, hi = anchor_ < cur_ ? cur_ : anchor_;
  r.valid = true;
  r.spine = spine_;
  r.char_start = words_[lo].cs;
  r.char_end = words_[hi].ce;
  size_t n = 0;
  for (int i = lo; i <= hi; i++) {
    const char* t = word_text(i);
    const size_t tl = strlen(t);
    if (i > lo && n + 1 < RANGE_TEXT_MAX) r.text[n++] = ' ';
    for (size_t k = 0; k < tl && n + 1 < RANGE_TEXT_MAX; k++) r.text[n++] = t[k];
  }
  r.text[n] = 0;
  return r;
}

void Selector::draw(uint8_t* fb) const {
  if (!words_ || !fb) return;
  const int lo = anchor_ < cur_ ? anchor_ : cur_, hi = anchor_ < cur_ ? cur_ : anchor_;
  // One inverted box per line segment of the range (the gaps between its words included).
  int i = lo;
  while (i <= hi) {
    int j = i;
    while (j + 1 <= hi && words_[j + 1].line == words_[i].line) j++;
    int top = words_[i].y, bot = words_[i].y + words_[i].h;
    for (int k = i; k <= j; k++) {
      if (words_[k].y < top) top = words_[k].y;
      if (words_[k].y + words_[k].h > bot) bot = words_[k].y + words_[k].h;
    }
    const int x0 = words_[i].x - 1, x1 = words_[j].x + words_[j].w + 1;
    invert_rect(fb, x0, top, x1 - x0, bot - top, false);
    i = j + 1;
  }
  if (extending_) {
    const Word& c = words_[cur_];
    const int x = c.x - 3, y = c.y - 2, w = c.w + 6, h = c.h + 4;  // ring just outside the inverted box
    invert_rect(fb, x, y, w, 2, true);
    invert_rect(fb, x, y + h - 2, w, 2, true);
    invert_rect(fb, x, y, 2, h, true);
    invert_rect(fb, x + w - 2, y, 2, h, true);
  }
}

}  // namespace select
}  // namespace reader
