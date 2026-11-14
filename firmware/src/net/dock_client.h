// Dock client (plan 3.3, Phase 5 task 5F): fetch + parse the catalogue, install items. Portable: hal::net, hal::fs,
// hal::power and portable modules only.
//
//  - The catalogue is 1 MiB or less (budget::DOCK_CATALOG_DOC) and is parsed whole, in place, in one PSRAM buffer:
//    every string is un-escaped over its own raw bytes, so the Items point into the buffer and nothing else is
//    allocated per item (two small PSRAM record arrays hold the Items and the assets).
//  - Installs are staged: every file goes to `<dest>.part` while its size and sha256 are checked, nothing is renamed
//    until all of them passed, and any failure removes every `.part`. A file already in place is replaced only
//    after verification. Ship files go to /ships, ship art to /ships/art, books to /books.
//  - The "installed" marker is /data/dock/installed.txt, one "<id> <version>" line per item.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "budget.h"

#ifndef SHIPWRIGHT_DOCK_URL
#define SHIPWRIGHT_DOCK_URL "https://sksenapati007.github.io/shipwright-harbor/dock/"  // build-flag default; settings key dock_url overrides (plan R16)
#endif

namespace net {
namespace dock {

constexpr size_t kMaxCatalogBytes = budget::DOCK_CATALOG_DOC;
constexpr int kMaxItems = 1000;       // ponytail: fixed record arrays (about 250 KB of PSRAM), raise with budget.h
constexpr int kMaxAssets = 2000;
constexpr int kMaxAssetsPerItem = 8;
constexpr uint32_t kMaxShipBytes = (uint32_t)budget::LUA_SOURCE_MAX;       // D001: a ship file
constexpr uint32_t kMaxAssetBytes = (uint32_t)budget::DOCK_ASSET_MAX;      // one .sbm
constexpr uint32_t kMaxBookBytes = 64u << 20;    // plan 3.3
constexpr int kApi = 1;               // highest ship api this firmware runs
constexpr const char* kCachePath = "/cache/dock/catalog.json";
constexpr const char* kMarkerPath = "/data/dock/installed.txt";

enum class Kind : uint8_t { Ship, Book, Art };

struct Asset {
  const char* path;
  uint32_t size;
  char sha[65];
};

struct Item {
  const char *id, *title, *summary, *author, *version, *tag /*first tag, or "other"*/, *path, *url;
  Kind kind;
  int api;
  uint32_t size;
  char sha[65];
  int asset_first, asset_count;
};

struct Firmware {
  bool present = false;
  const char *board = "", *version = "", *path = "", *notes = "";
  uint32_t size = 0;
  char sha[65] = {0};
};

struct Catalog {
  char* buf = nullptr;  // owned PSRAM buffer (the raw text, un-escaped in place)
  Item* items = nullptr;
  Asset* assets = nullptr;
  int n_items = 0, n_assets = 0;
  int skipped = 0;  // items left out because they failed validation
  const char *base = "", *updated = "";
  Firmware fw;
  char fallback_base[512] = {0};  // directory of the catalogue URL, used when "base" is missing or not http(s)

  Catalog() = default;
  Catalog(const Catalog&) = delete;
  Catalog& operator=(const Catalog&) = delete;
  ~Catalog() { release(); }
  void release();
  bool loaded() const { return items != nullptr; }
};

enum class Err : uint8_t { Ok, TooLarge, BadJson, BadFormat, TooMany, NoMemory, Offline, Http, NoCache };
const char* message(Err e);  // user-facing line

// PSRAM buffer of n + 1 bytes for parse_owned (nullptr on failure; nothing above kMaxCatalogBytes).
char* alloc_buffer(size_t n);
// Parses `buf` (n bytes, alloc_buffer memory) in place. The Catalog takes ownership of `buf` whatever the result.
Err parse_owned(Catalog& out, char* buf, size_t n);
// Copies json into a fresh buffer and parses that (tests, small inputs).
Err parse_copy(Catalog& out, const char* json, size_t n);

// Catalogue URL from settings key dock_url ("" = SHIPWRIGHT_DOCK_URL): a value ending in ".json" is used as is,
// anything else gets "catalog.json" appended after a "/".
void catalog_url(char* out, size_t cap);
// GET url into PSRAM, cache it as kCachePath after it parsed, parse. `http_status` (optional) gets the HTTP status
// or the negative HAL code. Requires Wi-Fi joined (the caller holds the radio).
Err fetch(const char* url, Catalog& out, int* http_status = nullptr);
// The cached copy from the last good fetch.
Err load_cached(Catalog& out);

// ---- item state ----
enum class State : uint8_t { New, Installed, Update };
bool main_dest(const Item& it, char* out, size_t cap);  // card path of the item's main file
bool installed_version(const char* id, char* out, size_t cap);
bool set_installed(const char* id, const char* version);
int version_cmp(const char* a, const char* b);  // dotted numeric compare: <0, 0, >0
State state_of(const Item& it);
const char* state_label(State s);  // "", "installed", "update"
bool needs_newer_os(const Item& it);  // api above kApi
// "812 B", "4 KB", "1.2 MB".
void size_label(uint32_t bytes, char* out, size_t cap);

// ---- install ----
enum class InstallErr : uint8_t {
  Ok, ApiTooNew, BadItem, NoSpace, Network, SizeMismatch, HashMismatch, Io
};
const char* message(InstallErr e);  // user-facing line
// (file number from 1, number of files, bytes received of this file, its size). Called a few times per file.
using Progress = void (*)(void* ctx, int file, int nfiles, uint32_t got, uint32_t size);
// `fallback_base` of the catalogue is used for relative paths when "base" is unusable.
InstallErr install(const Catalog& cat, const Item& it, Progress cb = nullptr, void* ctx = nullptr, int* http_status = nullptr);

}  // namespace dock
}  // namespace net
