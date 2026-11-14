// Companion app (Phase 8 task 8X): one unified inbox. Two-line rows with an icon: chat (Pages / Messages threads that
// are unread or waiting for an answer), bell (reminders due within a day or overdue), calendar (today's events that have
// not ended), cloud (weather alerts from the cached forecast: rain, snow, thunder, extreme heat or cold today and
// tomorrow). Status line "N notifications". Ok opens the source app (a chat row opens its Messages thread). Left
// refreshes Pages first. It does not read phone SMS or phone notifications (out of scope).
// RAM: the item table is one PSRAM block allocated on enter and freed on leave.
// ponytail: items are grouped (chats, reminders, events, weather), not merged by time; upgrade path is a sort by time.
// Portable: hal/*, sys/*, net/*, ui/*.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace companion {

enum class Kind : uint8_t { Chat, Reminder, Event, Weather };

constexpr int kMaxItems = 48;

// ---- test hooks ----
int count();
Kind kind_at(int i);
const char* title_at(int i);
const char* sub_at(int i);
int selected();
bool busy();
const char* message();
void reset();

}  // namespace companion

namespace shell {
extern const ui::Screen companion_screen;  // companion.cpp
}  // namespace shell
}  // namespace apps
