// Device kv HAL. Phase 0 stub. Phase 2 wraps NVS with WiFi.persistent(false) and the shared 20 KB in mind.
#include "hal/kv.h"

namespace hal::kv {
bool get(const char*, const char*, char*, size_t) { return false; }
bool set(const char*, const char*, const char*) { return false; }
bool del(const char*, const char*) { return false; }
int keys(const char*, char[][16], int) { return 0; }
int free_entries() { return 0; }
}  // namespace hal::kv
