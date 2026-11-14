// Connections (plan Phase 8A): the accounts stored on the device (sys::secrets "acct.*"), with removal, and the
// optional GitHub device-flow sign-in (net::ghdevice) shown as a QR code plus a user code. Tokens are never shown or
// returned: a row has a label and a host. When the build has no SHIPWRIGHT_GITHUB_CLIENT_ID the screen says "Add a token
// in Harbor" and offers no sign-in. All state is one small PSRAM block, allocated on enter and freed on leave.
// Portable: hal/*, sys/*, net/*, ui/*.
#pragma once
#include "ui/screen.h"

namespace apps {
namespace shell {
extern const ui::Screen connections_screen;  // Settings pushes this (a row there is a request, see the 8A report)
}  // namespace shell

namespace connections {

enum class Phase : uint8_t { List, Confirm, Starting, Code, Result };

// ---- test hooks ----
Phase phase();
int count();                    // accounts listed
const char* name_at(int i);     // "acct.github"
const char* label_at(int i);
const char* host_at(int i);
int selected();
bool signin_available();        // a client ID is compiled in
const char* message();
void reset();                   // forget module state without freeing (the host harness frees PSRAM itself)

}  // namespace connections
}  // namespace apps
