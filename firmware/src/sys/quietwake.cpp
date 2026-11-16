#include "sys/quietwake.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <string>

#include "budget.h"
#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/kv.h"
#include "hal/net.h"
#include "hal/power.h"
#include "hal/wake.h"
#include "net/feeds.h"
#include "net/jsonfilter.h"
#include "net/cities.h"
#include "net/openmeteo.h"
#include "sys/alarm.h"
#include "sys/fsutil.h"
#include "sys/perf.h"
#include "sys/powerlog.h"
#include "sys/radio.h"
#include "sys/safemode.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "sys/quotes.h"
#include "sys/timeutil.h"
#include "sys/watchdog.h"

namespace lua::api {
// lua/api.cpp (8B): "Name: prefix+token" for a listed https host. The token is copied into `hdr` only.
int account_header(const char* account, const char* url, char* hdr, size_t cap);
}

namespace sys::quietwake {
namespace {

constexpr const char* kNs = "sw";
constexpr size_t kGhBodyMax = budget::LOCK_GITHUB_BODY_MAX;  // search response (six issues are about 30 KB)
Hooks g_hooks = {nullptr, nullptr, nullptr, nullptr};

int64_t kv_i64(const char* key) {
  char v[24];
  if (!hal::kv::get(kNs, key, v, sizeof v)) return 0;
  return (int64_t)strtoll(v, nullptr, 10);
}
void kv_put_i64(const char* key, int64_t x) {
  char v[24];
  snprintf(v, sizeof v, "%lld", (long long)x);
  hal::kv::set(kNs, key, v);
}
bool cancelled() { return g_hooks.cancel && g_hooks.cancel(); }
int hour_of(int64_t utc) { return g_hooks.local_hour ? g_hooks.local_hour(utc) : -1; }

struct ModeDef {
  const char* key;
  const char* label;
};
const ModeDef kDefs[kModes] = {{"ship", "Ship art"},       {"clock", "Clock"},     {"smart", "Smart"},    {"timeweather", "Time & weather"}, {"thought", "Thought of the day"}, {"shloka", "Shloka of the day"}, {"todo", "Todo list"},
                               {"reminders", "Reminders"}, {"github", "GitHub issues"}, {"weather", "Weather"},
                               {"news", "News headlines"}, {"book", "Current book"}};

}  // namespace

const char* mode_key(Mode m) { return kDefs[(int)m < kModes ? (int)m : 0].key; }
const char* mode_label(Mode m) { return kDefs[(int)m < kModes ? (int)m : 0].label; }
Mode mode() {
  char v[16];
  if (!sys::settings::get_str("lock.mode", v, sizeof v)) return Mode::Ship;
  for (int i = 0; i < kModes; i++)
    if (!strcmp(v, kDefs[i].key)) return (Mode)i;
  return Mode::Ship;
}
void set_mode(Mode m) { sys::settings::set_str("lock.mode", mode_key(m)); }
Mode next_mode(Mode m) { return (Mode)(((int)m + 1) % kModes); }
bool is_live(Mode m) { return m == Mode::GitHub || m == Mode::Weather || m == Mode::News; }
bool is_clock_like(Mode m) { return m == Mode::Clock || m == Mode::Smart || m == Mode::TimeWeather; }
bool is_daily(Mode m) { return m == Mode::Thought || m == Mode::Shloka; }
bool is_timed(Mode m) { return is_live(m) || is_clock_like(m); }

int every_setting() {
  const int v = sys::settings::get_int("lock.every", kEveryDefault);
  return v == 0 || v == 1 || v == 5 || v == 10 || v == 15 || v == 30 || v == 60 ? v : kEveryDefault;  // per mode: interval_min
}
void set_every(int v) {
  sys::settings::set_int("lock.every", v);  // -1 (kEveryDefault) is stored as is; every_setting() maps it back
}
int next_every(int cur) {
  switch (cur) {
    case kEveryDefault: return 10;
    case 10: return 30;
    case 30: return 60;
    case 60: return 0;
    default: return kEveryDefault;
  }
}
int next_every(Mode m, int cur) {
  if (!is_clock_like(m)) return next_every(cur);
  if (m == Mode::TimeWeather) {  // default (1 min) -> 5 -> 15 -> on wake -> default; an explicit 1 steps on like the default
    switch (cur) {
      case kEveryDefault:
      case 1: return 5;
      case 5: return 15;
      case 15: return 0;
      default: return kEveryDefault;
    }
  }
  switch (cur) {
    case kEveryDefault:
    case 15: return 1;  // 15 is the default: an explicit 15 steps on like it
    case 1: return 5;
    case 5: return 0;
    default: return kEveryDefault;  // on wake (and a value the clock does not offer) -> default
  }
}
const char* every_label(int v) {
  switch (v) {
    case 1: return "1 min";
    case 5: return "5 min";
    case 15: return "15 min";
    case 10: return "10 min";
    case 30: return "30 min";
    case 60: return "60 min";
    case 0: return "On wake";
    default: return "Default";
  }
}
int interval_min(Mode m, int setting) {
  if (m == Mode::TimeWeather) return setting == 0 ? 0 : (setting == 5 || setting == 15) ? setting : kTimeWeatherDefaultMin;
  if (is_clock_like(m)) return setting == 0 ? 0 : (setting == 1 || setting == 5) ? setting : kClockDefaultMin;
  if (!is_live(m)) return 0;
  if (setting == 0 || setting == 10 || setting == 30 || setting == 60) return setting;  // 0 = on wake: no timed wake
  return m == Mode::Weather ? 60 : 30;  // default, and the clock-only values 1, 5, 15 (a leftover from the Clock page)
}
int interval_min(Mode m) { return interval_min(m, every_setting()); }
void every_text(Mode m, int setting, char* out, size_t cap) {
  if (is_clock_like(m)) {
    const int iv = interval_min(m, setting);
    const int def = m == Mode::TimeWeather ? kTimeWeatherDefaultMin : kClockDefaultMin;
    if (iv == 0) snprintf(out, cap, "On wake");
    else if (iv == def && setting != def) snprintf(out, cap, "Default, %d min", iv);
    else snprintf(out, cap, "%d min", iv);
    return;
  }
  const int iv = interval_min(m, setting);
  if (setting == 0) snprintf(out, cap, "On wake");
  else if (setting == iv) snprintf(out, cap, "%d min", iv);
  else snprintf(out, cap, "Default, %d min", iv ? iv : 30);
}
bool quiet_hours_enabled() { return sys::settings::has("lock.quiet") ? sys::settings::get_bool("lock.quiet") : true; }
void set_quiet_hours(bool on) { sys::settings::set_bool("lock.quiet", on); }
namespace {
int quiet_min(const char* key, int def) {
  const int v = sys::settings::get_int(key, def);
  return v >= 0 && v < 24 * 60 ? v : def;
}
}  // namespace
int quiet_from_min() { return quiet_min("lock.qfrom", kQuietFromDefault); }
int quiet_to_min() { return quiet_min("lock.qto", kQuietToDefault); }
bool in_quiet_window(int m, int from, int to) {
  if (m < 0 || m >= 24 * 60 || from == to) return false;
  return from < to ? (m >= from && m < to) : (m >= from || m < to);
}
bool in_quiet_window(int m) { return in_quiet_window(m, quiet_from_min(), quiet_to_min()); }
bool in_quiet_hours(int h) { return h >= 0 && in_quiet_window(h * 60); }

// ponytail: the shell hook only returns the hour, so the minute is found by walking back minute by minute until the local
// hour changes (at most 59 hook calls, whole-minute zone offsets); upgrade path: a hook that returns minutes.
int local_minute_of_day(int64_t utc) {
  const int h = hour_of(utc);
  if (h < 0) return -1;
  const int64_t base = utc - utc % 60;
  int m = 0;
  while (m < 59 && hour_of(base - (int64_t)(m + 1) * 60) == h) m++;
  return h * 60 + m;
}

// ---------------------------------------------------------------- the Clock page
namespace {
// The clock-like mode whose interval the Clock schedule follows: the configured one, or Clock when the mode is not clock-like.
Mode sched_mode() {
  const Mode m = mode();
  return is_clock_like(m) ? m : Mode::Clock;
}
}  // namespace
int clock_interval_at(int64_t at) {
  const int iv = interval_min(sched_mode());
  if (iv > 0 && iv < 15 && quiet_hours_enabled() && in_quiet_window(local_minute_of_day(at))) return 15;
  return iv;
}
bool clock_quiet_fallback(int64_t now) {
  const int iv = interval_min(sched_mode());
  return iv > 0 && iv < 15 && quiet_hours_enabled() && in_quiet_window(local_minute_of_day(now));
}
int64_t clock_next_due(int64_t now) {
  const int64_t floor_t = now + kClockMinDelayS;
  int iv = interval_min(sched_mode());
  if (iv <= 0) return 0;
  int64_t due = (floor_t + (int64_t)iv * 60 - 1) / ((int64_t)iv * 60) * ((int64_t)iv * 60);
  // The boundary may fall inside quiet hours although `now` does not (or the other way round): decide at the boundary.
  const int eff = clock_interval_at(due);
  if (eff != iv) due = (floor_t + (int64_t)eff * 60 - 1) / ((int64_t)eff * 60) * ((int64_t)eff * 60);
  return due;
}
int64_t clock_shown_time(int64_t now) {
  const int64_t next = kv_i64("lk_next");
  if (hal::wake::timer_wake() && next > now && next - now <= kClockEarlyMaxS) return next;
  return now;
}
namespace {
// Start of the local hour that contains `now` (UTC unix); the UTC hour when the zone is unknown.
int64_t local_hour_start(int64_t now) {
  const int m = local_minute_of_day(now);
  const int64_t base = now - now % 60;
  return m < 0 ? base - (base % 3600) : base - (int64_t)(m % 60) * 60;
}
}  // namespace
bool clock_clean_due(int64_t now) { return local_hour_start(now) != kv_i64("lk_cl"); }
void clock_mark_clean(int64_t now) { kv_put_i64("lk_cl", local_hour_start(now)); }

Pause clock_pause() {
  if (interval_min(sched_mode()) <= 0) return Pause::OnWake;
  if (!hal::clock::rtc_ok()) return Pause::None;
  if (sys::safemode::active()) return Pause::SafeMode;
  if (battery_blocks_wakes()) return Pause::LowBattery;
  return Pause::None;
}
const char* pause_text(Pause p) {
  switch (p) {
    case Pause::LowBattery: return "Clock paused: low battery";
    case Pause::OnWake: return "Updates on wake";
    case Pause::SafeMode: return "Clock paused: safe mode";
    default: return "";
  }
}

Skip skip_reason(const SkipIn& in) {
  if (in.batt_ok && in.pct < kMinBatteryPct && !in.charging) return Skip::LowBattery;
  if (in.safe_mode) return Skip::SafeMode;
  const int minute = in.local_min >= 0 ? in.local_min : in.local_hour >= 0 ? in.local_hour * 60 : -1;
  if (in.quiet_enabled && in_quiet_window(minute, in.quiet_from, in.quiet_to)) return Skip::QuietHours;
  if (!in.clock_ok) return Skip::NoClock;
  if (in.saved_wifi <= 0) return Skip::NoWifi;
  return Skip::None;
}
Skip skip_now(int64_t now) {
  SkipIn in;
  const hal::power::Batt b = hal::power::battery();
  in.batt_ok = b.ok;
  in.pct = b.pct;
  in.charging = b.charging;
  in.safe_mode = sys::safemode::active() || sys::safemode::radios_blocked();
  in.quiet_enabled = quiet_hours_enabled();
  in.local_hour = hour_of(now);
  in.local_min = local_minute_of_day(now);
  in.quiet_from = quiet_from_min();
  in.quiet_to = quiet_to_min();
  in.saved_wifi = sys::secrets::wifi_count();
  in.clock_ok = hal::clock::rtc_ok();
  return skip_reason(in);
}
namespace {
// True when the forecast of the CURRENT city (the one the lock screen shows) or the last try is at least kSmartWeatherEveryS
// old. A due wake fetches every city (fetch_weather), so the others are never older than the current one by much.
bool weather_part_due(int64_t now) {
  if (!hal::fs::mounted()) return false;  // the card is not mounted (a clock-only wake): the caches cannot be read, nothing is fetched
  net::openmeteo::Weather w;
  int64_t last = net::openmeteo::load_weather(w) ? w.fetched : 0;
  const int64_t tried = kv_i64("lk_tw");
  if (tried > last) last = tried;
  return last <= 0 || now - last >= kSmartWeatherEveryS - kSmartWeatherSlackS || last > now + 300;
}
}  // namespace
uint8_t timeweather_due(int64_t now) {
  if (now <= 0 || skip_now(now) != Skip::None) return 0;
  return weather_part_due(now) ? kSmartWeather : 0;
}
uint8_t smart_due(int64_t now) {
  if (now <= 0 || skip_now(now) != Skip::None) return 0;
  uint8_t due = 0;
  if (weather_part_due(now)) due |= kSmartWeather;
  net::feeds::Feed feeds[net::feeds::kMaxFeeds];  // ponytail: 10 feeds on the stack (about 4 KB), upgrade path: a count-only reader
  if (net::feeds::load_feeds(feeds, net::feeds::kMaxFeeds) > 0) {
    net::feeds::Headline h[1];
    int n = 0;
    int64_t last = 0;
    if (!net::feeds::load_news(h, 1, &n, &last)) last = 0;
    const int64_t tried = kv_i64("lk_tn");
    if (tried > last) last = tried;
    if (last <= 0 || now - last >= kSmartNewsEveryS || last > now + 300) due |= kSmartNews;
  }
  return due;
}
bool footer_offline_at_wake(Mode m, int64_t now) {
  if (!is_live(m)) return false;
  return last_offline() || skip_now(now) != Skip::None;
}
// ---------------------------------------------------------------- the Thought page
int local_date_key(int64_t utc) {
  if (utc <= 0) return 0;
  if (g_hooks.local_date) return g_hooks.local_date(utc);
  int64_t off_s = 0;
  const int lm = local_minute_of_day(utc);
  if (lm >= 0) {
    const int um = (int)(((utc / 60) % 1440 + 1440) % 1440);
    const int diff = (((lm - um + 600) % 1440) + 1440) % 1440 - 600;  // [-10:00, +14:00)
    off_s = (int64_t)diff * 60;
  }
  const timeutil::Civil c = timeutil::civil_from_unix(utc + off_s);
  return sys::quotes::date_key(c.year, c.month, c.day);
}
int64_t thought_next_due(int64_t now) {
  const int lm = local_minute_of_day(now);
  int64_t due;
  if (lm >= 0) due = now + (int64_t)(1440 - lm) * 60 - now % 60;
  else due = now - ((now % 86400) + 86400) % 86400 + 86400;  // no hook: UTC midnight
  due += kThoughtAfterMidnightS;
  // A daylight saving change makes the day 23 or 25 hours long: step until the local time at `due` is just after midnight.
  for (int i = 0; i < 3 && lm >= 0; i++) {
    const int l2 = local_minute_of_day(due);
    if (l2 < 0 || (l2 >= 1 && l2 <= 30)) break;
    if (l2 >= 1380) due += (int64_t)(1440 - l2 + 2) * 60;  // still before midnight
    else due -= (int64_t)(l2 - 2) * 60;                    // too long after it (l2 == 0 gets the 2 minutes)
  }
  return due;
}
Pause thought_pause() {
  if (!hal::clock::rtc_ok()) return Pause::None;
  if (sys::safemode::active()) return Pause::SafeMode;
  if (battery_blocks_wakes()) return Pause::LowBattery;
  return Pause::None;
}

const char* skip_text(Skip s) {
  switch (s) {
    case Skip::LowBattery: return "low battery";
    case Skip::SafeMode: return "safe mode";
    case Skip::QuietHours: return "quiet hours";
    case Skip::NoWifi: return "no saved Wi-Fi";
    case Skip::NoClock: return "no clock";
    default: return "";
  }
}

void set_hooks(const Hooks& h) { g_hooks = h; }
void reset() { g_hooks = Hooks{}; }

// ---------------------------------------------------------------- scheduling
bool pending(int64_t now) {
  if (!hal::wake::timer_wake() || !hal::clock::rtc_ok()) return false;
  const int64_t next = kv_i64("lk_next");
  if (next <= 0 || now < next - kSlackS) return false;
  sys::alarm::load();  // idempotent; an alarm due now or very soon is the normal UI's business
  sys::alarm::Kind k;
  sys::alarm::Alarm a;
  if (sys::alarm::next_due(now + kAlarmGuardS, &k, &a)) return false;
  return true;
}

int64_t next_wake() { return kv_i64("lk_next"); }
bool last_offline() {
  char v[4];
  return hal::kv::get(kNs, "lk_off", v, sizeof v) && v[0] == '1';
}
void set_last_offline(bool v) { hal::kv::set(kNs, "lk_off", v ? "1" : "0"); }

bool battery_blocks_wakes() {
  const hal::power::Batt b = hal::power::battery();
  return b.ok && b.pct < kMinBatteryPct && !b.charging;
}

bool arm_next(int64_t now) {
  const Mode m = mode();
  const int iv = interval_min(m);
  const bool th = is_daily(m);  // Thought and Shloka: one wake per day, after local midnight
  if ((iv <= 0 && !th) || !hal::clock::rtc_ok() || sys::safemode::active() || battery_blocks_wakes()) {
    hal::kv::del(kNs, "lk_next");
    return false;
  }
  const bool clk = is_clock_like(m);
  const int64_t span = (int64_t)iv * 60;
  const int64_t last = kv_i64("lk_try");
  int64_t due = th ? thought_next_due(now) : clk ? clock_next_due(now) : last > 0 ? last + span : now + kMinDelayS;
  if (!clk && !th) {
    if (due > now + span) due = now + span;  // the clock moved back
    if (quiet_hours_enabled() && g_hooks.local_hour) {
      // ponytail: walks forward in 15 minute steps until the quiet window is over (a window can last 23 h), upgrade path: compute the end directly.
      for (int i = 0; i < 100 && in_quiet_window(local_minute_of_day(due)); i++) due += 15 * 60;
    }
  }
  int64_t delay = due - now;
  if (delay < (clk ? kClockMinDelayS : kMinDelayS)) delay = clk ? kClockMinDelayS : kMinDelayS;
  // The slow RC oscillator drifts: wake up to 90 s early, the slack in pending() accepts that. The Clock page wakes at most
  // kClockEarlyMaxS early and shows the boundary time (clock_shown_time), so the minute on the panel is the right one.
  int64_t early = delay / 64;
  if (early > (clk ? kClockEarlyMaxS : 90)) early = clk ? kClockEarlyMaxS : 90;
  const int64_t armed = delay - early;
  kv_put_i64("lk_next", now + delay);
  sys::alarm::Kind k;
  sys::alarm::Alarm a;
  if (sys::alarm::next_future(now, &k, &a) && a.due - now <= delay) return true;  // the alarm's timer is sooner
  return hal::wake::arm_timer((uint32_t)(armed < 1 ? 1 : armed));
}

// ---------------------------------------------------------------- GitHub cache
namespace {
void sanitize(char* s) {
  for (; *s; s++)
    if ((unsigned char)*s < 0x20) *s = ' ';
}
// Value of a string field ("title":"...") in compact picked JSON; escapes decoded, \u becomes '?'.
bool jstr(const char* j, const char* key, char* out, size_t cap) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(j, pat);
  if (!p) return false;
  p += strlen(pat);
  while (*p == ' ') p++;
  if (*p != '"') return false;
  size_t n = 0;
  for (p++; *p && *p != '"'; p++) {
    char c = *p;
    if (c == '\\' && p[1]) {
      p++;
      c = *p;
      if (c == 'n' || c == 't' || c == 'r') c = ' ';
      else if (c == 'u') {
        c = '?';
        for (int i = 0; i < 4 && p[1]; i++) p++;
      }
    }
    if (n + 1 < cap) out[n++] = c;
  }
  out[n] = 0;
  return true;
}
bool jnum(const char* j, const char* key, long* out) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(j, pat);
  if (!p) return false;
  char* e;
  const long v = strtol(p + strlen(pat), &e, 10);
  if (e == p + strlen(pat)) return false;
  *out = v;
  return true;
}
struct GhCtx {
  GhItem* out;
  int max, n;
};
bool gh_row(void* ctx, const char* json, size_t) {
  GhCtx* c = static_cast<GhCtx*>(ctx);
  if (c->n >= c->max) return false;
  GhItem& it = c->out[c->n];
  memset(&it, 0, sizeof it);
  if (!jstr(json, "title", it.title, sizeof it.title) || !it.title[0]) return true;  // skip rows without a title
  char repo[96] = "";
  jstr(json, "repository_url", repo, sizeof repo);
  const char* r = strstr(repo, "/repos/");
  r = r ? r + 7 : "";
  long num = 0;
  const bool have_num = jnum(json, "number", &num);
  if (r[0] && have_num) snprintf(it.meta, sizeof it.meta, "%s #%ld", r, num);
  else if (have_num) snprintf(it.meta, sizeof it.meta, "#%ld", num);
  else snprintf(it.meta, sizeof it.meta, "%s", r);
  c->n++;
  return true;
}
}  // namespace

