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
    case Result::BadName: return "Account name is not valid";
    case Result::TooMany: return "Six accounts are saved: remove one first";
    case Result::TooBig: return "Account entry is over 384 bytes";
    case Result::BadValue: return "Account entry is not valid";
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

// ---- accounts ----

namespace {

// Points at the value of field `name` in a flat JSON object (spaces around the colon allowed), or null.
const char* field(const char* js, const char* name) {
  char pat[16];
  snprintf(pat, sizeof pat, "\"%s\"", name);
  const char* p = strstr(js, pat);
  if (!p) return nullptr;
  p += strlen(pat);
  while (*p == ' ') p++;
  if (*p != ':') return nullptr;
  p++;
  while (*p == ' ') p++;
  return p;
}

// Copies the string at p (just after the opening quote) un-escaped into out, cut to cap - 1. False when unterminated.
bool read_str(const char* p, char* out, size_t cap) {
  size_t n = 0;
  while (*p && *p != '"') {
    if (*p == '\\') {
      p++;
      if (!*p) return false;
    }
    if (n + 1 < cap) out[n++] = *p;
    p++;
  }
  out[n] = 0;
  return *p == '"';
}

bool str_field(const char* js, const char* name, char* out, size_t cap) {
  const char* p = field(js, name);
  if (!p || *p != '"') return false;
  return read_str(p + 1, out, cap);
}

// Number of strings in the "hosts" array and the first of them. False when the field is not an array of strings.
bool hosts_of(const char* js, int* count, char* first, size_t cap) {
  const char* p = field(js, "hosts");
  if (!p || *p != '[') return false;
  p++;
  int n = 0;
  first[0] = 0;
  for (;;) {
    while (*p == ' ' || *p == ',') p++;
    if (*p == ']') break;
    if (*p != '"') return false;
    char tmp[40];
    if (!read_str(p + 1, n == 0 ? first : tmp, n == 0 ? cap : sizeof tmp)) return false;
    n++;
    p++;
    while (*p && *p != '"') p += (*p == '\\' && p[1]) ? 2 : 1;
    if (*p != '"') return false;
    p++;
  }
  *count = n;
  return true;
}

bool acct_key(const char* k) { return !strncmp(k, "acct.", 5) && acct_name_ok(k); }

int acct_keys(char out[][16], int max) {
  char all[32][16];
  const int n = hal::kv::keys(kNs, all, 32);
  int m = 0;
  for (int i = 0; i < n && m < max; i++)
    if (acct_key(all[i])) memcpy(out[m++], all[i], 16);
  for (int i = 1; i < m; i++)  // insertion sort by name
    for (int j = i; j > 0 && strcmp(out[j], out[j - 1]) < 0; j--) {
      char t[16];
      memcpy(t, out[j], 16);
      memcpy(out[j], out[j - 1], 16);
      memcpy(out[j - 1], t, 16);
    }
  return m;
}

}  // namespace

bool acct_name_ok(const char* name) {
  if (!name) return false;
  const size_t n = strlen(name);
  if (n < 6 || n > kAcctNameMax || strncmp(name, "acct.", 5)) return false;
  for (size_t i = 5; i < n; i++) {
    const char c = name[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

int acct_count() {
  char k[kAcctMax + 8][16];
  return acct_keys(k, kAcctMax + 8);
}

bool acct_exists(const char* name) {
  if (!acct_name_ok(name)) return false;
  char v[kAcctValueMax + 1];
  return hal::kv::get(kNs, name, v, sizeof v);
}

Result acct_set(const char* name, const char* value_json) {
  if (!acct_name_ok(name)) return Result::BadName;
  if (!value_json) return Result::BadValue;
  const size_t n = strlen(value_json);
  if (n > kAcctValueMax) return Result::TooBig;
  if (n < 2 || value_json[0] != '{') return Result::BadValue;
  char tok[8];
  const char* t = field(value_json, "token");
  int hn = 0;
  char h1[4];
  if (!t || *t != '"' || t[1] == '"' || !str_field(value_json, "token", tok, sizeof tok)) return Result::BadValue;
  if (!hosts_of(value_json, &hn, h1, sizeof h1) || hn < 1) return Result::BadValue;
  if (!acct_exists(name) && acct_count() >= kAcctMax) return Result::TooMany;
  return hal::kv::set(kNs, name, value_json) ? Result::Ok : Result::NoSpace;
}

Result acct_put_bearer(const char* name, const char* label, const char* host, const char* token, int64_t added) {
  if (!acct_name_ok(name)) return Result::BadName;
  if (!label || !host || !host[0] || !token || !token[0]) return Result::BadValue;
  char val[kAcctValueMax + 1];
  size_t len = 0;
  auto lit = [&](const char* s) {
    const size_t k = strlen(s);
    if (len + k >= sizeof val) return false;
    memcpy(val + len, s, k);
    len += k;
    return true;
  };
  char num[24];
  snprintf(num, sizeof num, "%lld", (long long)added);
  const bool fit = lit("{\"label\":\"") && put_esc(val, sizeof val, len, label) && lit("\",\"hosts\":[\"") &&
                   put_esc(val, sizeof val, len, host) && lit("\"],\"header\":\"Authorization\",\"prefix\":\"Bearer \",\"token\":\"") &&
                   put_esc(val, sizeof val, len, token) && lit("\",\"added\":") && lit(num) && lit("}");
  if (!fit) return Result::TooBig;
  val[len] = 0;
  const Result r = acct_set(name, val);
  memset(val, 0, sizeof val);
  return r;
}

int acct_list(Account* out, int max) {
  char keys[kAcctMax + 8][16];
  const int n = acct_keys(keys, kAcctMax + 8);
  int m = 0;
  for (int i = 0; i < n && m < max; i++) {
    char val[kAcctValueMax + 16];
    if (!hal::kv::get(kNs, keys[i], val, sizeof val)) continue;
    Account a = {};
    memcpy(a.name, keys[i], 16);
    if (!str_field(val, "label", a.label, sizeof a.label)) a.label[0] = 0;
    if (!hosts_of(val, &a.hosts, a.host, sizeof a.host)) {
      a.hosts = 0;
      a.host[0] = 0;
    }
    const char* ad = field(val, "added");
    a.added = ad ? (int64_t)strtoll(ad, nullptr, 10) : 0;
    memset(val, 0, sizeof val);
    out[m++] = a;
  }
  return m;
}

bool acct_del(const char* name) {
  if (!acct_name_ok(name)) return false;
  return hal::kv::del(kNs, name);
}

}  // namespace secrets
}  // namespace sys
