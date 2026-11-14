// Gmail (Phase 8 task 8G): a read-only viewer for the mail snapshot Harbor pushes to /data/gmail.json (newest 30
// headers: from, subject, snippet, date). Two-line rows (subject, then "from . age"); Ok opens one header (sender, age,
// subject, snippet), Prev / Next there step to the neighbouring message. The status line says "updated N min ago".
// The device never holds a Google token and never contacts Google; with no snapshot the screen says how to send one.
// Memory: the 30-entry table is one PSRAM block allocated on enter and freed on leave.
// Portable: hal/*, sys/*, ui/*, net/gsnap.
#pragma once
#include "ui/screen.h"

namespace apps {
namespace gmail {

extern const ui::Screen gmail_screen;

// Forget everything and free the PSRAM block (tests, shell::reset).
void reset();

// ---- tests ----
int count();
int selected();       // list row
bool in_detail();
const char* subject(int i);

}  // namespace gmail
}  // namespace apps
