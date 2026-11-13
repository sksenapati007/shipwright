// Device OTA HAL. Phase 0 stub. This file is the ONLY place that may write flash (S2): when Phase 1 fills it in,
// every target is resolved through the partition API and its type and subtype are asserted before each write.
#include "hal/ota.h"

namespace hal::ota {
int banks(Bank[2]) { return 0; }
bool read(const Bank&, uint32_t, uint8_t*, size_t) { return false; }
bool begin(const Bank&) { return false; }
bool write(const uint8_t*, size_t) { return false; }
bool end() { return false; }
bool otadata_read(uint8_t[2][32]) { return false; }
bool otadata_write(int, const uint8_t[32]) { return false; }
bool mark_valid() { return false; }
}  // namespace hal::ota