bool github_parse(const char* json, size_t n, GhItem* out, int max, int* count) {
  static const char* const kPaths[] = {"title", "number", "repository_url"};
  net::jsonfilter::Picks pk;
  for (const char* p : kPaths) pk.path[pk.n++] = p;
  GhCtx c{out, max, 0};
  size_t rows = 0;
  const net::jsonfilter::Result r = net::jsonfilter::rows(json, n, "items", &pk, gh_row, &c, &rows);
  if (r != net::jsonfilter::Result::Ok) return false;
  *count = c.n;
  return true;
}

bool github_save(const GhItem* items, int n, int64_t fetched) {
  std::string t = "SWLK1 " + std::to_string((long long)fetched) + "\n";
  for (int i = 0; i < n; i++) {
    GhItem it = items[i];
    sanitize(it.title);
    sanitize(it.meta);
    t += it.title;
    t += '\t';
    t += it.meta;
    t += '\n';
  }
  return sys::fsutil::write_atomic(kGithubCache, t.data(), t.size());
}

bool github_load(GhItem* out, int max, int* n, int64_t* fetched) {
  std::string t;
  *n = 0;
  if (!hal::fs::mounted() || !sys::fsutil::read_file(kGithubCache, t, 16 * 1024)) return false;
  if (t.compare(0, 6, "SWLK1 ") != 0) return false;
  size_t nl = t.find('\n');
  if (nl == std::string::npos) return false;
  *fetched = (int64_t)strtoll(t.c_str() + 6, nullptr, 10);
  size_t pos = nl + 1;
  while (pos < t.size() && *n < max) {
    size_t e = t.find('\n', pos);
    if (e == std::string::npos) e = t.size();
    const std::string line = t.substr(pos, e - pos);
    pos = e + 1;
    const size_t tab = line.find('\t');
    if (line.empty() || tab == std::string::npos) continue;
    GhItem& it = out[*n];
    memset(&it, 0, sizeof it);
    snprintf(it.title, sizeof it.title, "%s", line.substr(0, tab).c_str());
    snprintf(it.meta, sizeof it.meta, "%s", line.substr(tab + 1).c_str());
    (*n)++;
  }
  return true;
}

