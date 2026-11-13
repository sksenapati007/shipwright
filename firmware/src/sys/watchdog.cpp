#include "sys/watchdog.h"

namespace sys {
namespace watchdog {
namespace {
void (*g_feed)() = nullptr;
}
void set_feed(void (*fn)()) { g_feed = fn; }
void feed() {
  if (g_feed) g_feed();
}
}  // namespace watchdog
}  // namespace sys
