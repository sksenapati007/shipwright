// News (Phase 8 task 8R): RSS / Atom headlines. A list of two-line rows (title, then "source . age"); Ok opens the story in
// the Browser (apps/browser open_url) by its link. The first row refreshes every feed over Wi-Fi (net/feeds), the last one
// opens Manage feeds. Headlines come from /data/news.json, so the list works with Wi-Fi off. There are no default feeds:
// with none the screen says how to add one.
//
// Manage feeds (feeds_screen): the feed list from /data/feeds.json (at most 10), Add feed (on-screen keyboard), and delete
// from an option dialog. Harbor can push /data/feeds.json as a plain file; it is validated on every load.
// Memory: the headline table (50 x 0.6 KB) and the feed list live in PSRAM blocks allocated on enter and freed on leave.
// Portable: hal/*, sys/*, ui/*, net/feeds and the Browser.
#pragma once
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace news {

extern const ui::Screen news_screen;
extern const ui::Screen feeds_screen;

// Pushes Manage feeds (Settings uses this). False when the shell stack is full.
bool open_feeds();
// Forget everything and free the PSRAM blocks (tests, shell::reset).
void reset();

// ---- tests ----
int count();                  // headlines on screen
int selected();               // list row: 0 = Refresh, 1..count = headlines, count + 1 = Manage feeds
bool busy();
const char* message();
const char* headline_title(int i);
const char* headline_link(int i);
int feed_count();

enum class FeedsPhase : uint8_t { List, Menu, Entry };
FeedsPhase feeds_phase();
int feeds_selected();         // 0 = Add feed, 1.. = feeds
const char* feeds_message();

}  // namespace news
}  // namespace apps
