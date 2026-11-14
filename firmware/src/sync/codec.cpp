#include "sync/codec.h"

#include <string.h>

namespace hsync {

bool decode(const uint8_t* p, size_t n, Frame* f) {
  if (!p || n < kHeaderBytes || !f) return false;
  f->op = p[0];
  f->flags = p[1];
  f->rid = (uint16_t)(p[2] | (p[3] << 8));
  f->payload = p + kHeaderBytes;
  f->len = n - kHeaderBytes;
  return true;
}

size_t encode(uint8_t op, uint8_t flags, uint16_t rid, const uint8_t* payload, size_t len, uint8_t* out, size_t cap) {
  if (!out || len > cap || cap - len < kHeaderBytes || (len && !payload)) return 0;
  out[0] = op;
  out[1] = flags;
  out[2] = (uint8_t)(rid & 0xFF);
  out[3] = (uint8_t)(rid >> 8);
  if (len) memcpy(out + kHeaderBytes, payload, len);
  return kHeaderBytes + len;
}

size_t max_payload(int mtu) {
  if (mtu > kMtuMax) mtu = kMtuMax;
  const int room = mtu - (int)kAttOverhead - (int)kHeaderBytes;
  return room > 0 ? (size_t)room : 0;
}

bool split(uint8_t op, uint8_t flags, uint16_t rid, const uint8_t* payload, size_t len, int mtu, Emit emit, void* ctx) {
  const size_t per = max_payload(mtu);
  if (per == 0 || !emit) return false;
  uint8_t buf[kMtuMax];
  flags &= (uint8_t)~kMore;
  size_t off = 0;
  do {
    const size_t n = len - off < per ? len - off : per;
    const bool last = off + n >= len;
    const size_t fl = encode(op, (uint8_t)(flags | (last ? 0 : kMore)), rid, payload + off, n, buf, sizeof buf);
    if (!fl || !emit(ctx, buf, fl)) return false;
    off += n;
  } while (off < len);
  return true;
}

void Reassembler::reset() {
  buf_.clear();
  open_ = dropping_ = false;
}

Reassembler::Result Reassembler::feed(const Frame& f) {
  if ((open_ || dropping_) && (f.op != op_ || f.rid != rid_)) reset();
  if (!open_ && !dropping_) {
    op_ = f.op;
    rid_ = f.rid;
    buf_.clear();
    open_ = true;
  }
  const bool more = (f.flags & kMore) != 0;
  if (dropping_) {
    if (!more) reset();
    return Result::Dropped;
  }
  if (buf_.size() + f.len > limit_) {
    buf_.clear();
    open_ = false;
    if (more) {
      dropping_ = true;  // swallow the rest of this message
    }
    return Result::TooLong;
  }
  if (f.len) buf_.append(reinterpret_cast<const char*>(f.payload), f.len);
  if (more) return Result::Partial;
  flags_ = (uint8_t)(f.flags & ~kMore);
  open_ = false;
  return Result::Complete;  // buffer stays valid until the next feed()
}

uint32_t crc32_update(uint32_t crc, const void* data, size_t n) {
  // Nibble table: 16 entries, two lookups per byte. ponytail: ~8 cycles/byte, upgrade path is a 1 KB byte table.
  static const uint32_t kTab[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
                                    0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
                                    0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
  const uint8_t* p = (const uint8_t*)data;
  uint32_t c = ~crc;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    c = (c >> 4) ^ kTab[c & 15];
    c = (c >> 4) ^ kTab[c & 15];
  }
  return ~c;
}

bool ack_due(uint32_t before, uint32_t after, uint32_t size) {
  if (after > before && after / kAckEvery != before / kAckEvery) return true;
  return after == size && after != before;
}

uint32_t window_avail(uint32_t window, uint32_t sent, uint32_t acked) {
  const uint32_t unacked = sent >= acked ? sent - acked : 0;
  return unacked >= window ? 0 : window - unacked;
}

const char* err_code(Err e) {
  switch (e) {
    case Err::BadPath: return "bad_path";
    case Err::NoSpace: return "no_space";
    case Err::TooLarge: return "too_large";
    case Err::Crc: return "crc";
    case Err::Busy: return "busy";
    case Err::NotFound: return "not_found";
    case Err::BadRequest: return "bad_request";
    case Err::Unsupported: return "unsupported";
  }
  return "bad_request";
}

}  // namespace hsync