// ---------------------------------------------------------------- fetching
namespace {
struct Body {
  uint8_t* buf;
  size_t n;
  bool over;
};
bool body_sink(void* ctx, const uint8_t* p, size_t n) {
  Body* b = static_cast<Body*>(ctx);
  if (cancelled()) return false;
  if (b->n + n > kGhBodyMax) {
    b->over = true;
    return false;
  }
  memcpy(b->buf + b->n, p, n);
  b->n += n;
  return true;
}

bool fetch_github(int64_t now) {
  char hdr[512];
  if (lua::api::account_header("github", kGithubUrl, hdr, sizeof hdr) != 0) return false;  // not linked
  Body b{static_cast<uint8_t*>(hal::power::psram_alloc(kGhBodyMax + 1)), 0, false};
  bool ok = false;
  if (b.buf) {
    hal::net::Req rq = {};
    rq.method = "GET";
    rq.url = kGithubUrl;
    rq.hdr[0] = "Accept: application/vnd.github+json";
    rq.hdr[1] = "User-Agent: Shipwright";
    rq.hdr[2] = hdr;
    const int st = hal::net::http(rq, body_sink, &b, kGhBodyMax + 1);
    if (st == 200 && !b.over) {
      b.buf[b.n] = 0;
      GhItem items[kGhMax];
      int cnt = 0;
      if (github_parse(reinterpret_cast<const char*>(b.buf), b.n, items, kGhMax, &cnt)) ok = github_save(items, cnt, now);
    }
    hal::power::psram_free_block(b.buf);
  }
  memset(hdr, 0, sizeof hdr);  // the token must not outlive the request
  return ok;
}

// Every city, one forecast request each (plus its air-quality request, at most hourly). True when the CURRENT city (the one
// the lock screen shows) was fetched; the others are best effort, a dead one keeps its old cache and does not stop the rest.
// any_city (Time & weather, which rotates through the cities): true when at least one city was fetched.
bool fetch_weather(bool any_city = false) {
  net::openmeteo::CityList cl;
  net::openmeteo::load_cities(cl);
  net::openmeteo::persist(cl);  // so each forecast lands in its own city cache
  char u[8];
  sys::settings::get_str("weather.units", u, sizeof u);
  const int cur = net::openmeteo::current_index(cl);
  bool cur_ok = false, any_ok = false;
  for (int k = 0; k < cl.n; k++) {
    const int i = (cur + k) % cl.n;  // the current city first
    if (k > 0 && cancelled()) break;  // a key press ends the wake: stop after the current city
    sys::watchdog::feed();
    net::openmeteo::Weather w;
    const bool ok = net::openmeteo::refresh(cl.c[i], !strcmp(u, "us"), w) == net::openmeteo::Err::Ok;
    if (i == cur) cur_ok = ok;
    if (ok) any_ok = true;
  }
  return any_city ? any_ok : cur_ok;
}

bool fetch_news() {
  net::feeds::Feed feeds[net::feeds::kMaxFeeds];
  const int nf = net::feeds::load_feeds(feeds, net::feeds::kMaxFeeds);
  if (nf <= 0) return false;
  using net::feeds::Headline;
  void* m = hal::power::psram_alloc(sizeof(Headline) * net::feeds::kMaxHeadlines);
  if (!m) return false;
  Headline* tab = new (m) Headline[net::feeds::kMaxHeadlines];
  int cnt = 0;
  int64_t fetched = 0;
  const net::feeds::Err e = net::feeds::refresh(feeds, nf, tab, net::feeds::kMaxHeadlines, &cnt, &fetched);
  hal::power::psram_free_block(m);
  return e == net::feeds::Err::Ok;
}
}  // namespace

