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

enum class Mode : uint8_t { Ship, Clock, Smart, TimeWeather, Thought, Shloka, Todo, Reminders, GitHub, Weather, News, Book };
constexpr int kModes = 12;
const char* mode_key(Mode m);    // settings value: "ship", "clock", "smart", "timeweather", "thought", "shloka", "todo", "reminders", "github", "weather", "news", "book"
const char* mode_label(Mode m);  // "Ship art", "Clock", "Smart", "Time & weather", "Thought of the day", "Shloka of the day", "Todo list", "Reminders", "GitHub issues", "Weather", "News headlines", "Current book"
Mode mode();                     // lock.mode; absent or unknown = Ship
void set_mode(Mode m);           // memory only; the caller saves
Mode next_mode(Mode m);          // the Settings row cycles through the list
bool is_live(Mode m);            // GitHub, Weather, News (fetch over Wi-Fi in a quiet wake)
bool is_clock_like(Mode m);      // Clock, Smart or Time & weather: the page shows the time, so it follows the Clock schedule (minute boundaries)
bool is_daily(Mode m);           // Thought or Shloka: one quiet wake a day, after local midnight (thought_next_due), never a fetch by itself
bool is_timed(Mode m);           // is_live() or is_clock_like(): the page has a timed quiet wake and an "Update every" row

// ---- refresh interval ----
constexpr int kEveryDefault = -1;  // setting absent
constexpr int kTimeWeatherDefaultMin = 1;  // Time & weather default: the owner asked for a minute clock (1, 5, 15 min or on wake)
constexpr int kClockDefaultMin = 15;  // Clock default: 15 min keeps the battery estimate low (the 1 min choice stays available)
int every_setting();               // -1 (default), 0 (on wake), 1, 5, 10, 15, 30, 60 (which ones a mode honours: interval_min)
void set_every(int v);             // memory only
int next_every(int cur);           // live pages: default -> 10 -> 30 -> 60 -> on wake -> default
int next_every(Mode m, int cur);   // Clock, Smart: default (15 min) -> 1 -> 5 -> on wake -> default; Time & weather: default (1 min) -> 5 -> 15 -> on wake
                                   // -> default; other modes as above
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
//  - Panel refresh (Phase 9.5 C1): a boot after deep sleep has no differential baseline in RAM, but the glass still shows the page
//    drawn before sleep. The page is deterministic from a few saved inputs (apps/lockscreen.h, NVS key sw.lk_base), so a clock
//    quiet wake re-renders it, seeds the display with it (hal/display_seed.h) and draws the new minute as Fast (partial: no
//    black/white flash). A Clean refresh is made once per local hour (clock_clean_due / clock_mark_clean, wired in the shell)
//    and whenever the record is missing or invalid, after a normal boot, after any other lock mode or after the user woke the
//    device (those paths clear the record, and their own sleep-time draw is Clean).
//  - Paused (clock_pause): when arm_next() arms no timer for the Clock page (interval "On wake", safe mode, battery under
//    kMinBatteryPct and not charging) the page drawn at sleep says why ("Clock paused: low battery", "Updates on wake",
//    "Clock paused: safe mode") and labels the time as the one it went to sleep at, so a stale time is never read as current.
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
// Why the Clock page has no timed wake after this sleep (the same rules as arm_next()); None when a wake is armed or the clock
// is not set. Only meaningful in Clock mode.
enum class Pause : uint8_t { None, LowBattery, OnWake, SafeMode };
Pause clock_pause();
const char* pause_text(Pause p);  // "Clock paused: low battery", "Updates on wake", "Clock paused: safe mode"; "" for None

// ---- the Smart page (Phase 9.5 S1, user-approved extra) ----
// Settings > Lock screen > Smart: clock, weather with AQI, the two newest headlines and a notification badge on one page.
//  - The page is a Clock-like page: it uses the Clock schedule (same "Update every" choices: 15 min default, 1, 5, on wake;
//    same quiet-hours fallback to 15 min, same pause rules, same Fast partial refresh from the saved baseline), so a minute
//    update never needs Wi-Fi.
//  - Network parts follow their own rules: weather (and the AQI that rides with it) is due when the last try or the cached
//    forecast is at least kSmartWeatherEveryS old (the Weather page's hourly rule), news at least kSmartNewsEveryS old (the News
//    page's 30 min rule). Only a wake where smart_due() is not 0 starts Wi-Fi. All skip rules of the live pages apply to those
//    wakes (low battery, safe mode, quiet hours when enabled, no saved Wi-Fi, no clock): then the wake is clock-only.
//  - Notifications are NOT fetched in a quiet wake: Pages auto-check (pages::background_tick) runs only while the device is
//    awake, there is no quiet-wake poll path. The count is read from the stores on every draw (unread pages, which Messages
//    and the Companion chat rows share, plus reminders due and not dismissed), so it is as fresh as the last time the device
//    was awake or a reminder fell due.
constexpr int64_t kSmartWeatherEveryS = 3600;
// The fetch ends (w.fetched) a few seconds after the minute wake that started it, so the wake one hour later finds the data this
// much under an hour old. Due from this slack on: the period stays 60 min (less than one 1-min wake interval, so never 59).
constexpr int64_t kSmartWeatherSlackS = 45;
constexpr int64_t kSmartNewsEveryS = 1800;
constexpr uint8_t kSmartWeather = 1, kSmartNews = 2;  // bits of smart_due()
// Which network parts a Smart wake at `now` must refresh (0 = none: a clock-only wake). A part is due when it is configured
// (a place for weather, feeds for news), the skip rules allow a fetch and its data / last try is old enough.
uint8_t smart_due(int64_t now);

