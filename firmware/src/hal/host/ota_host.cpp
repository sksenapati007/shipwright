// Host ota: <dir>/app0.bin and app1.bin (bank images) plus otadata.bin (two 4 KiB sectors, erased = 0xFF).
#include <string.h>

#include <string>

#include "hal/host/hooks.h"

namespace {
constexpr uint32_t kBankOffset[2] = {0x10000, 0x650000};
constexpr uint32_t kBankSize = 0x640000;
constexpr size_t kSector = 0x1000, kOtadata = 2 * kSector;

std::string g_dir;
int g_running = 0;
bool g_fail_readback = false, g_valid = false;
FILE* g_wr = nullptr;
uint32_t g_wr_pos = 0;

std::string bank_path(int i) { return g_dir + (i == 0 ? "/app0.bin" : "/app1.bin"); }
int bank_index(const hal::ota::Bank& b) {
  for (int i = 0; i < 2; i++)
    if (b.offset == kBankOffset[i]) return i;
  return -1;
}

bool load_otadata(uint8_t* buf) {
  memset(buf, 0xFF, kOtadata);
  FILE* f = fopen((g_dir + "/otadata.bin").c_str(), "rb");
  if (f) {
    size_t n = fread(buf, 1, kOtadata, f);
    (void)n;
    fclose(f);
  }
  return true;
}
bool store_otadata(const uint8_t* buf) {
  FILE* f = fopen((g_dir + "/otadata.bin").c_str(), "wb");
  if (!f) return false;
  bool ok = fwrite(buf, 1, kOtadata, f) == kOtadata;
  return fclose(f) == 0 && ok;
}
}  // namespace

namespace hal::host {
void ota_reset() {
  if (g_wr) fclose(g_wr);
  g_wr = nullptr;
  g_dir.clear();
  g_running = 0;
  g_fail_readback = g_valid = false;
}
void ota_set_dir(const char* dir) { g_dir = dir ? dir : ""; }
void ota_set_running(int bank) { g_running = bank ? 1 : 0; }
void ota_fail_next_otadata_readback(bool v) { g_fail_readback = v; }
bool ota_marked_valid() { return g_valid; }
}  // namespace hal::host

namespace hal::ota {
int banks(Bank out[2]) {
  for (int i = 0; i < 2; i++) {
    memset(&out[i], 0, sizeof out[i]);
    snprintf(out[i].label, sizeof out[i].label, "app%d", i);
    out[i].offset = kBankOffset[i];
    out[i].size = kBankSize;
    out[i].running = (i == g_running);
  }
  return 2;
}

bool read(const Bank& b, uint32_t off, uint8_t* p, size_t n) {
  int i = bank_index(b);
  if (i < 0 || g_dir.empty() || (uint64_t)off + n > b.size) return false;
  memset(p, 0xFF, n);  // beyond what was written reads as erased flash
  FILE* f = fopen(bank_path(i).c_str(), "rb");
  if (!f) return true;
  if (fseek(f, (long)off, SEEK_SET) == 0) {
    size_t got = fread(p, 1, n, f);
    (void)got;
  }
  fclose(f);
  return true;
}

bool begin(const Bank& target) {
  int i = bank_index(target);
  if (i < 0 || g_dir.empty() || g_wr) return false;
  g_wr = fopen(bank_path(i).c_str(), "wb");  // truncate: the bank is erased
  g_wr_pos = 0;
  return g_wr != nullptr;
}
bool write(const uint8_t* p, size_t n) {
  if (!g_wr || g_wr_pos + n > kBankSize) return false;
  if (fwrite(p, 1, n, g_wr) != n) return false;
  g_wr_pos += (uint32_t)n;
  return true;
}
bool end() {
  if (!g_wr) return false;
  bool ok = fclose(g_wr) == 0;
  g_wr = nullptr;
  return ok;
}

bool otadata_read(uint8_t sectors[2][32]) {
  if (g_dir.empty()) return false;
  uint8_t buf[kOtadata];
  load_otadata(buf);
  memcpy(sectors[0], buf, 32);
  memcpy(sectors[1], buf + kSector, 32);
  return true;
}

bool otadata_write(int sector, const uint8_t entry[32]) {
  if (g_dir.empty() || (sector != 0 && sector != 1) || !entry) return false;
  uint8_t buf[kOtadata];
  load_otadata(buf);
  uint8_t* s = buf + (size_t)sector * kSector;
  memset(s, 0xFF, kSector);                 // erase
  if (!store_otadata(buf)) return false;
  memcpy(s, entry, 32);                     // write
  if (!store_otadata(buf)) return false;
  if (g_fail_readback) {                    // injected: the stored bytes differ from what was written
    g_fail_readback = false;
    buf[(size_t)sector * kSector] ^= 0x01;
    store_otadata(buf);
  }
  uint8_t back[kOtadata];                   // read back, compare
  load_otadata(back);
  return memcmp(back + (size_t)sector * kSector, entry, 32) == 0;
}

bool mark_valid() {
  g_valid = true;
  return true;
}
}  // namespace hal::ota
