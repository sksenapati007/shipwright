// Device-private companion to the frozen hal/clock.h: does the RTC chip answer on I2C (BM8563 at 0x51)?
// hal::clock::rtc_ok() means "the RTC holds a valid time"; a unit whose RTC lost power still answers here, and the boot
// self-test must pass for it (the UI shows "Clock not set", never a rollback to the other firmware).
#pragma once

namespace hal::clock {
bool rtc_present();
}  // namespace hal::clock
