#include "sys/powerlog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/kv.h"
#include "hal/power.h"
#include "sys/fsutil.h"
#include "sys/radio.h"

namespace sys::powerlog {
namespace {

struct Sample {
  int32_t t_s;  // seconds on the powerlog timeline (uptime plus deep sleep)
  uint8_t pct;
  bool charging;
};

Totals g_tot;   // since boot
Totals g_hour;  // open hour
bool g_init = false;
uint32_t g_last_ms = 0;
uint32_t g_pending_light = 0;
uint32_t g_next_sample_ms = 0;
Sample g_ring[kSamples];
int g_n = 0, g_head = 0;  // g_n valid samples, next write at g_head
uint8_t g_last_pct = 0;
bool g_last_chg = false;

uint32_t hour_total(const Totals& t) { return t.active_ms + t.light_ms + t.deep_ms; }

int32_t timeline_s() { return (int32_t)((g_tot.active_ms + g_tot.light_ms + g_tot.deep_ms) / 1000u); }

void push_sample(int32_t t_s, uint8_t pct, bool chg) {
  g_ring[g_head] = {t_s, pct, chg};
  g_head = (g_head + 1) % kSamples;
  if (g_n < kSamples) g_n++;
}
const Sample& nth_newest(int i) { return g_ring[(g_head - 1 - i + 2 * kSamples) % kSamples]; }

void add_deep(uint32_t ms) {
  g_tot.deep_ms += ms;
  g_hour.deep_ms += ms;
}

void restore_after_deep_sleep() {
  char buf[96];
  if (hal::kv::get("pw", "acc", buf, sizeof buf)) {
    unsigned a, l, d, r0, r1, r2, r3, w, b;
    if (sscanf(buf, "%u,%u,%u,%u,%u,%u,%u,%u,%u", &a, &l, &d, &r0, &r1, &r2, &r3, &w, &b) == 9) {
      g_hour = {a, l, d, {r0, r1, r2, r3}, w, b};
    }
    hal::kv::del("pw", "acc");
  }
  char at[24], pct[8];
  const bool have = hal::kv::get("pw", "ds_at", at, sizeof at);
  const bool have_pct = hal::kv::get("pw", "ds_pct", pct, sizeof pct);
  hal::kv::del("pw", "ds_at");
  hal::kv::del("pw", "ds_pct");
  if (!have || !hal::clock::rtc_ok()) return;
  const int64_t gap = hal::clock::now() - (int64_t)strtoll(at, nullptr, 10);
  if (gap <= 0 || gap > 30ll * 24 * 3600) return;  // clock reset or nonsense: do not count it
  add_deep((uint32_t)(gap * 1000));
  if (have_pct) push_sample(timeline_s() - (int32_t)gap, (uint8_t)atoi(pct), false);
}

void init_once() {
  if (g_init) return;
  g_init = true;
  g_last_ms = hal::clock::millis();
  g_next_sample_ms = g_last_ms;
  restore_after_deep_sleep();
}

void sample_battery() {
  const hal::power::Batt b = hal::power::battery();
  if (!b.ok) return;
  g_last_pct = b.pct;
  g_last_chg = b.charging;
  push_sample(timeline_s(), b.pct, b.charging);
}

uint32_t file_size(const char* path) {
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return 0;
  const uint32_t n = hal::fs::size(f);
  hal::fs::close(f);
  return n;
}

}  // namespace

bool light_sleep_allowed(bool usb_host, bool wifi_up, bool ble_up, bool charging) {
  return !usb_host && !wifi_up && !ble_up && !charging;
}

bool light_sleep_allowed_now() {
  return light_sleep_allowed(hal::power::usb_host(), radio::wifi_up(), radio::ble_up(),
                            hal::power::battery().charging);
}

void note_light_sleep(uint32_t ms) { g_pending_light += ms; }

void note_refresh(int tier) {
  if (tier < 0 || tier >= kTiers) return;
  g_tot.refresh[tier]++;
  g_hour.refresh[tier]++;
}

void flush_hour() {
  init_once();
  char line[200];
  const int64_t t = hal::clock::rtc_ok() ? hal::clock::now() : 0;
  snprintf(line, sizeof line,
           "{\"t\":%lld,\"act\":%lu,\"ls\":%lu,\"ds\":%lu,\"ref\":[%lu,%lu,%lu,%lu],\"wifi\":%lu,\"ble\":%lu,\"pct\":%u,"
           "\"chg\":%d}",
           (long long)t, (unsigned long)(g_hour.active_ms / 1000), (unsigned long)(g_hour.light_ms / 1000),
           (unsigned long)(g_hour.deep_ms / 1000), (unsigned long)g_hour.refresh[0], (unsigned long)g_hour.refresh[1],
           (unsigned long)g_hour.refresh[2], (unsigned long)g_hour.refresh[3], (unsigned long)(g_hour.wifi_ms / 1000),
           (unsigned long)(g_hour.ble_ms / 1000), g_last_pct, g_last_chg ? 1 : 0);
  // ponytail: a summary is dropped (the hour is still reset) when no card is mounted; upgrade path: keep it in kv.
  if (hal::fs::mounted()) {
    if (sys::fsutil::jsonl_append(kPath, line) && file_size(kPath) > kMaxBytes) sys::fsutil::jsonl_trim(kPath, kKeepLines);
  }
  g_hour = Totals();
}

void poll() {
  init_once();
  const uint32_t now = hal::clock::millis();
  const uint32_t dt = now - g_last_ms;
  g_last_ms = now;
  if (dt) {
    const uint32_t light = g_pending_light < dt ? g_pending_light : dt;
    g_pending_light -= light;
    const uint32_t active = dt - light;
    g_tot.active_ms += active;
    g_hour.active_ms += active;
    g_tot.light_ms += light;
    g_hour.light_ms += light;
    if (radio::wifi_up()) {
      g_tot.wifi_ms += dt;
      g_hour.wifi_ms += dt;
    }
    if (radio::ble_up()) {
      g_tot.ble_ms += dt;
      g_hour.ble_ms += dt;
    }
  }
  if ((int32_t)(now - g_next_sample_ms) >= 0) {
    g_next_sample_ms = now + kSampleMs;
    sample_battery();
  }
  if (hour_total(g_hour) >= kHourMs) flush_hour();
}

void before_deep_sleep() {
  init_once();
  poll();
  char buf[96];
  snprintf(buf, sizeof buf, "%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu", (unsigned long)g_hour.active_ms,
           (unsigned long)g_hour.light_ms, (unsigned long)g_hour.deep_ms, (unsigned long)g_hour.refresh[0],
           (unsigned long)g_hour.refresh[1], (unsigned long)g_hour.refresh[2], (unsigned long)g_hour.refresh[3],
           (unsigned long)g_hour.wifi_ms, (unsigned long)g_hour.ble_ms);
  hal::kv::set("pw", "acc", buf);
  if (!hal::clock::rtc_ok()) return;  // no wall clock: the sleep length cannot be measured
  snprintf(buf, sizeof buf, "%lld", (long long)hal::clock::now());
  hal::kv::set("pw", "ds_at", buf);
  snprintf(buf, sizeof buf, "%u", g_last_pct);
  if (g_n) hal::kv::set("pw", "ds_pct", buf);
}

const Totals& totals() { return g_tot; }
int sample_count() { return g_n; }

int drop_per_hour_x10() {
  if (g_n < 2) return -1;
  const Sample& newest = nth_newest(0);
  if (newest.charging) return -1;
  const Sample* oldest = &newest;
  for (int i = 1; i < g_n; i++) {
    const Sample& s = nth_newest(i);
    if (s.charging || s.pct < oldest->pct) break;  // a charge, or the gauge went up: stop the run here
    oldest = &s;
  }
  const int32_t span = newest.t_s - oldest->t_s;
  if (span < (int32_t)kMinSpanS) return -1;
  const int drop = (int)oldest->pct - (int)newest.pct;
  return (int)((int64_t)drop * 3600 * 10 / span);
}

void reset() {
  g_tot = Totals();
  g_hour = Totals();
  g_init = false;
  g_last_ms = g_pending_light = g_next_sample_ms = 0;
  g_n = g_head = 0;
  g_last_pct = 0;
  g_last_chg = false;
}

}  // namespace sys::powerlog
