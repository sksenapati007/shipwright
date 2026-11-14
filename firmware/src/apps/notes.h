// Highlights & notes screen (Phase 7.5, task R3): the list of one book's highlights and notes with jump-to, edit,
// delete and export; and the small "Highlight / Add note" chooser the reader shows after a range is selected.
// Store and drawing live in reader/notes. Keys: Back leaves, Ok (or hold Ok) opens the menu on the selected entry,
// Left/Prev and Right/Next move.
//
// Integration (the reader owns the book): the reader calls reader::notes::open(id8, title) when a book opens and
// reader::notes::close() when it is released, reader::notes::set_view_spine() before each render, then
//   - on RangeDone from the selector:  apps::notes::choose(range)    (hold Ok on a word, move, Ok)
//   - from the reader menu entry:      apps::notes::show_list()
//   - in enter():                      apps::notes::take_jump(&spine, &ch) and move the page there when it returns true.
// Portable: hal/* and portable modules only.
#pragma once
#include <stdint.h>

#include "reader/select.h"
#include "ui/screen.h"

namespace apps {
namespace notes {

extern const ui::Screen screen;

// Both need reader::notes::open() to have been called for the book. False when no book's notes are open, the range is
// empty, or the screen stack is full.
bool show_list();
bool choose(const ::reader::select::Range& r);
// After "Jump to" the screen pops and leaves the place here; the reader consumes it once (true = a jump is waiting).
bool take_jump(uint16_t* spine, uint32_t* ch);
void reset();  // forget screen state (shell::reset)

// ---- tests ----
enum class Phase : uint8_t { List, Menu, Confirm, Edit, Choose };
Phase phase();
int selected();
const char* message();  // status line text

}  // namespace notes
}  // namespace apps
