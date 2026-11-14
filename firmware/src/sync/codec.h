// Harbor sync framing (plan 3.2). Transport-agnostic: nothing here knows about BLE. One ATT value (or one stdio
// message in the simulator) is one frame: op:u8 | flags:u8 | rid:u16le | payload. Portable.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

namespace hsync {

enum Op : uint8_t {
  kHello = 0x01,
  kTime = 0x02,
  kList = 0x10,
  kPutBegin = 0x11,
  kPutData = 0x12,
  kPutEnd = 0x13,
  kPutAck = 0x14,
  kGet = 0x15,
  kGetData = 0x16,
  kGetEnd = 0x17,
  kDelete = 0x18,
  kSecretSet = 0x20,
  kSecretDel = 0x21,
  kSecretList = 0x22,
};

enum Flag : uint8_t { kMore = 1, kResp = 2, kErr = 4 };

constexpr size_t kHeaderBytes = 4;
constexpr size_t kAttOverhead = 3;       // a notification / write value is at most mtu - 3 bytes
constexpr size_t kMaxControl = 4096;     // a reassembled control message
constexpr uint32_t kAckEvery = 32768;    // PUT_ACK cadence (bytes)
constexpr uint32_t kWindow = 65536;      // max unacknowledged PUT bytes
constexpr int kMtuMin = 23;
constexpr int kMtuMax = 512;

struct Frame {
  uint8_t op = 0;
  uint8_t flags = 0;
  uint16_t rid = 0;
  const uint8_t* payload = nullptr;  // points into the buffer given to decode()
  size_t len = 0;
};

// False when n < 4. The payload is not copied.
bool decode(const uint8_t* p, size_t n, Frame* f);
// Writes the frame into out; returns its size, or 0 when it does not fit in cap.
size_t encode(uint8_t op, uint8_t flags, uint16_t rid, const uint8_t* payload, size_t len, uint8_t* out, size_t cap);

// Payload bytes one frame can carry at this MTU (0 when the MTU is too small for a header plus one byte).
size_t max_payload(int mtu);

using Emit = bool (*)(void* ctx, const uint8_t* frame, size_t n);
// Splits a message into frames of at most mtu-3 bytes. `flags` must not contain kMore: it is set on every frame but
// the last. An empty payload makes one frame. Stops and returns false when emit returns false or the MTU is unusable.
bool split(uint8_t op, uint8_t flags, uint16_t rid, const uint8_t* payload, size_t len, int mtu, Emit emit, void* ctx);

// Joins the frames of one control message (same op and rid, kMore on all but the last).
class Reassembler {
 public:
  enum class Result : uint8_t { Partial, Complete, TooLong, Dropped };
  // Complete: data()/size() hold the message, op()/rid()/flags() those of the last frame (kMore cleared).
  // TooLong: more than limit bytes; the rest of that message answers Dropped. A frame of a different message while
  // one is half-received discards the half and starts the new one.
  Result feed(const Frame& f);
  const uint8_t* data() const { return reinterpret_cast<const uint8_t*>(buf_.data()); }
  size_t size() const { return buf_.size(); }
  uint8_t op() const { return op_; }
  uint8_t rid_lo() const { return (uint8_t)rid_; }
  uint16_t rid() const { return rid_; }
  uint8_t flags() const { return flags_; }
  void reset();
  void set_limit(size_t n) { limit_ = n; }

 private:
  std::string buf_;
  size_t limit_ = kMaxControl;
  uint8_t op_ = 0, flags_ = 0;
  uint16_t rid_ = 0;
  bool open_ = false;
  bool dropping_ = false;
};

// CRC-32 (IEEE, as zlib / sys::fsutil::crc32). crc32_update(crc32_update(0, a), b) == crc32(a + b).
uint32_t crc32_update(uint32_t crc, const void* data, size_t n);

// PUT_ACK is due when the stream crossed a multiple of kAckEvery, or reached `size`.
bool ack_due(uint32_t before, uint32_t after, uint32_t size);
// Bytes Harbor may still send: window minus unacknowledged (sent - acked), never negative.
uint32_t window_avail(uint32_t window, uint32_t sent, uint32_t acked);

// Error codes carried in {"code":...}.
enum class Err : uint8_t { BadPath, NoSpace, TooLarge, Crc, Busy, NotFound, BadRequest, Unsupported };
const char* err_code(Err e);

}  // namespace hsync
