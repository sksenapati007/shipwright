// Files (Phase 7.5 R6): the SD card file manager screen and its test hooks. Portable: hal/* and portable modules.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace shell {

extern const ui::Screen files_screen;  // files.cpp; Home's "Files" row pushes it
void files_reset();                    // forget the state (shell::reset)

// ---- test hooks ----
enum class FilesPhase : uint8_t { List, Menu, More, Confirm, ConfirmSystem, Rename, NewFolder, Picker };
enum class FilesSort : uint8_t { Name, Size, Type };
FilesPhase files_phase();
const char* files_dir();
int files_count();
const char* files_name(int i);
bool files_is_dir(int i);
int files_selected();
const char* files_message();
FilesSort files_sort();
const char* files_picker_dir();
int files_picker_count();
// Shows this many free bytes in the status line instead of hal::fs::free_bytes() (golden tests; -1 = the real value).
void files_set_free_override(int64_t bytes);

}  // namespace shell
}  // namespace apps
