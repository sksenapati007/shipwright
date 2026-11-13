// FROZEN in Phase 0 (plan 2.4).
// hal/kv.h      (NVS on device, JSON file on host); set() returns false when NVS is full
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::kv {
bool get(const char* ns, const char* key, char* out, size_t cap);
bool set(const char* ns, const char* key, const char* val);
bool del(const char* ns, const char* key);
int keys(const char* ns, char out[][16], int max);
int free_entries();
}  // namespace hal::kv
