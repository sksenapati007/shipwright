// Highlights and notes (Phase 7.5, task R3): the per-book store, the underline drawn on the page, and the Markdown
// export. The range comes from reader/select (R2): {spine, char_start, char_end, text}.
//
// Store: /data/books/<id8>/notes.json, written atomically (sys::fsutil::write_atomic), at most MAX_NOTES per book. One
// note per line inside a JSON object so the file stays valid JSON and a line-based reader can load it:
//   {"v":1,"notes":[
//   {"s":3,"a":120,"b":180,"c":1794571200,"t":"the quote","n":"my note"},
//   ...
//   ]}
// s = spine, a/b = chapter character range [a, b), c = created (unix), t = quote text, n = note ("" = a plain highlight).
// The array is kept sorted by (spine, a, b). Adding the same range again updates its note.
//
// Page: while a book's notes are open, an overlay hook (reader::set_overlay) underlines every highlighted word on the
// page after it is drawn: 1 px solid, 1-bit, no layout change, so positions and pagination are untouched. The reader
// calls set_view_spine(spine) before each render so the hook knows which chapter the page belongs to.
// ponytail: underlines are drawn in portrait only (the selector replays the portrait page), upgrade path: orientation-aware
// word boxes in reader/select.
// ponytail: highlights anchor on derived character offsets (see select.h), so on a page with paragraph breaks a mark can
// start or end one word early or late, upgrade path: per-run char offsets in PageTextRun.
// ponytail: the table is a PSRAM block that grows by 32 entries up to MAX_NOTES * sizeof(Note) (about 170 KB), upgrade path:
// a budget.h entry once the reader's PSRAM plan is final (budget.h belongs to R7).
// Portable: hal/* and sys/* only.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

#include "reader/select.h"

namespace reader {
namespace notes {

constexpr int MAX_NOTES = 500;
constexpr size_t QUOTE_CAP = 192;  // quote text bytes kept, NUL included
constexpr size_t NOTE_CAP = 120;   // note text bytes kept, NUL included

struct Note {
  uint16_t spine;
  uint32_t cs, ce;
  int64_t created;
  char text[QUOTE_CAP];
  char note[NOTE_CAP];
};

enum class AddResult : uint8_t { Added, Updated, Full, NoMemory, Invalid, WriteFailed };

// Loads /data/books/<id8>/notes.json (a missing or damaged file is an empty store; damaged lines are skipped), installs
// the page overlay, and makes this book the current one. Opening another book closes the first. False: bad id or no PSRAM.
bool open(const char* id8, const char* title);
// Writes nothing (every change is saved at once); frees the table and removes the overlay.
void close();
bool is_open();
const char* id8();
const char* title();

int count();
const Note* at(int i);  // sorted by position; nullptr when out of range

// Adds a highlight (note empty or nullptr) or a note; the same {spine, cs, ce} updates the note instead. Saves at once.
AddResult add(const select::Range& r, const char* note, int64_t created);
bool set_note(int i, const char* note);  // saves
bool remove(int i);                       // saves

// The chapter title for the export, per spine (nullptr: none known).
using ChapterTitleFn = const char* (*)(uint16_t spine);
// Markdown of the whole store: the book title, then per entry the chapter, the quote as a block quote and the note.
std::string markdown(ChapterTitleFn chapter_title);
// Writes /data/books/<id8>/notes.md atomically. False: not open, or the write failed.
bool export_markdown(ChapterTitleFn chapter_title);
// "/data/books/<id8>/notes.md" / ".../notes.json" for the open book ("" when not open).
const char* export_path();
const char* store_path();

// ---- the page ----
void set_view_spine(uint16_t spine);
// What the overlay draws, callable on its own: underlines the highlighted words of `page` (chapter `spine`). Returns the
// number of line segments drawn.
int draw_underlines(uint8_t* native_fb, const freeink::book::Page& page, freeink::book::FontChain& fonts, uint16_t spine);

}  // namespace notes
}  // namespace reader
