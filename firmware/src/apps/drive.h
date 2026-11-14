// Drive (Phase 8 task 8G): a read-only viewer for the file list Harbor pushes to /data/drive.json (name, type, modified,
// size of the user's recent files). Two-line rows (name, then "type . size . age"); Ok opens one file's details, Prev /
// Next there step to the neighbour. The status line says "updated N min ago". The device never holds a Google token and
// never contacts Google; with no snapshot the screen says how to send one.
// Memory: the 50-entry table is one PSRAM block allocated on enter and freed on leave.
// Portable: hal/*, sys/*, ui/*, net/gsnap.
#pragma once
#include "ui/screen.h"

namespace apps {
namespace drive {

extern const ui::Screen drive_screen;

void reset();

// ---- tests ----
int count();
int selected();
bool in_detail();
const char* name(int i);

}  // namespace drive
}  // namespace apps
