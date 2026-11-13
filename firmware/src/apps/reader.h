// Reader app (plan 3D): one open book on a screen of the shell stack. Page view through reader/pager, menus and lists
// (chapters, bookmarks) through the display list. Keys: Next/Right next page, Prev/Left previous page, Ok menu,
// Back library. Progress and bookmarks live in /data/books/<id8>/state.json as {spine, char}.
// Portable: only hal/* and portable modules.
#pragma once
#include "reader/session.h"
#include "ui/screen.h"

namespace apps {
namespace book_reader {

extern const ui::Screen reader_screen;

// Library's entry point: remembers `path` and pushes reader_screen on the shell stack. The screen opens the book in
// its enter(); a book that cannot be opened shows the reason and Back returns to the caller. False when the stack is
// full or the path is empty.
bool open(const char* path);

enum class Mode : uint8_t { Page, Menu, Chapters, Marks, Error };

// ---- tests ----
void reset();  // forget the session and all screen state (the shell's own reset does not know this screen)
Mode mode();
::reader::Session& session();
::reader::PagePos page_at();
int mark_count();

}  // namespace book_reader
}  // namespace apps
