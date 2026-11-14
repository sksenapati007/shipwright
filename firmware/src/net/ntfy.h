// Pages over ntfy (plan Phase 8 task 8C): the inbox store and the ntfy client. Portable: hal::net, hal::fs, hal::kv,
// hal::clock, hal::power and portable modules only. Also the API the Companion / Messages screen (8X) uses: list,
// read, answer (a choice or free text), nothing else is needed.
//
// Configuration: the secret "pages" (hal::kv namespace sw_sec, written by Harbor with SECRET_SET) is the JSON
// {"base":"https://ntfy.sh","topic":"<128-bit random>","key":"<256-bit key, base64url>"}; "base" is optional (default
// https://ntfy.sh). The key is the end-to-end encryption key: it is stored only in this secret, never listed (SECRET_LIST
// shows name, label, hosts), never logged, and no ship can reach it (ships see accounts, "acct.*", by name only).
//
// Wire format (v1 = the plaintext JSON below; v2 = the same JSON sealed in an envelope)
//   agent -> device   POST {base}/{topic}   body = plain text (becomes a page with one "OK" choice) or the JSON
//                     {"v":1,"title":"Deploy?","body":"...","choices":["yes","no"],"text":true}
//                     (at most 4 choices; "text":true means free-text replies are welcome; the ntfy Title header is
//                     the title when the JSON has none).
//   device -> agent   POST {base}/{topic}-r  body = {"v":1,"re":"<ntfy id of the page>","choice":"yes","i":0}
//                     or, for a free-text reply, {"v":1,"re":"<id>","text":"..."}.
//   poll              GET  {base}/{topic}/json?poll=1&since=<id of the last message seen, or "all">
// Encryption (v2, when the secret has a key): the message body is the envelope {"v":2,"n":<12-byte nonce, base64>,
// "c":<ciphertext + 16-byte tag, base64>} (AES-256-GCM, random nonce per message, additional data "shipwright-pages-v2:page"
// for agent -> device and "shipwright-pages-v2:reply" for device -> agent), whose plaintext is the v1 JSON above. With a key
// set the device sends encrypted replies and accepts ONLY encrypted pages (a plaintext page is dropped: otherwise whoever
// can post to the topic, e.g. the relay, could forge one). Without a key everything stays v1 plaintext, and v2 envelopes
// are dropped (no key to open them). Plaintext metadata that stays plaintext: the server, the topic, message ids, times,
// sizes and timing. Shared vectors: docs/protocol/pages-vectors.json (C++, TypeScript and Python all check them).
// Not covered: a relay can drop, delay or replay (re-post) a captured encrypted message.
//
// Storage: /data/pages/inbox.jsonl, rewritten atomically after every change. First line {"v":1,"since":"<id>"}, then
// one page per line, oldest first. At most kMaxPages (200) pages; the oldest is dropped when a new one arrives.
// RAM: the page table is one PSRAM block allocated by load() and freed by reset() (no static DRAM beyond a few ints).
// The CPU is boosted (sys::perf::Boost) while a poll response is parsed.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

#include "budget.h"
#include "net/aesgcm.h"

