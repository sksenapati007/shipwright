// Harbor sync server (plan 3.2): the device side of the file/secret/time protocol, with the trust boundary. It knows
// nothing about BLE: frames arrive through on_rx() and leave through the `send` callback (a notification on the
// device, a stdio message in drydock, an in-memory queue in tests). Portable: hal::fs, hal::kv, hal::clock only.
//  - One connection at a time: begin() when the link comes up, end() when it drops. A PUT cut by end() keeps its
//    `.part` file so the next PUT_BEGIN resumes from it.
//  - GET streams from pump(); a send() that returns false (radio backpressure) just pauses the stream, the next
//    pump() call retries the same frame. on_rx() pumps once itself.
//  - Whole transfers run under a sys::perf::Boost (CRC and card I/O at the boost clock).
//  - Radios are off in safe mode / very low battery: begin() refuses and blocked_reason() says why.
// The screen (apps/harbor, task 6B) owns the passkey, the status chrome and the BLE radio hold; light sleep is already
// refused while radio::ble_up() (sys/powerlog), so nothing here touches sleep.
#pragma once
#include <memory>
#include <stddef.h>
#include <stdint.h>
#include <string>

#include "budget.h"
#include "hal/fs.h"
#include "sync/codec.h"
#include "sys/fsutil.h"

namespace sys::perf {
class Boost;
}

namespace hsync {

constexpr uint32_t kFreeMargin = (uint32_t)budget::SYNC_FREE_MARGIN;  // card space that must stay free after a PUT
constexpr uint32_t kLuaMax = (uint32_t)budget::LUA_SOURCE_MAX;               // .lua uploads
constexpr size_t kSecretMax = budget::NVS_ACCOUNT_BYTES;

// "" ... nullptr when sync may run; otherwise the user-facing line ("Safe mode: ships and radios off").
const char* blocked_reason();

// Trust boundary helpers (unit-tested). A sync path is fsutil::path_ok AND under /books /ships /data /cache /update
// with at least one component below that directory (so not /log.txt, not a bare "/books").
bool path_ok(const char* path);
// acct.<a-z0-9_>{1,10}, wifi.<0-5>, pages. ponytail: the plan says {1,12} but NVS keys are 15 characters at most
// ("acct." + 12 = 17), so 10 is the real ceiling; upgrade path is a hash-named key with the label inside the value.
bool secret_name_ok(const char* name);

using Send = bool (*)(void* ctx, const uint8_t* frame, size_t n);

struct Config {
  Send send = nullptr;
  void* ctx = nullptr;
  int mtu = 23;               // the negotiated ATT MTU; frames never exceed mtu - 3 bytes
  const char* name = "";      // Shipwright-XXXX
  const char* id = "";        // MAC string
  uint64_t (*free_bytes)() = nullptr;  // card free space; nullptr = hal::fs::free_bytes (a seam for tests)
};

enum class Start : uint8_t { Ok, Blocked, BadConfig };

class Server {
 public:
  Server();
  ~Server();
  // New connection. Blocked (safe mode / very low battery): nothing starts, see blocked_reason().
  Start begin(const Config& cfg);
  void set_mtu(int mtu);
  // Link dropped (or screen left): closes any open file (a half PUT stays as `.part`), forgets the session.
  void end();
  bool active() const { return active_; }
  bool put_active() const { return put_open_; }
  bool get_active() const { return get_open_; }
  uint32_t put_received() const { return put_off_; }
  uint32_t bytes_in() const { return bytes_in_; }    // PUT payload bytes accepted since begin()
  uint32_t bytes_out() const { return bytes_out_; }  // GET payload bytes sent since begin()
  // Progress for the screen: current/total of the running PUT or GET (0/0 when idle), and its file name.
  uint32_t progress_done() const;
  uint32_t progress_total() const;
  const char* progress_name() const { return xfer_name_; }

  void on_rx(const uint8_t* p, size_t n);
  // Continues a paused GET. Returns true while more GET frames remain.
  bool pump();
  // Send callback adapter used by the codec helpers (ctx is a Server*).
  bool emit_frame(const uint8_t* frame, size_t n) { return emit(frame, n); }
  static bool emit_cb(void* ctx, const uint8_t* frame, size_t n);

 private:
  void handle(uint8_t op, uint8_t flags, uint16_t rid, const uint8_t* p, size_t n);
  void respond(uint8_t op, uint16_t rid, const std::string& json);
  void respond_raw(uint8_t op, uint8_t flags, uint16_t rid, const uint8_t* p, size_t n);
  void fail(uint8_t op, uint16_t rid, Err e, const char* msg);
  bool emit(const uint8_t* frame, size_t n);

  void do_hello(uint16_t rid, const char* js, size_t n);
  void do_time(uint16_t rid, const char* js, size_t n);
  void do_list(uint16_t rid, const char* js, size_t n);
  void do_put_begin(uint16_t rid, const char* js, size_t n);
  void do_put_data(uint16_t rid, const uint8_t* p, size_t n);
  void do_put_end(uint16_t rid);
  void do_get(uint16_t rid, const char* js, size_t n);
  void do_delete(uint16_t rid, const char* js, size_t n);
  void do_secret_set(uint16_t rid, const char* js, size_t n);
  void do_secret_del(uint16_t rid, const char* js, size_t n);
  void do_secret_list(uint16_t rid);

  void close_put(bool remove_part);
  void close_get();
  void start_boost();
  void stop_boost();
  bool send_pending();
  uint64_t free_now() const;

  Config cfg_;
  bool active_ = false;
  Reassembler rx_;
  std::unique_ptr<sys::perf::Boost> boost_;

  // PUT
  hal::fs::File* put_ = nullptr;
  bool put_open_ = false;
  uint16_t put_rid_ = 0;
  uint32_t put_size_ = 0, put_off_ = 0, put_crc_want_ = 0, put_crc_ = 0;
  char put_path_[sys::fsutil::PATH_MAX_LEN + 1] = {0};
  char put_part_[sys::fsutil::PATH_MAX_LEN + 16] = {0};
  uint32_t bytes_in_ = 0, bytes_out_ = 0;

  // GET
  hal::fs::File* get_ = nullptr;
  bool get_open_ = false;
  uint16_t get_rid_ = 0;
  uint32_t get_size_ = 0, get_off_ = 0, get_crc_ = 0;
  bool get_end_pending_ = false;
  uint8_t pend_[kMtuMax];
  size_t pend_len_ = 0;

  char xfer_name_[40] = {0};
};

}  // namespace hsync
