// Secrets in the shared NVS namespace "sw_sec" (plan 3.2, R13), wifi part: up to 6 remembered networks as keys
// wifi.0 .. wifi.5, each {"ssid":"..","psk":"..","n":<seq>}. "n" orders them by age (a value written by Harbor
// without it counts as oldest); the oldest is evicted when a 7th is saved. Passwords are never logged or returned
// anywhere but wifi_find / wifi_list (callers must not print them).
// Accounts (plan 3.2, Phase 8A): keys acct.<a-z0-9_>{1,10} (NVS keys are 15 characters at most), at most 6, each value a
// JSON object of 384 bytes or less: {"label":..,"hosts":[..],"header":..,"prefix":..,"token":..,"added":unix}. The token
// is stored here and nowhere else: acct_list() has no field that could carry it. Portable: hal::kv only.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "budget.h"
#include "hal/net.h"

namespace sys {
namespace secrets {

constexpr const char* kNs = "sw_sec";
constexpr int kWifiMax = budget::NVS_MAX_WIFI_NETWORKS;
constexpr size_t kSsidMax = 32;
constexpr size_t kPskMax = 63;

struct Wifi {
  char ssid[kSsidMax + 1];
  char psk[kPskMax + 1];  // empty = open network
};

enum class Result : uint8_t { Ok, NoSpace, BadSsid, BadPsk, BadName, TooMany, TooBig, BadValue };
const char* message(Result r);  // "" for Ok, else a user-facing line ("Storage full")

bool ssid_ok(const char* s);  // 1..32 bytes, no control characters
bool psk_ok(const char* s);   // empty (open) or 8..63 printable ASCII (0x20..0x7E)

int wifi_count();
// Remembered networks, oldest first. Returns the number written.
int wifi_list(Wifi* out, int max);
bool wifi_find(const char* ssid, Wifi* out);  // out may be null
// Saves or updates (the entry becomes the newest). A full table evicts the oldest. kv failure: NoSpace.
Result wifi_save(const char* ssid, const char* psk);
bool wifi_forget(const char* ssid);
// Index into aps of the strongest AP whose SSID is remembered (credentials into *out), or -1.
int wifi_pick(const hal::net::Ap* aps, int n, Wifi* out);

// ---- accounts ----
constexpr int kAcctMax = budget::NVS_MAX_ACCOUNTS;
constexpr size_t kAcctValueMax = budget::NVS_ACCOUNT_BYTES;
constexpr size_t kAcctNameMax = 15;  // "acct." + 10

// What a screen may know about an account. No token field on purpose.
struct Account {
  char name[kAcctNameMax + 1];  // "acct.github"
  char label[24];               // "GitHub" (cut to fit)
  char host[40];                // first allowed host ("" if none), cut to fit
  int hosts;                    // number of allowed hosts
  int64_t added;                // unix seconds, 0 = unknown
};

bool acct_name_ok(const char* name);  // "acct." then 1..10 of a-z 0-9 _
// Stores a complete value (JSON object). BadName; TooBig over 384 bytes; BadValue without a "token" string or a
// non-empty "hosts" array; TooMany when it would be a 7th account; NoSpace when the kv store is full.
Result acct_set(const char* name, const char* value_json);
// Builds {"label","hosts":[host],"header":"Authorization","prefix":"Bearer ","token","added"} and stores it.
Result acct_put_bearer(const char* name, const char* label, const char* host, const char* token, int64_t added);
int acct_count();
int acct_list(Account* out, int max);  // sorted by name; the token is never copied
bool acct_exists(const char* name);
bool acct_del(const char* name);

}  // namespace secrets
}  // namespace sys
