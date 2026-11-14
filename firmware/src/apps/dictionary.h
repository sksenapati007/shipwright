// Dictionary screen (Phase 7.5, task R2): the definition of one word from a StarDict dictionary under /dict, as plain
// text on the chrome, paged. Chrome title = the word. Keys: Back = return to the caller, Left/Prev = previous page,
// Right/Next = next page, Ok = the next installed dictionary when there is more than one (the choice is stored in
// settings key "dict.name", the dictionary's directory name; unset = the first one, alphabetically).
// Portable: hal/* and portable modules only.
#pragma once
#include "ui/screen.h"

namespace apps {
namespace dictionary {

extern const ui::Screen screen;

// Remembers `word` (punctuation is trimmed, simple inflections are tried) and pushes the screen on the shell stack; the
// lookup runs in enter(). False when the word has no letters or the stack is full.
bool lookup(const char* word);
// Releases memory and forgets the word (shell::reset).
void reset();

// ---- tests ----
enum class State : uint8_t { Idle, Found, NotFound, NoDict, Error };
State state();
const char* word();        // the word as asked for
const char* found_as();    // the key that matched (after trimming / suffix stripping), "" when not found
const char* dict_name();   // bookname of the dictionary shown ("" none)
const char* message();     // the full message of a non-Found state
const char* text();        // definition text
int page();                // 0-based
int pages();
int dict_count();

}  // namespace dictionary
}  // namespace apps
