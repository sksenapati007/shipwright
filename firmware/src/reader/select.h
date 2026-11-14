// Word selection on the current reader page (Phase 7.5, task R2): a cursor box that moves word by word and line by
// line, a one-word selection (Ok) and a range selection (hold Ok, move, Ok) for highlights (R3) and the dictionary.
//
// The selector copies the words of one laid-out Page (box, text, chapter character range) when begin() runs, so the
// Page and its scratch memory need not outlive the call. Geometry replays what PageRenderer does (same FontChain advances
// and kerning), in the logical 480 x 800 portrait page, so the box sits exactly over the drawn word. A word is a
// space-delimited stretch of a text run (no-break spaces join); punctuation stays part of the box and of range().text, and
// is trimmed only in current_word() (the dictionary lookup key).
//
// Character offsets: chapter characters in Page::charStart's own unit (codepoints of the extracted text). Inside one page
// they are derived, not stored by the layout: every codepoint of a run counts one, and one gap character is added where a
// word boundary was swallowed (between two runs on a line, and at a line change unless the line ended in a space).
// ponytail: off by one at a paragraph break or a soft hyphen (the layout drops those characters from the runs), upgrade
// path: a per-run char offset in PageTextRun. R3 stores {spine, char_start, char_end}; a highlight drifts at most a few
// characters on pages with such breaks and is re-anchored by the next page's own charStart.
// Portable: no HAL besides hal::power::psram_alloc.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <FreeInkBook.h>
#include <layout/ChapterLayout.h>
#include <render/TtfFont.h>

#include "input/keys.h"

namespace reader {
namespace select {

constexpr int MAX_WORDS = 600;          // words kept per page (the rest of a very dense page cannot be selected)
constexpr size_t POOL_BYTES = 12 * 1024; // word text pool
constexpr size_t WORD_TEXT_MAX = 47;     // bytes kept per word
constexpr size_t RANGE_TEXT_MAX = 256;   // range().text capacity, NUL included

enum class Dir : uint8_t { Left, Right, Up, Down };  // Left/Right = previous/next word, Up/Down = line above/below

// What key() did.
enum class Event : uint8_t {
  None,         // not handled (the caller deals with it: Back leaves the mode) or nothing to move to
  Moved,        // the cursor moved; redraw
  Selected,     // short Ok with no range in progress: range() is the one word under the cursor
  ExtendStart,  // Ok held: the range now grows from this word as the cursor moves
  RangeDone,    // short Ok while extending: range() is anchor..cursor
  Cancelled,    // Back while extending: the range collapsed to the cursor word (selection mode stays)
};

struct Word {
  int16_t x, y, w, h;  // logical page box
  uint32_t cs, ce;     // chapter character range [cs, ce)
  uint16_t toff;       // text pool offset
  uint8_t tlen;
  uint16_t line;       // line number on the page
};

struct Range {
  bool valid = false;
  uint16_t spine = 0;
  uint32_t char_start = 0, char_end = 0;  // [start, end) chapter characters
  char text[RANGE_TEXT_MAX] = "";         // the words joined by single spaces, cut with no marker past the capacity
};

class Selector {
 public:
  ~Selector() { end(); }
  // Copies the page's words and puts the cursor on the first one. False (and inactive) when the page has no words or
  // PSRAM is short. `spine` is stored in range().
  bool begin(const freeink::book::Page& page, freeink::book::FontChain& fonts, uint16_t spine);
  void end();
  bool active() const { return words_ != nullptr; }
  int count() const { return n_; }

  // Moves the cursor (clamped; false when there is nowhere to go). Up/Down pick the word of the adjacent line whose box
  // centre is nearest the cursor's.
  bool move(Dir d);
  // Key handling for the screen: Left/Right/Prev/Next move (Prev = up, Next = down), Ok selects / extends, Back while
  // extending cancels the range. Anything else, and Back otherwise, returns None.
  Event key(input::Key k, bool held);

  bool extending() const { return extending_; }
  int cursor() const { return cur_; }
  int anchor() const { return anchor_; }
  const Word* word(int i) const { return i >= 0 && i < n_ ? &words_[i] : nullptr; }
  const char* word_text(int i) const;  // raw text of word i, "" when out of range

  // The word under the cursor with leading and trailing punctuation trimmed: the dictionary key ("" if none).
  const char* current_word() const { return cur_text_; }
  // anchor..cursor (one word when not extending).
  Range range() const;

  // Inverts the cursor word's box, or every line segment of the range while extending (plus a 2 px frame round the cursor
  // word so its end is visible). 1-bit, no dither. Call after the page is rendered, before the chrome if the frame must stay.
  void draw(uint8_t* native_fb) const;

 private:
  void update_cur();
  Word* words_ = nullptr;
  char* pool_ = nullptr;
  int n_ = 0;
  int cur_ = 0, anchor_ = 0;
  bool extending_ = false;
  uint16_t spine_ = 0;
  char cur_text_[WORD_TEXT_MAX + 1] = "";
};

}  // namespace select
}  // namespace reader
