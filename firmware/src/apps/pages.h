// Pages app (plan Phase 8 task 8C): the inbox of messages an agent sends through ntfy (net/ntfy). A list (Check now,
// Auto-check, then the pages newest first), a detail screen with the body and the choices (and a typed reply when the
// page allows it), delete with a confirm. Answers are stored at once and delivered when Wi-Fi is available.
// "Auto-check" (settings key pages.auto, default off) lets background_tick() look for pages every 15 minutes while the
// device is awake. Portable: hal/*, sys/*, net/*, ui/*.
#pragma once
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace pages {

constexpr uint32_t kAutoEveryMs = 15u * 60u * 1000u;

enum class Phase : uint8_t { List, Detail, Reply, Confirm };
Phase phase();
int selected();         // list row: 0 Check now, 1 Auto-check, then pages newest first
int detail_choice();    // highlighted row on the detail screen
bool busy();
const char* message();  // transient note under the list
void reset();

// Shell hook: call from the main loop while awake. When pages.auto is on, a topic is configured and 15 minutes have
// passed since the last check it runs the check ONE STEP per call: join a remembered network (up to 6 s), deliver one
// queued answer per call, then poll. Returns the number of new pages on the polling step (0 otherwise). A call never waits
// for more than one network exchange. While a book is open in the reader or a ship is running the check does not start
// (it stays due) and one in progress is dropped with the radio released.
int background_tick();

}  // namespace pages

namespace shell {
extern const ui::Screen pages_screen;  // pages.cpp
}  // namespace shell
}  // namespace apps
