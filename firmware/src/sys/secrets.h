// Secrets in the shared NVS namespace "sw_sec" (plan 3.2, R13), wifi part: up to 6 remembered networks as keys
// wifi.0 .. wifi.5, each {"ssid":"..","psk":"..","n":<seq>}. "n" orders them by age (a value written by Harbor
// without it counts as oldest); the oldest is evicted when a 7th is saved. Passwords are never logged or returned
// anywhere but wifi_find / wifi_list (callers must not print them). Portable: hal::kv only.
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

enum class Result : uint8_t { Ok, NoSpace, BadSsid, BadPsk };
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

}  // namespace secrets
}  // namespace sys
