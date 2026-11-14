// GitHub device-flow sign-in (plan 8A, R11): the on-device way to get a token without typing one. Talks only to
// github.com (the provider's own servers, no Shipwright server in between).
//  1. POST https://github.com/login/device/code      client_id + scope  -> device_code, user_code, verification_uri,
//     expires_in, interval
//  2. The screen shows the user code and a QR code of verification_uri; the user approves on a phone.
//  3. POST https://github.com/login/oauth/access_token every `interval` seconds -> authorization_pending (keep
//     waiting), slow_down (interval += 5 s), expired_token, access_denied, or access_token.
//  4. On success the token is stored as secret "acct.github" with host api.github.com (sys::secrets).
// The OAuth app's client ID comes from the build flag SHIPWRIGHT_GITHUB_CLIENT_ID; empty means the feature is off and
// the Connections screen says "Add a token in Harbor". Nothing here logs the device code or the token.
// Portable: hal::net, hal::clock and sys::secrets only. Memory: Flow is about 150 bytes and lives in the screen's block.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifndef SHIPWRIGHT_GITHUB_CLIENT_ID
#define SHIPWRIGHT_GITHUB_CLIENT_ID ""
#endif

namespace net {
namespace ghdevice {

constexpr const char* kCodeUrl = "https://github.com/login/device/code";
constexpr const char* kTokenUrl = "https://github.com/login/oauth/access_token";
constexpr const char* kScope = "read:user repo notifications";
constexpr const char* kAccountName = "acct.github";
constexpr const char* kHost = "api.github.com";
constexpr uint32_t kDefaultIntervalS = 5;
constexpr uint32_t kSlowDownAddS = 5;
constexpr uint32_t kMaxExpiresS = 1800;  // GitHub says 900; anything longer is clamped
constexpr size_t kMaxBody = 4096;

// Compiled-in client ID ("" = not configured).
const char* client_id();
// Tests: replaces the client ID until set_client_id_for_test(nullptr). The pointer must outlive its use.
void set_client_id_for_test(const char* id);

enum class Err : uint8_t { Ok, NoClientId, Offline, Http, BadResponse, Expired, Denied, NoSpace, Cancelled };
const char* message(Err e);  // user-facing line

struct Code {
  char device_code[48];
  char user_code[16];  // "WDJB-MJHT"
  char uri[64];        // "https://github.com/login/device"
  uint32_t expires_s;
  uint32_t interval_s;
};

enum class Poll : uint8_t { Pending, SlowDown, Expired, Denied, Success, Error };

// Pure parsers (tests, fixtures).
Err parse_code(const char* body, Code* out);
// token (cap bytes) is set on Success only. Error: a body that is neither an error nor a token.
Poll parse_poll(const char* body, char* token, size_t cap);

// Network steps. `http_status` (optional) gets the HTTP status or the negative HAL code.
Err request_code(const char* client, Code* out, int* http_status = nullptr);
Poll poll_once(const char* client, const char* device_code, char* token, size_t cap, int* http_status = nullptr);

// Stores the token as acct.github (label "GitHub", host api.github.com). NoSpace: kv full or the six account slots used.
Err store_token(const char* token);

// The whole flow with its timing, driven from the screen's tick().
class Flow {
 public:
  enum class State : uint8_t { Idle, Waiting, Done, Failed };

  Err start();            // request the code (blocking); Waiting on Ok
  // Polls when due (blocking for one request); cheap otherwise. Returns the state after the call.
  State step();
  void cancel();          // back to Idle, secrets wiped

  State state() const { return state_; }
  Err error() const { return err_; }
  const Code& code() const { return code_; }
  uint32_t interval_s() const { return code_.interval_s; }
  uint32_t seconds_left() const;  // until the code expires
  int polls() const { return polls_; }

 private:
  void wipe();
  Code code_ = {};
  State state_ = State::Idle;
  Err err_ = Err::Ok;
  uint32_t started_ms_ = 0, next_ms_ = 0;
  int polls_ = 0;
};

}  // namespace ghdevice
}  // namespace net
