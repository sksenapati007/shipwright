// Messages app (Phase 8 task 8X): chat threads over Pages. One thread per agent session; the inbox of net/ntfy (8C) is
// the only store. A thread is the list of pages that share a thread key; each page is a received bubble (outlined
// rounded box) and, once answered, a sent bubble (filled box). Headers read "Agent  Today at 6:12 PM". Typed replies
// use the shared on-screen keyboard and go back over the relay (ntfy::reply: stored first, queued when offline).
// Status line: "MESSAGES  updated N min ago". Hints: back, reply, refresh.
// ponytail: the Page record has no "from" or "thread" field yet (the agent CLI sends both), so the thread key is the page
// title and the sender is "Agent"; upgrade path is thread_key()/sender() reading Page::thread / Page::from once ntfy
// stores them. One reply per page: the user answers the newest unanswered page, then waits for the agent's next one.
// Portable: hal/*, sys/*, net/*, ui/*.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "net/ntfy.h"
#include "sys/timeutil.h"
#include "ui/screen.h"

namespace apps {
namespace messages {

constexpr int kMaxThreads = 64;
constexpr size_t kKeyCap = net::ntfy::kTitleCap;

enum class Phase : uint8_t { Threads, Thread, Quick, Reply };

// ---- shared with the Companion ----
// Thread key and sender name of a page (see the ponytail note above).
void thread_key(const net::ntfy::Page& p, char* out, size_t cap);
const char* sender(const net::ntfy::Page& p);
// "Today at 6:12 PM", "Yesterday at 18:12", "Nov 12 at 6:12 PM" (plus the year when it differs). now <= 0 (clock not set)
// skips the relative day names. "" when then <= 0.
void format_stamp(int64_t now, int64_t then, const timeutil::Tz& tz, bool h24, char* out, size_t cap);
// Joins a remembered network and syncs Pages (delivers queued answers, then polls). True: it synced. `msg` gets a
// one-line outcome for the screen. Records last_updated().
bool sync_pages(char* msg, size_t cap);
int64_t last_updated();  // unix seconds of the last successful sync (0 = none since boot)
// The next entry into the Messages screen opens this thread.
void open_thread(const char* key);

// ---- test hooks ----
Phase phase();
int selected();       // thread list row
int thread_count();
const char* thread_title(int k);
int thread_unread(int k);
bool busy();
const char* message();
int scroll();         // thread view: pixels scrolled from the top
void reset();

}  // namespace messages

namespace shell {
extern const ui::Screen messages_screen;  // messages.cpp
}  // namespace shell
}  // namespace apps
