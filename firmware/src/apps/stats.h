// Reading Stats: boxed All Books / Time of Day / Day of Week panels, from sys::readstats. Back leaves. Portable: hal/*, sys/*, ui/*, gfx/*.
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
