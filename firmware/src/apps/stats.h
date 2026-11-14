// Reading statistics screen (Phase 7.5 R4): today, this week as seven 1-bit bars on the grid, the streak and the top
// books, from sys::readstats. Back leaves. Portable: hal/*, sys/*, ui/*, gfx/*.
#pragma once
#include "ui/screen.h"

namespace apps {
namespace stats {
// Layout facts for tests.
constexpr int kBarCount = 7;
}  // namespace stats

namespace shell {
extern const ui::Screen stats_screen;
}  // namespace shell
}  // namespace apps
