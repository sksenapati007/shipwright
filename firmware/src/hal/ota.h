// FROZEN in Phase 0 (plan 2.4).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::ota {
struct Bank {
  char label[8];
  uint32_t offset, size;
  bool running;
};
int banks(Bank out[2]);
bool read(const Bank&, uint32_t off, uint8_t* p, size_t n);
bool begin(const Bank& target);
bool write(const uint8_t* p, size_t n);
bool end();
bool otadata_read(uint8_t sectors[2][32]);
bool otadata_write(int sector, const uint8_t entry[32]);  // erase, write, read back, compare
bool mark_valid();
}  // namespace hal::ota
