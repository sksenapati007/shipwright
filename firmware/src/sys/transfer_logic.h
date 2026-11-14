// Wi-Fi transfer logic (plan 2.10, Phase 5C): everything the HTTP glue needs that is not HTTP. The PIN gate with a
// lockout, the path rules (every path goes through fsutil::path_ok, names with '/' or '..' are rejected), the
// listing JSON, streamed uploads (`<name>.part`, renamed when complete) and the embedded web page.
// Portable: only hal/fs.h and sys/fsutil.h. The HTTP server itself is sys/transfer_http.h (device glue).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

#include "hal/fs.h"

namespace sys {
namespace transfer {

constexpr int PIN_DIGITS = 4;
constexpr int MAX_FAILURES = 5;
constexpr int LIST_MAX = 400;  // entries in one listing reply

enum class Auth : uint8_t { Ok, BadPin, Locked };
enum class Up : uint8_t { Ok, BadName, BadDir, NoSpace, IoError, Busy };

// A file name (no directory part): not empty, no '/', '\\', ".." anywhere, no control characters, none of
// FAT's  : * ? " < > |, does not start with '.', does not end in ".part".
bool name_ok(const char* name);
// dir + name joined, validated by fsutil::path_ok; out must hold fsutil::PATH_MAX_LEN + 1.
bool join_path(const char* dir, const char* name, char* out, size_t cap);
// What the web page may touch: the first component is /books or /ships (read also /log.txt). Always path_ok first.
bool writable_path(const char* path);
bool readable_path(const char* path);
// Last component of a path ("" when none).
const char* base_name(const char* path);

// "0000".."9999" from any random value (out holds PIN_DIGITS + 1).
void format_pin(uint32_t random, char* out);

class Logic {
 public:
  // New session: new PIN, no failures, counters cleared, any half upload aborted.
  void begin(uint32_t random);
  const char* pin() const { return pin_; }

  // Called for every request that needs the PIN. A wrong PIN counts; MAX_FAILURES wrong PINs in a row lock the
  // session (even the right PIN is refused until begin()). Compared in constant time.
  Auth check(const char* pin_arg);
  bool locked() const { return locked_; }
  int failures() const { return fails_; }

  // Completed uploads plus completed downloads in this session.
  int files_sent() const { return sent_; }
  void count_file() { sent_++; }

  // {"dir":"/books","more":false,"entries":[{"n":"a.epub","s":123,"d":false},...]}; false on a bad dir. Entries that
  // could not be fetched or deleted by name (name_ok fails) and ".part" files are left out.
  bool list_json(const char* dir, std::string& out) const;

  // Streamed upload. begin() creates the directory, opens `<path>.part` (replacing a stale one) and needs `expected`
  // bytes of card space when it is known (0 = unknown). end() closes, removes any old file and renames. One at a time.
  Up upload_begin(const char* dir, const char* name, size_t expected);
  bool upload_write(const void* data, size_t n);  // false: write failed (the upload is aborted)
  Up upload_end();
  void upload_abort();                             // closes and removes the .part
  bool upload_active() const { return up_ != nullptr; }

  // Opens a readable file; *size gets its length. nullptr on a bad path or a missing file.
  hal::fs::File* download_open(const char* path, uint32_t* size) const;
  // Removes one regular file under /books or /ships. Directories are refused.
  bool remove_file(const char* path) const;

 private:
  char pin_[PIN_DIGITS + 1] = "0000";
  int fails_ = 0;
  bool locked_ = false;
  int sent_ = 0;
  hal::fs::File* up_ = nullptr;
  char up_path_[128] = {0};
  char up_part_[136] = {0};
};

// The one embedded page (plain HTML + JS, no external resources). It asks for the PIN, lists /books and /ships,
// uploads, downloads and deletes through /api/list, /api/get, /api/up, /api/del (see transfer_http_esp32.cpp).
const char* page_html();
size_t page_html_size();

}  // namespace transfer
}  // namespace sys
