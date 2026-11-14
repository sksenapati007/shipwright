// File operations behind the Files app (Phase 7.5 R6): recursive delete, move, rename, new folder, subtree tally.
// Every top-level path goes through sys::fsutil::path_ok; the card root and /data itself are never deleted, and the
// top-level folders (/books /ships /data /cache /update) are never renamed or moved. Long operations feed the
// watchdog. Portable: hal/fs only.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace sys::fileops {

enum class Err : uint8_t { Ok, BadPath, Protected, NotFound, Exists, BadName, Inside, TooDeep, Io };
const char* err_text(Err e);  // short, for a status line

constexpr int MAX_DEPTH = 12;  // directory nesting a recursive walk accepts

// "/data" or anything under it: the system files (Files shows a lock badge and asks twice before deleting).
bool is_system(const char* path);
// A file or folder name usable on the card: 1..255 bytes, no '/', control characters or FAT-reserved characters
// (\ : * ? " < > |), not "." or "..", no leading or trailing space and no trailing dot.
bool name_ok(const char* name);
// dir + "/" + name into out ("/" as dir gives "/name"). False when it does not fit or the name is not name_ok.
bool join(const char* dir, const char* name, char* out, size_t cap);

struct Tally {
  uint32_t files = 0;
  uint32_t dirs = 0;  // folders below the path (the path itself is not counted)
  uint64_t bytes = 0;
};
// Counts what a delete of `path` would remove. Ok for a plain file too (files = 1).
Err tally(const char* path, Tally& t);

// Called after each removed entry (count so far). May be null.
using Progress = void (*)(void* ctx, uint32_t removed);
// Deletes a file, or a folder with everything in it. Refuses "/" and "/data" (Protected). Stops at the first failure.
Err remove_path(const char* path, Progress cb = nullptr, void* ctx = nullptr);
// Moves a file or folder to the exact path `to`. `to` must not exist, its parent must, and it must not lie inside
// `from`. Refuses the top-level folders.
Err move_path(const char* from, const char* to);
// Renames within the same folder.
Err rename_path(const char* path, const char* new_name);
// Creates `name` inside `parent` (an existing folder, "/" not allowed: the card root only holds the fixed folders).
Err make_dir(const char* parent, const char* name);

}  // namespace sys::fileops
