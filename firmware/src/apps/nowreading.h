// Now Reading (Phase 8.5 N1): the page for the most recently read book. Library opens it first (the book list is one key
// away); the lock screen's "Current book" page draws the same layout without the bars and key hints.
//
//   480 x 800 portrait: [top bar]  cover 250 x 370 (left)  |  seven figures, a bold value over a small label (right)
//                       book title (bold, up to two lines), current chapter title, progress bar,
//                       bottom row: flame + "<N> day streak"  |  sun or moon + "<Morning|Afternoon|Evening|Night> Reader"
//   Figures: Reading Time, Time Left, Progress, Daily Avg, Pages/Min, "<N> days / Started <Mon D>",
//            "<Mon D> / Est. Finish Date" ("Finished Date" once the book is done); "-" (en dash) when there is not enough data.
//   Estimates are documented in sys/readstats.h (BookDetail).
// Data: state.json of the latest book (title, progress, spine), sys::readstats (log), reader/cover (cover.sbm, toc.txt).
// Portable: hal/*, sys/*, reader/cover, ui/*, gfx/*.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui/chrome.h"

namespace apps {
namespace nowreading {

constexpr int kFigures = 7;

struct Book {
  char id[9] = "";
  char title[96] = "";
  char author[64] = "";
  char path[128] = "";
  int pct = 0;
  int spine = 0;
  int64_t updated = 0;
};

struct Fig {
  char value[24] = "";
  char label[28] = "";
};

struct Data {
  Book book;
  char chapter[96] = "";  // "" = unknown (no TOC cache, or a text file)
  Fig fig[kFigures];
  int streak = 0;
  int tod = -1;           // sys::readstats::Tod of the "<...> Reader" line, -1 = no reading yet
  bool finished = false;
};

// The book with the newest state.json "updated" under /data/books. False with no card or no book opened yet.
bool latest(Book* out);
// Makes the cover and chapter cache for `b` if missing (a "Working..." frame on the panel first when `show_working`).
// Never fails the caller: without it the screen shows a placeholder.
void prepare(const Book& b, bool show_working);
// Fills the figures, streak, reader type and chapter title (reads the log and the small cache files; no book is opened).
// `now` is UTC unix seconds (0 = clock not set: dates show the dash).
void fill(Data* d, const Book& b, int64_t now);

// Geometry of one drawing: the top bar and hint bar are the Now Reading screen's; the lock page leaves them out.
struct Frame {
  bool bar = true;     // top bar "Now Reading" with the live clock and battery
  bool hints = true;   // key-hint bar: Menu, Browse, Settings, Read
  int top = 0;         // first content row (ignored with a bar: TOP_H + gap)
  int bottom = 0;      // content ends here (ignored with hints: above the hint bar)
};
void draw(ui::chrome::Painter& p, const Data& d, const Frame& f);
// The screen's frame for Library (bar and hints) and the lock screen's (neither; `bottom` is the footer rule).
Frame screen_frame();
Frame lock_frame(int bottom);

// Test helpers.
const char* tod_name(int tod);  // "Morning" ...
void format_duration(int seconds, char* out, size_t cap);  // "1h 12m", "45m"
}  // namespace nowreading
}  // namespace apps
