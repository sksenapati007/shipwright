// otadata entries (plan 2.8): seq u32le | 20 x 0xFF | state u32le | crc u32le, crc = crc32_le(0xFFFFFFFF, seq bytes).
// Pure logic plus one writer that goes through hal::ota::otadata_write (erase, write, read back, compare).
// Bank index = (seq - 1) % 2. Slot-selection logic follows CrossPoint's OtaBootSwitch (see NOTICE).
#pragma once
#include <stdint.h>

namespace sys::otadata {

enum State : uint32_t { New = 0, PendingVerify = 1, Valid = 2, Invalid = 3, Aborted = 4, Undefined = 0xFFFFFFFFu };

uint32_t crc(uint32_t seq);  // same value as esp_rom_crc32_le(UINT32_MAX, &seq, 4)
void make_entry(uint32_t seq, uint32_t state, uint8_t out[32]);

struct Entry {
  uint32_t seq, state;
  bool crc_ok;
  bool live;  // CRC matches and state is not Invalid or Aborted
};
Entry parse(const uint8_t e[32]);

inline int bank_for_seq(uint32_t seq) { return (int)((seq - 1u) & 1u); }

struct Selection {
  bool valid;      // some live entry exists
  int sector;      // sector holding the highest live seq
  int bank;        // bank that entry selects
  uint32_t seq, state;
};
Selection current(const uint8_t sectors[2][32]);

// Smallest seq above the live maximum that selects `bank` (seq 1 or 2 when nothing is live).
uint32_t next_seq(const Selection& cur, int bank);

enum class Result { Ok, ReadFailed, WriteFailed };
// Selects `bank` with `state`: the new entry goes into the sector that does not hold the current maximum.
// WriteFailed (readback mismatch included) leaves the other sector, i.e. the previous live entry, intact.
Result select_bank(int bank, uint32_t state);

}  // namespace sys::otadata
