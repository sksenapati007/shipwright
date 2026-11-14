#include "sys/secrets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/kv.h"

namespace sys {
namespace secrets {

namespace {

constexpr size_t kValCap = budget::NVS_ACCOUNT_BYTES;  // plan: secret values are 384 bytes or less

struct Slot {
  bool used;
  uint32_t seq;
  Wifi w;
};

void key_of(int slot, char* out) { snprintf(out, 16, "wifi.%d", slot); }

// Appends s as a JSON string body (quotes and backslashes escaped). False when out of room.
bool put_esc(char* out, size_t cap, size_t& len, const char* s) {
  for (; *s; s++) {
    const char c = *s;
    if (c == '"' || c == '\\') {
      if (len + 2 >= cap) return false;
      out[len++] = '\\';
    }
    if (len + 1 >= cap) return false;
    out[len++] = c;
  }
  return true;
}

// Reads the string field `name` from a flat JSON object into out (unescaped). False when absent or too long.
bool get_str(const char* js, const char* name, char* out, size_t cap) {
  char pat[16];
  snprintf(pat, sizeof pat, "\"%s\":\"", name);
  const char* p = strstr(js, pat);
  if (!p) return false;
  p += strlen(pat);
  size_t n = 0;
  while (*p && *p != '"') {
    if (*p == '\\') {
      p++;
      if (!*p) return false;
    }
    if (n + 1 >= cap) return false;
    out[n++] = *p++;
  }
  if (*p != '"') return false;
  out[n] = 0;
  return true;
}

uint32_t get_seq(const char* js) {
  const char* p = strstr(js, "\"n\":");
  return p ? (uint32_t)strtoul(p + 4, nullptr, 10) : 0;
}

void load(Slot* s) {
  for (int i = 0; i < kWifiMax; i++) {
    s[i].used = false;
    s[i].seq = 0;
    char key[16], val[kValCap];
    key_of(i, key);
    if (!hal::kv::get(kNs, key, val, sizeof val)) continue;
    if (!get_str(val, "ssid", s[i].w.ssid, sizeof s[i].w.ssid) || !ssid_ok(s[i].w.ssid)) continue;
    if (!get_str(val, "psk", s[i].w.psk, sizeof s[i].w.psk)) s[i].w.psk[0] = 0;
    s[i].seq = get_seq(val);
    s[i].used = true;
  }
}

bool older(const Slot& a, const Slot& b) { return a.seq < b.seq; }

}  // namespace

const char* message(Result r) {
  switch (r) {
    case Result::Ok: return "";
    case Result::NoSpace: return "Storage full";
    case Result::BadSsid: return "Network name is not valid";
    case Result::BadPsk: return "Password has unsupported characters";
  }
  return "";
}

bool ssid_ok(const char* s) {
  if (!s) return false;
  const size_t n = strlen(s);
  if (n == 0 || n > kSsidMax) return false;
  for (size_t i = 0; i < n; i++)
    if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] == 0x7F) return false;
  return true;
}

bool psk_ok(const char* s) {
  if (!s) return false;
  const size_t n = strlen(s);
  if (n == 0) return true;
  if (n < 8 || n > kPskMax) return false;
  for (size_t i = 0; i < n; i++)
    if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7E) return false;
  return true;
}

int wifi_count() {
  Slot s[kWifiMax];
  load(s);
  int n = 0;
  for (int i = 0; i < kWifiMax; i++) n += s[i].used;
  return n;
}

int wifi_list(Wifi* out, int max) {
  Slot s[kWifiMax];
  load(s);
  int idx[kWifiMax], n = 0;
  for (int i = 0; i < kWifiMax; i++)
    if (s[i].used) idx[n++] = i;
  for (int i = 1; i < n; i++)  // insertion sort, oldest first (stable by slot)
    for (int j = i; j > 0 && older(s[idx[j]], s[idx[j - 1]]); j--) {
      const int t = idx[j];
      idx[j] = idx[j - 1];
      idx[j - 1] = t;
    }
  if (n > max) n = max;
  for (int i = 0; i < n; i++) out[i] = s[idx[i]].w;
  return n;
}

bool wifi_find(const char* ssid, Wifi* out) {
  if (!ssid) return false;
  Slot s[kWifiMax];
  load(s);
  for (int i = 0; i < kWifiMax; i++)
    if (s[i].used && !strcmp(s[i].w.ssid, ssid)) {
      if (out) *out = s[i].w;
      return true;
    }
  return false;
}

Result wifi_save(const char* ssid, const char* psk) {
  if (!ssid_ok(ssid)) return Result::BadSsid;
  if (!psk_ok(psk)) return Result::BadPsk;
  Slot s[kWifiMax];
  load(s);
  int target = -1, free_slot = -1, oldest = -1;
  uint32_t top = 0;
  for (int i = 0; i < kWifiMax; i++) {
    if (!s[i].used) {
      if (free_slot < 0) free_slot = i;
      continue;
    }
    if (s[i].seq > top) top = s[i].seq;
    if (!strcmp(s[i].w.ssid, ssid)) target = i;
    if (oldest < 0 || older(s[i], s[oldest])) oldest = i;
  }
  if (target < 0) target = free_slot >= 0 ? free_slot : oldest;  // full: the oldest is overwritten in place
  char val[kValCap];
  size_t len = 0;
  auto lit = [&](const char* t) {
    const size_t n = strlen(t);
    if (len + n >= sizeof val) return false;
    memcpy(val + len, t, n);
    len += n;
    return true;
  };
  char num[16];
  snprintf(num, sizeof num, "%lu", (unsigned long)(top + 1));
  const bool fit = lit("{\"ssid\":\"") && put_esc(val, sizeof val, len, ssid) && lit("\",\"psk\":\"") &&
                   put_esc(val, sizeof val, len, psk) && lit("\",\"n\":") && lit(num) && lit("}");
  if (!fit) return Result::NoSpace;
  val[len] = 0;
  char key[16];
  key_of(target, key);
  return hal::kv::set(kNs, key, val) ? Result::Ok : Result::NoSpace;
}

bool wifi_forget(const char* ssid) {
  if (!ssid) return false;
  Slot s[kWifiMax];
  load(s);
  for (int i = 0; i < kWifiMax; i++)
    if (s[i].used && !strcmp(s[i].w.ssid, ssid)) {
      char key[16];
      key_of(i, key);
      return hal::kv::del(kNs, key);
    }
  return false;
}

int wifi_pick(const hal::net::Ap* aps, int n, Wifi* out) {
  Slot s[kWifiMax];
  load(s);
  int best = -1, best_slot = -1;
  for (int a = 0; a < n; a++)
    for (int i = 0; i < kWifiMax; i++)
      if (s[i].used && !strcmp(s[i].w.ssid, aps[a].ssid) && (best < 0 || aps[a].rssi > aps[best].rssi)) {
        best = a;
        best_slot = i;
      }
  if (best >= 0 && out) *out = s[best_slot].w;
  return best;
}

}  // namespace secrets
}  // namespace sys