// ---- the Time & weather page (Phase 9.6 W1, user-approved extra) ----
// Settings > Lock screen > Time & weather: a large clock with weekday and date, then a large weather block (condition, temperature,
// high / low, rain and wind, sunrise / sunset, AQI with its category, today plus the next two days; the saved forecast has no
// hourly part). It is a Clock-like page: the Clock schedule, Fast partial minute updates from the saved baseline (Clean on the
// first wake, each local hour and when the record is missing or invalid), the same quiet-hours fallback to 15 min and the same
// paused texts. Differences from Smart: the default interval is 1 min (kTimeWeatherDefaultMin; choices 1, 5, 15, on wake) and
// weather (with its AQI) is the only network part. The TIME updates every interval with NO radio; the WEATHER is fetched on the
// one wake per hour where timeweather_due() is non-zero (the forecast or the last try is at least kSmartWeatherEveryS old). No
// Wi-Fi in quiet hours, low battery, safe mode, without a saved network or a clock.
// Phase 9.7 (cities and moon): the weather block shows ONE city at a time and moves to the next every 15 minutes, on the minute
// wake at the 15 minute boundary (index = (local minutes / 15) mod count, over the cities that have a saved forecast, so the page
// is still a pure function of the saved inputs; the record sw.lk_base holds the city shown and its "n/N" marker). A rotation wake
// reads the per-city caches and never starts Wi-Fi. The ONE due wake per hour fetches ALL cities (up to 5: one forecast request
// and one air-quality request each, one Wi-Fi session, the current city first); a failed city keeps its old cache and does not
// stop the others. The moon phase (sys/moon, from the date, no network) is drawn on this page and, in the label line, on Smart.
// Quiet-hours and paused footers append the age of the weather shown ("quiet hours . weather 8 hours ago").
// Battery estimate (the owner's explicit choice of 1 min): about the Clock page at 1 min (4.8 % per day with quiet hours 23:00
// to 07:00) plus one Wi-Fi wake per waking hour (16 per day). With 5 cities one wake makes 10 requests on one session, about
// 25 s instead of 10 s, so roughly 8 to 10 % per day in total. The 15 minute city rotation adds no radio time and only a
// partial refresh that the minute update would have made anyway. Measure on device.
uint8_t timeweather_due(int64_t now);  // kSmartWeather or 0

// ---- the Thought of the day page (Phase 9.8 Q1, user-approved extra) ----
// Settings > Lock screen > Thought of the day: a quote in large serif type, its author, the date and a pixel-art scene (apps/lockscreen,
// sys/quotes, gfx/thought_art). The page depends on the LOCAL DATE only, so it needs ONE timer wake per day: arm_next() arms a quiet
// wake kThoughtAfterMidnightS after the next local midnight (found with the local_hour hook, so a zone with daylight saving
// still lands after midnight; the early-wake slack of arm_next is at most 90 s, so the date on the glass is never yesterday's).
// No minute wakes, no "Update every" row (is_timed() is false), and NO radio: the wake never starts Wi-Fi (refresh() returns before
// the radio step for a mode that is not live). An online quote (sys/quotes) reaches this page only through a Wi-Fi session that is
// already up (an hourly weather wake of Smart / Time & weather, or the Wi-Fi session before the sleep-time draw).
//  - Paused: with no timer armed (battery under kMinBatteryPct and not charging, safe mode) the date on the glass would go stale,
//    so the page drawn at sleep says "paused" and shows the date it was drawn for in the footer (thought_pause()).
constexpr int kThoughtAfterMidnightS = 120;
// UTC time of the next Thought wake after `now`: local midnight + kThoughtAfterMidnightS (UTC midnight when the hour hook is not set).
int64_t thought_next_due(int64_t now);
// Why the Thought page has no timed wake after this sleep; None when one is armed or the clock is not set. Modes Thought and Shloka
// (Phase 9.9: the Shloka of the day page, sys/shloka + gfx/shloka_art, shares this schedule and these pause rules exactly; it never
// needs the network at all).
Pause thought_pause();
// Local date of a UTC time as yyyymmdd (the quote's date key); 0 when `utc` <= 0. Uses Hooks::local_date when set, else the offset
// worked out from the local_hour hook (exact for every zone from -10:00 to +13:45; UTC when no hook is set).
int local_date_key(int64_t utc);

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
  int (*local_date)(int64_t utc) = nullptr;  // optional: local date as yyyymmdd (exact in every zone); null = derive it from local_hour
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
