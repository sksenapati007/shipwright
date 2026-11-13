// Device fs HAL. Phase 0 stub: no card. Phase 1 wraps SDCardManager (SdFat over the SDMMC block device).
#include "hal/fs.h"

namespace hal::fs {
struct File {};
bool mount() { return false; }
bool mounted() { return false; }
void unmount() {}
File* open(const char*, const char*) { return nullptr; }
size_t read(File*, void*, size_t) { return 0; }
size_t write(File*, const void*, size_t) { return 0; }
bool seek(File*, uint32_t) { return false; }
uint32_t tell(File*) { return 0; }
uint32_t size(File*) { return 0; }
void close(File*) {}
bool exists(const char*) { return false; }
bool remove(const char*) { return false; }
bool rename(const char*, const char*) { return false; }
bool mkdirs(const char*) { return false; }
int list(const char*, bool (*)(void*, const Ent&), void*) { return -1; }
uint64_t free_bytes() { return 0; }
}  // namespace hal::fs
