// RTC_NOINIT storage for the sleep resume slot (survives deep sleep; validated by a magic value).
#include <esp_attr.h>

#include "sys/sleep.h"

namespace sleepmgr {
RTC_NOINIT_ATTR Resume g_resume_slot;
}