namespace net {
namespace ntfy {

constexpr int kMaxPages = budget::PAGES_MAX_ENTRIES;
constexpr int kMaxChoices = 4;
constexpr size_t kIdCap = 24;
constexpr size_t kTitleCap = 48;
constexpr size_t kBodyCap = 320;
constexpr size_t kChoiceCap = 24;
constexpr size_t kAnswerCap = 96;
constexpr size_t kMaxPoll = budget::PAGES_POLL_MAX;  // bytes of one poll response that are read; the rest comes with the next poll
constexpr const char* kPath = "/data/pages/inbox.jsonl";
constexpr const char* kSecretNs = "sw_sec";
constexpr const char* kSecretKey = "pages";
constexpr const char* kDefaultBase = "https://ntfy.sh";
constexpr const char* kAadPage = "shipwright-pages-v2:page";
constexpr const char* kAadReply = "shipwright-pages-v2:reply";

struct Page {
  char id[kIdCap] = "";
  int64_t time = 0;  // unix seconds the agent sent it (0 unknown)
  char title[kTitleCap] = "";
  char from[24] = "";    // who sent it (page JSON "from"), "" unknown
  char thread[24] = "";  // conversation key (page JSON "thread"), "" none
  char body[kBodyCap] = "";
  char choice[kMaxChoices][kChoiceCap] = {};
  uint8_t n_choices = 1;
  bool free_text = false;  // the agent welcomes a typed reply (page JSON "text":true)
  bool encrypted = false;  // arrived as a v2 envelope (end-to-end encrypted)
  bool read = false;
  bool answered = false;
  bool pending = false;    // the answer is stored but not yet delivered to the agent (offline)
  int8_t ans_i = -1;       // chosen index, -1 for free text
  char answer[kAnswerCap] = "";  // text of the choice, or the free text
};

enum class Err : uint8_t { Ok, NotConfigured, Offline, Http, Io, NoMemory, NotFound, Already, Bad };
const char* message(Err e);  // user-facing line ("" for Ok)

// ---- configuration ----
struct Config {
  char base[128] = "";
  char topic[72] = "";
  bool has_key = false;
  uint8_t key[aesgcm::kKeyBytes] = {};  // valid when has_key; callers wipe their copy when done
};
// false: the secret is missing or invalid (bad topic characters, base not http/https, a "key" that is not 32 bytes of base64)
bool config(Config& out);
bool configured();
// Checks the JSON value of a "pages" secret exactly as config() will read it (Harbor's SECRET_SET runs this).
bool secret_valid(const char* json, size_t n);
// A key string: 32 bytes as base64 (url-safe or standard, padding optional). False for anything else.
bool key_parse(const char* s, uint8_t key[aesgcm::kKeyBytes]);

// ---- encryption (pure; the shared vectors exercise these) ----
// {"v":2,"n":"..","c":".."} from a v1 JSON text; `aad` is kAadPage or kAadReply.
std::string seal_envelope(const uint8_t key[aesgcm::kKeyBytes], const uint8_t nonce[aesgcm::kNonceBytes], const char* aad,
                          const char* plain, size_t n);
// False when `env` is not a v2 envelope, is malformed, or fails authentication.
bool open_envelope(const uint8_t key[aesgcm::kKeyBytes], const char* aad, const char* env, size_t n, std::string& plain);
bool topic_ok(const char* topic);  // 1..64 of A-Z a-z 0-9 _ -

// ---- parsing (pure) ----
// One ntfy NDJSON line. True when it is an event "message" with a usable id; fills `out` (read=false, answered=false).
// A JSON body gives choices; plain text gives one "OK" choice.
// `key` (null = none): with a key only v2 envelopes that open are accepted; without one v2 envelopes are refused.
bool parse_line(const char* line, size_t n, Page& out, const uint8_t* key = nullptr);
// JSON-encodes the reply body for a page.
void reply_body(const char* id, int choice_i, const char* choice_or_text, char* out, size_t cap, const char* thread = nullptr);

// ---- the store ----
void reset();           // forget the memory copy and free the PSRAM block (tests, shell reset); the file stays
bool load();            // reads the file; a missing file is an empty inbox. False: no card, or no PSRAM
bool loaded();
bool ensure_loaded();
int count();                          // pages in the inbox
const Page* at(int i);                // 0 is the newest; null out of range
const Page* find(const char* id);
int unread();                         // pages not yet opened
int pending_count();                  // answers waiting to be delivered
bool mark_read(const char* id);
bool remove(const char* id);
bool clear();                         // empties the inbox (the "since" mark stays so old pages do not come back)
const char* since();                  // id of the last message seen ("" before the first poll)

// Adds the messages of an NDJSON body; returns how many were new (duplicates by id are skipped). Saves.
// Complete lines only: a trailing partial line is ignored. The "since" mark moves to the last message in the body.
int ingest(const char* data, size_t n);

// ---- answering ----
// Stores the answer (the page becomes answered and read) and, when the link is up, delivers it. choice_i >= 0 picks
// that choice; choice_i < 0 sends `text` (non-empty, 95 bytes or less) as a free-text reply. Ok: delivered.
// Offline: stored and queued (the page is answered; send_pending() delivers it later). Already: answered before.
Err reply(const char* id, int choice_i, const char* text = nullptr);

// ---- network (the caller holds the radio and has joined) ----
// POSTs queued answers (at most `max_n`, default all); *sent counts the deliveries. Stops at the first failure.
Err send_pending(int* sent = nullptr, int max_n = 1 << 30);
// GET the new messages since the last poll and ingest them; *added counts the new pages.
Err poll(int* added = nullptr, int* http_status = nullptr);
// Delivers queued answers, then polls.
Err sync(int* added = nullptr, int* sent = nullptr);

// ---- test hook ----
// Called with the URL and body of every reply POST (the host HAL does not record bodies). nullptr clears.
void set_reply_observer(void (*fn)(const char* url, const char* body));

}  // namespace ntfy
}  // namespace net
