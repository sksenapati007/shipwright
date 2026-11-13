// Settings app helpers shared with the shell (timezone object in /data/settings.json, plan 2.6).
#pragma once
#include "sys/timeutil.h"

namespace apps {
namespace shell {
timeutil::Tz load_tz();
void store_tz(const timeutil::Tz& tz);
}  // namespace shell
}  // namespace apps
