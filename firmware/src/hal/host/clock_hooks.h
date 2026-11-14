// Host-only test hook for hal::clock::rtc_present() (hal/clock_probe.h). clock_set_rtc_ok() (hooks.h) scripts "time valid".
#pragma once

namespace hal::host {
void clock_set_rtc_present(bool v);  // the RTC chip answers on I2C; false = the boot self-test fails with "RTC not answering"
}
