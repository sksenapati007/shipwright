// Power accounting (Shipwright power work). Records where the time went (active / light sleep / deep sleep), how many
// refreshes of each tier ran, Wi-Fi and BLE on-time and battery samples; appends an hourly summary line to
// /data/power.jsonl (capped and trimmed) and estimates the battery drop per hour for Diagnostics > Power.
//  - hal::power::idle() reports light sleep (note_light_sleep) and drives poll(); the display policy reports each
//    refresh (note_refresh); deep sleep calls before_deep_sleep(), the next boot adds the sleep gap from the RTC.
//  - light_sleep_allowed() is the one rule for when idle() may light-sleep (shared by the device and host HALs).
// Portable: only HAL headers and sys/radio, sys/fsutil.
#pragma once
#include <stdint.h>

namespace sys::powerlog {

constexpr const char* kPath = "/data/power.jsonl";
constexpr uint32_t kSampleMs = 5 * 60 * 1000;   // battery sample interval
constexpr uint32_t kHourMs = 60 * 60 * 1000;    // summary interval (active + light + deep time)
constexpr uint32_t kMaxBytes = 64 * 1024;       // file cap (about 450 lines)
constexpr uint32_t kKeepLines = 240;            // kept when the cap is hit (about 10 days)
constexpr int kSamples = 48;                    // battery sample ring
constexpr uint32_t kMinSpanS = 20 * 60;         // shortest span the drop estimate will use
constexpr int kTiers = 4;                       // Deep, Clean, FastSafe, Fast (hal::display::Mode order)

struct Totals {
  uint32_t active_ms, light_ms, deep_ms;
  uint32_t refresh[kTiers];
  uint32_t wifi_ms, ble_ms;
};

// idle() may enter light sleep only with no USB host (this includes USB Drive), no Wi-Fi (a transfer holds it) and
// no BLE up, and not while charging (external power present: a host may be attaching). S4: never light-sleep while a USB host is attached.
bool light_sleep_allowed(bool usb_host, bool wifi_up, bool ble_up, bool charging);
bool light_sleep_allowed_now();  // asks hal::power::usb_host() and sys::radio

void note_light_sleep(uint32_t ms);  // idle() slept this long
void note_refresh(int tier);         // 0 Deep .. 3 Fast
void poll();                         // account time since the last call, sample the battery, write the hourly line
void before_deep_sleep();            // persist the open hour and a marker so the next boot can count the sleep
void flush_hour();                   // write the hourly summary now (tests, or a caller that is about to unmount)

const Totals& totals();  // since boot (deep sleep before this boot is included)
// Battery drop in tenths of a percent per hour from the recent non-charging samples; -1 until enough data.
int drop_per_hour_x10();
int sample_count();
void reset();  // tests: forget everything

}  // namespace sys::powerlog
