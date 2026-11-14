// Call-sequence policy for the device OTA HAL, kept free of IDF headers so the host tests can drive it with a fake.
// ota_esp32.cpp is the only caller (S2). Two rules (audit F4):
//  - the image size is unknown to the HAL, so the bank is opened for sequential writes and each sector is erased just
//    before it is written, instead of one call erasing the whole 6.4 MB bank while the task watchdog is not fed;
//  - data goes to flash in sector-sized chunks and the task watchdog is fed before and after every chunk.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::ota_flow {
constexpr uint32_t kSequentialWrites = 0xfffffffe;  // the IDF constant of the same meaning, asserted in ota_esp32.cpp
constexpr size_t kChunk = 0x1000;                   // one flash sector

// Api needs: bool open(uint32_t image_size), bool write(const uint8_t*, size_t), void feed_wdt().
template <class Api>
bool open_bank(Api& a) {
  a.feed_wdt();
  return a.open(kSequentialWrites);
}

template <class Api>
bool write_chunked(Api& a, const uint8_t* p, size_t n) {
  while (n) {
    const size_t c = n < kChunk ? n : kChunk;
    a.feed_wdt();
    if (!a.write(p, c)) return false;
    p += c;
    n -= c;
  }
  a.feed_wdt();
  return true;
}
}  // namespace hal::ota_flow