Result refresh(Mode m, int64_t now) {
  Result r;
  r.live = is_live(m);
  r.skip = skip_now(now);
  if (now > 0) kv_put_i64("lk_try", now);
  uint8_t smart = 0;
  if (m == Mode::Smart || m == Mode::TimeWeather) {
    smart = m == Mode::Smart ? smart_due(now) : timeweather_due(now);  // 0 on a clock-only wake: no radio, nothing but the redraw
    r.live = smart != 0;
    if (smart & kSmartWeather) kv_put_i64("lk_tw", now);  // a failed try waits a full period too
    if (smart & kSmartNews) kv_put_i64("lk_tn", now);
  }
  if (!r.live) return r;
  if (r.skip != Skip::None) {
    r.offline = true;
    set_last_offline(true);
    return r;
  }
  sys::watchdog::feed();
  sys::perf::Boost boost;
  bool ok = false, quote_ok = false;
  if (cancelled()) {
    r.cancelled = true;
    return r;
  }
  if (sys::radio::wifi_acquire() == sys::radio::Status::Ok) {
    // ponytail: the HAL join takes no channel or BSSID, so every wake scans first; upgrade path: remember the last
    // channel and BSSID in NVS and pass them through a join variant in hal/net.h.
    const bool up = hal::net::joined() || (g_hooks.autojoin && g_hooks.autojoin(8000));
    sys::watchdog::feed();
    if (up && !cancelled()) {
      switch (m) {
        case Mode::GitHub: ok = fetch_github(now); break;
        case Mode::Weather: ok = fetch_weather(); break;
        case Mode::News: ok = fetch_news(); break;
        case Mode::TimeWeather: ok = (smart & kSmartWeather) && fetch_weather(true); break;
        case Mode::Smart: {
          const bool w = (smart & kSmartWeather) && fetch_weather();
          sys::watchdog::feed();
          const bool n = (smart & kSmartNews) && !cancelled() && fetch_news();
          ok = w || n;
          break;
        }
        default: break;
      }
      // Thought of the day: the one online quote of the local day rides on this session (never a session of its own).
      if ((m == Mode::Smart || m == Mode::TimeWeather) && !cancelled()) {
        sys::watchdog::feed();
        quote_ok = sys::quotes::fetch_if_due(local_date_key(now)) == sys::quotes::Fetch::Ok;
      }
    }
    sys::radio::wifi_release();
  }
  if (cancelled()) r.cancelled = true;
  r.fetched = ok || quote_ok;  // a new quote changes the page like new weather does
  r.offline = !ok;
  if (!r.cancelled) set_last_offline(!ok);
  return r;
}

void record_wake(Mode m, const Result& r, int64_t now) {
  sys::powerlog::poll();
  if (!hal::fs::mounted()) return;
  char line[160];
  const hal::power::Batt b = hal::power::battery();
  snprintf(line, sizeof line, "{\"t\":%lld,\"wake\":\"lock\",\"mode\":\"%s\",\"ok\":%d,\"off\":%d,\"skip\":\"%s\",\"pct\":%u}",
           (long long)now, mode_key(m), r.fetched ? 1 : 0, r.offline ? 1 : 0, skip_text(r.skip), b.ok ? b.pct : 0);
  sys::fsutil::jsonl_append(sys::powerlog::kPath, line);
}

}  // namespace sys::quietwake
