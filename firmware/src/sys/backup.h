// Settings backup and restore (user-approved addition, not in plan 5.x). A backup is a small JSON file:
//   {"schema":1,"kind":"shipwright-settings","created":"YYYYMMDD-HHMM","settings":{...},"nvs":{"sw_disp":{"e0_1":"1500"}}}
// It holds the non-secret /data/settings.json keys on the whitelist below plus the learned display timings of NVS
// namespace "sw_disp". It NEVER holds Wi-Fi networks or account tokens (NVS "sw_sec", `pages`): those keys are not on
// the whitelist, so a file that names them is rejected (unknown_key), not silently skipped. The same validation guards
// /data/backup/restore.json and /data/backup/patch.json that Harbor uploads; both sides test against
// docs/protocol/backup-vectors.json. Restoring MERGES: keys absent from the file are left alone.
// Folder: /data/backup (not /backup as first sketched): the sync path rule (fsutil::path_ok, plan 2.9) has no `backup`
// root, and /data is already one, so Harbor reaches these files with no change to the trust boundary.
// Portable: hal::fs / hal::kv / sys::settings only.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace sys {
namespace backup {

constexpr size_t kMaxBytes = 8192;
constexpr const char* kDir = "/data/backup";
constexpr const char* kRestorePath = "/data/backup/restore.json";
constexpr const char* kPatchPath = "/data/backup/patch.json";
constexpr int kListMax = 10;
constexpr size_t kNameCap = 40;

enum class Err : uint8_t { Ok, NotJson, TooLarge, BadSchema, UnknownKey, BadValue, Io };
const char* err_name(Err e);  // "ok" "not_json" "too_large" "bad_schema" "unknown_key" "bad_value" "io"

struct Item {
  std::string key, raw;  // raw = normalised JSON value text
};
struct NvsItem {
  std::string ns, key, val;
};
// One weather city (Phase 9.8): name, lat, lon and nothing else (the search text "q" of /data/cities.json is not kept).
struct City {
  std::string name;  // 1..kCityNameMax printable ASCII
  double lat = 0, lon = 0;
};
constexpr int kCityMax = 5;
constexpr size_t kCityNameMax = 48;
struct Parsed {
  std::vector<Item> settings;
  std::vector<NvsItem> nvs;
  std::vector<City> cities;  // "cities":[{"name","lat","lon"}] (1..5); only when has_cities
  bool has_cities = false;   // false: an old backup, the city list on the card stays as it is
};

// Checks the file bytes. Order: too_large (size), not_json (syntax of the whole document), then the first schema /
// key / value problem in document order. `out` (optional) receives the normalised content on success.
Err validate(const char* text, size_t n, Parsed* out);
// Settings keys then "nvs:<ns>.<key>" entries then "cities" (when present), comma separated (what the vectors file lists as `keys`).
std::string keys_line(const Parsed& p);

// The current whitelisted settings and display timings as backup JSON (always passes validate()).
std::string build(const char* created);
// Merges a validated file into settings (saved) and NVS; a city list is written to /data/cities.json (atomic) and
// weather.cur is clamped into the list that is then on the card. False when the settings file cannot be written.
bool apply(const Parsed& p);

// "YYYYMMDD-HHMM" of a local unix time (out >= 14 bytes).
void stamp(int64_t local_unix, char* out);
// Writes /data/backup/settings-<stamp>.json (name_out gets the file name). False: no card or write failed.
bool create(int64_t local_unix, char* name_out, size_t cap);
// Newest first (names sort by time), at most `max`; only files named settings-YYYYMMDD-HHMM.json. Returns the count.
int list(char names[][kNameCap], int max);
// Reads, validates and applies /data/backup/<name>.
Err restore(const char* name);

enum class Boot : uint8_t { None, Restored, Rejected };
// Boot hook, call after sys::settings::load(): applies /data/backup/restore.json, then patch.json, if present. A file is
// renamed to <restore|patch>-applied-<stamp>.json when applied and <restore|patch>-rejected-<stamp>.json when not, so it
// never runs twice. Returns Restored if any file was applied, else Rejected if any was refused, else None.
Boot boot_apply();
// "Settings restored" (or "Settings file rejected: <reason>") exactly once after boot_apply(); false afterwards.
bool take_notice(const char** line);

}  // namespace backup
}  // namespace sys
