// Lock screen choice and the quiet wake (Phase 8 task 8L, user-approved extra).
//
//  - Settings > Lock screen picks what the sleep screen shows: Ship art (the default, the original sleep screen), Todo
//    list, Reminders, GitHub issues, Weather, News headlines or Current book. Keys: lock.mode (string), lock.every
//    (minutes: absent = the mode's default, 0 = on wake only, 10 / 30 / 60), lock.quiet (bool, no fetches in the quiet
//    window; ON by default), lock.qfrom / lock.qto (minutes after local midnight, default 23:00 and 07:00; the Settings page
//    edits them in 15 minute steps).
//  - Local options (todo, reminders, book) are redrawn at sleep time. Live options (GitHub, Weather, News) are refreshed
//    while the device deep-sleeps: arm_next() arms the 7F timer wake, and a timer wake that pending() accepts is a QUIET
//    WAKE. The shell runs the ordinary boot flow for it (Back-at-boot rollback, the self-test and its confirm: S5, so a
//    quiet wake never counts as a failed boot) but draws the lock screen instead of the launcher, runs refresh(), and
//    sleeps again once the self-test has passed. Power during a quiet wake cancels it and the normal UI starts.
//  - Skip rules (no fetch, the footer says "offline"): battery under 20 %, safe mode, quiet hours when enabled, no saved
//    Wi-Fi, no clock. A skipped wake changes only the footer: the shell asks footer_offline_at_wake() for the first frame, so
//    the skip needs ONE panel refresh, not two. Below the battery threshold arm_next() arms no timer wake at all (until the
//    next sleep with the battery back at 20 % or charging), so a flat battery is not woken for nothing.
//  - Per-wake state lives in NVS ns "sw": lk_next (unix time of the armed wake), lk_try (last attempt), lk_off (the last
//    wake could not fetch). Caches: /data/weather.json and /data/news.json (the apps' own files) and
//    /cache/lock_github.txt (this module).
// Portable: hal/*, sys/*, net/*. The shell supplies the three things it owns through set_hooks().
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace sys::quietwake {

enum class Mode : uint8_t { Ship, Clock, Todo, Reminders, GitHub, Weather, News, Book };
constexpr int kModes = 8;
const char* mode_key(Mode m);    // settings value: "ship", "clock", "todo", "reminders", "github", "weather", "news", "book"
const char* mode_label(Mode m);  // "Ship art", "Clock", "Todo list", "Reminders", "GitHub issues", "Weather", "News headlines", "Current book"
Mode mode();                     // lock.mode; absent or unknown = Ship
void set_mode(Mode m);           // memory only; the caller saves
Mode next_mode(Mode m);          // the Settings row cycles through the list
bool is_live(Mode m);            // GitHub, Weather, News (fetch over Wi-Fi in a quiet wake)
bool is_timed(Mode m);           // is_live() or Clock: the page has a timed quiet wake and an "Update every" row

// ---- refresh interval ----
constexpr int kEveryDefault = -1;  // setting absent
constexpr int kClockDefaultMin = 15;  // Clock default: every wake is a Clean refresh (see "Hourly Clean" below), so not every minute
int every_setting();               // -1 (default), 0 (on wake), 1, 5, 10, 15, 30, 60 (which ones a mode honours: interval_min)
void set_every(int v);             // memory only
int next_every(int cur);           // live pages: default -> 10 -> 30 -> 60 -> on wake -> default
int next_every(Mode m, int cur);   // Clock: default (15 min) -> 1 -> 5 -> on wake -> default; other modes as above
const char* every_label(int v);    // "Default (30 min)" needs the mode, see every_text
void every_text(Mode m, int setting, char* out, size_t cap);  // "Default, 30 min", "10 min", "On wake"
// Minutes between quiet wakes for `m`: 0 when the mode is not timed or the setting is "on wake" (no timed wake). Clock: 15
// (default), 1 or 5; any other stored value reads as the default. Live pages: 10, 30, 60 or the mode default (1, 5 and 15
// belong to the Clock page and read as the default).
int interval_min(Mode m);
int interval_min(Mode m, int setting);
bool quiet_hours_enabled();  // lock.quiet; ON when the setting was never written
void set_quiet_hours(bool on);
constexpr int kQuietFromDefault = 23 * 60, kQuietToDefault = 7 * 60;  // minutes after local midnight
int quiet_from_min();  // lock.qfrom, default 23:00; an out-of-range stored value reads as the default
int quiet_to_min();    // lock.qto, default 07:00
// True when `minute_of_day` (0..1439, local time) is inside [from, to), wrapping past midnight; from == to is an empty
// window (never quiet); -1 (unknown time) is never quiet.
bool in_quiet_window(int minute_of_day, int from_min, int to_min);
bool in_quiet_window(int minute_of_day);  // with the stored window
bool in_quiet_hours(int local_hour);      // in_quiet_window(local_hour * 60), kept for callers that only know the hour

// ---- the Clock page (task L1, user-approved extra) ----
// Settings > Lock screen > Clock shows HH:MM, the weekday and date, and the battery. While the device sleeps a timer wake
// redraws it at the next minute / 5 minute / 15 minute boundary (UTC boundaries are local boundaries: every zone offset is a
// multiple of 15 minutes). The wake is a QUIET WAKE like the live pages' but never starts Wi-Fi or any radio (refresh() returns
// before the radio step for a mode that is not live) and is skipped by none of the network skip rules.
//  - Quiet hours: inside the window the clock only updates on 15 minute boundaries (an interval of 1 or 5 min drops to 15
//    min); the footer says so (clock_quiet_fallback()). With an interval of 15 min or more nothing changes.
//  - Panel refresh: a panel refresh after deep sleep has no differential baseline (display.h: begin(false)) and
//    Diagnostics::boot() always draws the first frame of a wake Clean, so EVERY clock wake is a Clean refresh (a black and
//    white flash). That is why the default is 15 min, not 1. clock_clean_due() / clock_mark_clean() are NOT called by the
//    shell yet. ponytail: Clean on every wake; upgrade path: the shell uses them to draw Fast between hourly Cleans (needs a
//    seamless/baseline-keeping first frame in Diagnostics::boot, or a HAL change request), then the default may drop to 1 min.
// Battery cost per day (ESTIMATE, there is no measured current in this repo; on-device item in docs/ON-DEVICE-CHECKLIST.md):
//  (the 1 min figures are for the explicit 1 min choice; the default is 15 min)
//  awake per wake = boot + the S5 self-test's 5 s key window (selftest.h KEY_STUCK_MS) + one panel refresh (measured on the
//  X4: Clean 1.34 s, partial 0.49 s, DEVLOG) = about 6.5 s at an assumed 40 mA average = 0.072 mAh; deep sleep ~0.02 mA
//  (assumed). 1 min default, quiet hours 23:00-07:00 at 15 min: 960 + 32 = ~990 wakes = ~71 mAh/day plus ~0.5 mAh sleep
//  = ~4.8 % of a 1500 mAh cell per day (about 20 days). 5 min: ~198 wakes = ~14 mAh = ~1 %/day. 15 min: ~96 wakes = ~7 mAh.
//  The 5 s self-test window is the dominant term; a 0.49 s partial refresh is only ~0.005 mAh of the 0.072.
constexpr int kClockMinDelayS = 10;   // a boundary closer than this (the wake just finished) waits for the next one
constexpr int kClockEarlyMaxS = 20;   // the timer is armed at most this early (RC drift); the page shows the boundary time
// The wake interval in minutes for the Clock page at the boundary `at` (UTC unix): the setting, or 15 inside quiet hours when
// the setting is shorter. 0 = on wake only.
int clock_interval_at(int64_t at);
// UTC time of the next Clock wake after `now`: the first boundary of clock_interval_at() that is at least kClockMinDelayS away.
int64_t clock_next_due(int64_t now);
// True when `now` is inside quiet hours (enabled) and the configured interval is 1..14 min: the page updates every 15 min.
bool clock_quiet_fallback(int64_t now);
// The time the Clock page should show for a draw at `now`: lk_next when this boot is a timer wake that came up to
// kClockEarlyMaxS before it (the oscillator ran fast), otherwise `now`.
int64_t clock_shown_time(int64_t now);
// True when the frame drawn at `now` should be a Clean refresh: the local hour differs from the one of the last Clean.
bool clock_clean_due(int64_t now);
void clock_mark_clean(int64_t now);  // record that a Clean refresh of the clock page was made at `now`

// ---- skip rules ----
enum class Skip : uint8_t { None, LowBattery, SafeMode, QuietHours, NoWifi, NoClock };
constexpr uint8_t kMinBatteryPct = 20;
struct SkipIn {
  bool batt_ok;  // gauge answered
  uint8_t pct;
  bool charging;
  bool safe_mode;
  bool quiet_enabled;
  int local_hour;  // -1 when unknown
  int local_min = -1;  // minute of the day, local; when >= 0 it is used instead of local_hour
  int quiet_from = kQuietFromDefault, quiet_to = kQuietToDefault;  // minutes after midnight
  int saved_wifi;  // remembered networks
  bool clock_ok;
};
Skip skip_reason(const SkipIn& in);  // pure, first failing rule in the order of the enum
Skip skip_now(int64_t now);          // gathers the inputs from the HAL, settings, safemode and secrets
// What the footer of the FIRST frame of a quiet wake should say: true when the mode is live and this wake cannot refresh
// (any skip rule applies) or the last wake could not. The shell draws that footer before the fetch step, so a skipped wake
// is one refresh instead of a cached frame followed by an "offline" redraw.
bool footer_offline_at_wake(Mode m, int64_t now);
// Local minute of the day for a UTC time from the local_hour hook (-1 when unknown).
int local_minute_of_day(int64_t utc);
const char* skip_text(Skip s);       // "low battery", "safe mode", ...

// ---- shell hooks ----
struct Hooks {
  bool (*autojoin)(uint32_t timeout_ms);  // join a saved network (the Wi-Fi app's autojoin); radio already held
  int (*local_hour)(int64_t utc);         // local hour of day 0..23, -1 when unknown
  bool (*cancel)();                       // Power pressed: abort the fetch
};
void set_hooks(const Hooks& h);

// ---- scheduling ----
constexpr int64_t kSlackS = 180;       // a timer wake this early still counts as the armed one
constexpr int64_t kAlarmGuardS = 150;  // an alarm due within this belongs to the normal UI
constexpr int kMinDelayS = 60;
// True when this boot is a quiet wake: a timer wake with lk_next armed and reached, the clock set, and no alarm due.
// Needs only NVS and the RTC slot (called before the card is mounted).
bool pending(int64_t now);
// Before deep sleep (after sys::alarm::arm_for_sleep): arms the timer wake for the next refresh, or clears lk_next when
// the mode has none. Leaves an alarm's earlier timer alone. Returns true when a lock wake is armed.
bool arm_next(int64_t now);
// True when the battery is below kMinBatteryPct and not charging: no quiet wake is armed then.
bool battery_blocks_wakes();
int64_t next_wake();  // lk_next, 0 = none
bool last_offline();  // the last wake (or sleep-time redraw) could not refresh
void set_last_offline(bool v);

// ---- the refresh itself ----
struct Result {
  Skip skip = Skip::None;
  bool live = false;       // the mode is a live one
  bool fetched = false;    // a new answer was written to the cache
  bool offline = false;    // live mode, and no fetch happened or it failed
  bool cancelled = false;  // Power was pressed
};
// Checks the skip rules and, for a live mode, joins Wi-Fi, fetches with strict timeouts, writes the cache and releases the
// radio. Records the attempt (lk_try) and the offline flag. `now` is UTC unix seconds.
Result refresh(Mode m, int64_t now);
// Appends one line to the power log file ({"t","wake":"lock","mode","ok","off","skip","pct"}) so quiet wakes show up next
// to the hourly summaries; call right before sleeping.
void record_wake(Mode m, const Result& r, int64_t now);

// ---- the GitHub cache (/cache/lock_github.txt) ----
constexpr const char* kGithubCache = "/cache/lock_github.txt";
constexpr const char* kGithubUrl =
    "https://api.github.com/search/issues?q=is%3Aopen+is%3Aissue+assignee%3A%40me&sort=updated&per_page=6";
constexpr int kGhMax = 8;
struct GhItem {
  char title[96];
  char meta[48];  // "repo #12"
};
bool github_load(GhItem* out, int max, int* n, int64_t* fetched);  // false: missing or corrupt
bool github_save(const GhItem* items, int n, int64_t fetched);
// Parses a GitHub issue-search response into items; false when it is not one.
bool github_parse(const char* json, size_t n, GhItem* out, int max, int* count);

void reset();  // tests: forget the hooks

}  // namespace sys::quietwake
