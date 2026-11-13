#include "sys/otadata.h"

#include <string.h>

#include "hal/ota.h"

namespace sys::otadata {

uint32_t crc(uint32_t seq) {
  uint32_t c = 0;  // ~0xFFFFFFFF: the ROM routine inverts on entry and exit
  for (int i = 0; i < 4; i++) {
    c ^= (seq >> (8 * i)) & 0xFF;
    for (int b = 0; b < 8; b++) c = (c >> 1) ^ ((c & 1) ? 0xEDB88320u : 0);
  }
  return ~c;
}

static void put32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static uint32_t get32(const uint8_t* p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

void make_entry(uint32_t seq, uint32_t state, uint8_t out[32]) {
  memset(out, 0xFF, 32);
  put32(out, seq);
  put32(out + 24, state);
  put32(out + 28, crc(seq));
}

Entry parse(const uint8_t e[32]) {
  Entry r;
  r.seq = get32(e);
  r.state = get32(e + 24);
  r.crc_ok = get32(e + 28) == crc(r.seq);
  r.live = r.crc_ok && r.state != Invalid && r.state != Aborted;
  return r;
}

Selection current(const uint8_t sectors[2][32]) {
  Selection s{false, 0, 0, 0, Undefined};
  for (int i = 0; i < 2; i++) {
    Entry e = parse(sectors[i]);
    if (!e.live) continue;
    if (!s.valid || e.seq > s.seq) {
      s.valid = true;
      s.sector = i;
      s.seq = e.seq;
      s.state = e.state;
      s.bank = bank_for_seq(e.seq);
    }
  }
  return s;
}

uint32_t next_seq(const Selection& cur, int bank) {
  uint32_t seq = cur.valid ? cur.seq + 1 : 1;
  while (bank_for_seq(seq) != (bank & 1)) seq++;
  return seq;
}

Result select_bank(int bank, uint32_t state) {
  uint8_t sectors[2][32];
  if (!hal::ota::otadata_read(sectors)) return Result::ReadFailed;
  Selection cur = current(sectors);
  int target = cur.valid ? 1 - cur.sector : 0;
  uint8_t entry[32];
  make_entry(next_seq(cur, bank), state, entry);
  return hal::ota::otadata_write(target, entry) ? Result::Ok : Result::WriteFailed;
}

}  // namespace sys::otadata
