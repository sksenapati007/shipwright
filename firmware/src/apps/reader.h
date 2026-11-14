// Reader app (plan 3D): one open book on a screen of the shell stack. Page view through reader/pager, menus and lists
// (chapters, bookmarks) through the display list. Keys: Next/Right next page, Prev/Left previous page, Ok menu,
// Back library. Progress and bookmarks live in /data/books/<id8>/state.json as {spine, char}.
// Portable: only hal/* and portable modules.
#pragma once
#include <stdint.h>

#include "reader/session.h"
#include "ui/chrome.h"
#include "ui/screen.h"

namespace apps {
namespace book_reader {

extern const ui::Screen reader_screen;

// Library's entry point: remembers `path` and pushes reader_screen on the shell stack. The screen opens the book in
// its enter(); a book that cannot be opened shows the reason and Back returns to the caller. False when the stack is
// full or the path is empty.
bool open(const char* path);

// Sleep resume (plan 2.6): the resume slot holds {kReader, resume_arg()}; after wake the shell passes the arg to
// resume_open(), which finds the book again and reopens it at its saved page. resume_arg() is the open book's id8 as
// a number (0 when no book is open); resume_open() reads the book's path back from /data/books/<id8>/state.json.
int32_t resume_arg();
bool resume_open(int32_t arg);  // false: no state file, bad path or stack full (the shell then stays on Home)

// Fills the live indicators of a chrome top bar (battery, Wi-Fi, clock; clock.24h setting). The title is the caller's.
// Shared with the library screen so both bars read the same way.
void fill_top_bar(ui::chrome::TopBar* tb);

// Search and Results are the in-book search (reader/search.h): the keyboard, then the list of matches.
enum class Mode : uint8_t { Page, Menu, Chapters, Marks, Error, Search, Results, Select };

// Extra reader-menu entries that other Reader+ features register (Look up a word, Highlights & notes, Reading stats,
// Landscape). The entry shows between Bookmarks and Text size. Ok closes the menu back to the page and then calls
// activate(), which may push its own screen. `trail` (optional) gives the small right-column text, e.g. "on".
// Labels are borrowed and must outlive the registration. Registrations survive across books.
struct MenuEntry {
  const char* label;
  const char* (*trail)();
  void (*activate)();
};
constexpr int MAX_MENU_ENTRIES = 8;
bool add_menu_entry(const MenuEntry& e);  // false when full or the label is already registered
void register_builtin_entries();          // Look up a word, Reading stats, Landscape (shell::boot calls it once)
void clear_menu_entries();                // tests

// Search progress observer (tests): called after the "Searching chapter N of M" frame is drawn into the framebuffer.
void set_search_progress_hook(void (*fn)(int chapter, int chapters));

// ---- tests ----
void reset();  // forget the session and all screen state (the shell's own reset does not know this screen)
Mode mode();
::reader::Session& session();
::reader::PagePos page_at();
int mark_count();

}  // namespace book_reader
}  // namespace apps
