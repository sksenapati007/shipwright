#include "sys/alarm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/kv.h"
#include "hal/wake.h"
#include "sys/fsutil.h"

namespace sys::alarm {
namespace {
const Handler* g_handlers[kKinds] = {};
constexpr const char* kNs = "alarm";
const char* const kKeys[kKinds] = {"t", "r", "p"};

uint32_t slot_crc() { return fsutil::crc32(g_rtc_slot.e, sizeof g_rtc_slot.e); }
void seal() {
  g_rtc_slot.magic = kRtcMagic;
  g_rtc_slot.crc = slot_crc();
}
bool slot_ok() { return g_rtc_slot.magic == kRtcMagic && g_rtc_slot.crc == slot_crc(); }

void nvs_write(Kind k) {
  const Entry& e = g_rtc_slot.e[(int)k];
  if (!e.armed) {
    hal::kv::del(kNs, kKeys[(int)k]);
    return;
  }
  char buf[96];
  snprintf(buf, sizeof buf, "%lld,%lld,%u,%u,%s", (long long)e.alarm.due, (long long)e.alarm.at, (unsigned)e.alarm.arg,
           (unsigned)e.alarm.dur_s, e.alarm.text);
  hal::kv::set(kNs, kKeys[(int)k], buf);
}

bool nvs_read(Kind k, Entry* e) {
  char buf[96];
  if (!hal::kv::get(kNs, kKeys[(int)k], buf, sizeof buf)) return false;
  char* p = buf;
  char* end = nullptr;
  Alarm a;
  a.due = strtoll(p, &end, 10);
  if (end == p || *end != ',') return false;
  p = end + 1;
  a.at = strtoll(p, &end, 10);
  if (end == p || *end != ',') return false;
  p = end + 1;
  a.arg = (uint32_t)strtoul(p, &end, 10);
  if (end == p || *end != ',') return false;
  p = end + 1;
  a.dur_s = (uint32_t)strtoul(p, &end, 10);
  if (end == p || *end != ',') return false;
  snprintf(a.text, sizeof a.text, "%s", end + 1);
  e->armed = 1;
  e->alarm = a;
  return a.due > 0;
}
}  // namespace

void set_handler(Kind k, const Handler* h) { g_handlers[(int)k] = h; }
const Handler* handler(Kind k) { return g_handlers[(int)k]; }

const char* kind_name(Kind k) {
  switch (k) {
    case Kind::Timer: return "timer";
    case Kind::Reminder: return "reminder";
    default: return "pomodoro";
  }
}

void load() {
  if (slot_ok()) return;  // deep sleep or soft restart: the RTC slot is current
  memset(&g_rtc_slot, 0, sizeof g_rtc_slot);
  for (int i = 0; i < kKinds; i++) {
    Entry e = {};
    if (nvs_read((Kind)i, &e)) g_rtc_slot.e[i] = e;
  }
  seal();
}

void reset() { memset(&g_rtc_slot, 0, sizeof g_rtc_slot); }

bool get(Kind k, Alarm* out) {
  if (!slot_ok()) load();
  const Entry& e = g_rtc_slot.e[(int)k];
  if (!e.armed) return false;
  if (out) *out = e.alarm;
  return true;
}

void set(Kind k, const Alarm& a) {
  if (!slot_ok()) load();
  Entry& e = g_rtc_slot.e[(int)k];
  e.armed = 1;
  e.alarm = a;
  e.alarm.text[kTextCap - 1] = 0;
  seal();
  nvs_write(k);
}

void clear(Kind k) {
  if (!slot_ok()) load();
  g_rtc_slot.e[(int)k] = Entry{};
  seal();
  nvs_write(k);
}

static bool pick(int64_t now, bool future, Kind* k, Alarm* a) {
  if (!slot_ok()) load();
  int best = -1;
  for (int i = 0; i < kKinds; i++) {
    const Entry& e = g_rtc_slot.e[i];
    if (!e.armed) continue;
    if (future ? e.alarm.due <= now : e.alarm.due > now) continue;
    if (best < 0 || e.alarm.due < g_rtc_slot.e[best].alarm.due) best = i;
  }
  if (best < 0) return false;
  if (k) *k = (Kind)best;
  if (a) *a = g_rtc_slot.e[best].alarm;
  return true;
}
bool next_due(int64_t now, Kind* k, Alarm* a) { return pick(now, false, k, a); }
bool next_future(int64_t now, Kind* k, Alarm* a) { return pick(now, true, k, a); }

bool arm_for_sleep(int64_t now) {
  Alarm a;
  if (!next_future(now, nullptr, &a)) return false;
  const int64_t delta = a.due - now;
  int64_t margin = delta / 64;
  if (margin > 90) margin = 90;
  int64_t secs = delta - margin;
  if (secs < 1) secs = 1;
  if (secs > 0x7FFFFFFF) secs = 0x7FFFFFFF;
  return hal::wake::arm_timer((uint32_t)secs);
}

}  // namespace sys::alarm
