// Search helpers (Phase 7.5, R1): text folding shared by the library filter and in-book search, and the in-book search
// engine. The engine walks the book chapter by chapter through the Session's page cache (one page of text in memory at
// a time, never the whole book), so a hit's position is exact {spine, char} of the page that holds the match and
// survives any relayout. Portable: no hardware includes.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

#include "budget.h"
#include "reader/session.h"

namespace reader {
namespace search {

// Result cap and the hit store (budget::SEARCH_MAX_RESULTS, READER_SEARCH_ARENA).
constexpr int MAX_RESULTS = budget::SEARCH_MAX_RESULTS;
constexpr int SNIPPET_MAX = 88;
constexpr size_t QUERY_MAX = 96;

// Case- and accent-insensitive form of UTF-8 text: ASCII and Latin (Latin-1, Latin Extended-A) letters fold to
// lower-case unaccented ASCII (ss for the sharp s, ae/oe for the ligatures), Greek and Cyrillic fold to lower case,
// combining marks are dropped, every run of white space becomes one space (and leading/trailing white space is kept
// as one space; trim() is the caller's). If `map` is given it receives, for every byte appended to `out`, the byte
// offset of its source character in `in`, plus one final entry: n.
void fold(const char* in, size_t n, std::string* out, std::vector<uint32_t>* map = nullptr);
// fold() of a C string with leading and trailing space removed.
std::string fold_query(const char* s);
// True when `needle` (already folded) occurs in fold(hay).
bool contains_folded(const char* hay, const std::string& needle);

struct Hit {
  uint16_t spine;
  uint32_t ch;                // chapter character offset of the page start: goto_position()-ready
  char snippet[SNIPPET_MAX];  // context around the match, original spelling, white space collapsed
};

// Incremental search: begin(), then step() once per chapter until it returns false. The caller draws "Searching
// chapter N of M" between steps and feeds the watchdog.
class Search {
 public:
  ~Search() { release(); }
  // False when `query` folds to nothing, no book is open, or the hit store cannot be allocated.
  bool begin(Session* s, const char* query);
  // Searches the next chapter. True while chapters remain; false once the search is complete (or failed: err()).
  bool step();
  int chapter() const { return next_; }              // chapters searched so far
  int chapters() const { return total_; }
  int count() const { return n_; }
  bool capped() const { return capped_; }            // stopped at MAX_RESULTS
  Err err() const { return err_; }
  const Hit* hit(int i) const { return i >= 0 && i < n_ ? &hits_[i] : nullptr; }
  void release();                                     // frees the hit store

 private:
  void scan_chapter(uint16_t spine);
  void scan_text(uint16_t spine, uint32_t ch, const std::string& text, size_t carry_len);
  Session* s_ = nullptr;
  std::string q_;
  Hit* hits_ = nullptr;
  int n_ = 0, next_ = 0, total_ = 0;
  bool capped_ = false;
  Err err_ = Err::Ok;
  std::string carry_;       // folded tail of the previous page (a match may straddle a page break)
  std::string carry_orig_;  // its original-spelling text
  uint32_t carry_ch_ = 0;
  bool have_carry_ = false;
};

}  // namespace search
}  // namespace reader
