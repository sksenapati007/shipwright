// Ship launcher support (plan 3.1, Phase 4 task 4F): header parsing, the /ships scan and built-in ship install.
// A ship's header is a run of `-- @key value` comment lines in the first budget::SHIP_HEADER_LINES lines:
//   @ship (required; the name is cut to budget::SHIP_NAME_MAX bytes on a UTF-8 boundary), @icon, @api, @version,
//   @accounts. A UTF-8 BOM and CRLF line ends are accepted. Unknown keys are ignored.
// Portable: hal/fs and sys/fsutil only.
#pragma once
#include <stddef.h>

#include "budget.h"

namespace lua::ship_meta {

struct Meta {
  char name[budget::SHIP_NAME_MAX + 1];
  char icon[24];
  char version[16];
  char accounts[48];
  int api;  // 0 when absent
};

// True when `@ship` was found with a non-empty name. Always fills `meta` (empty strings, api 0 for missing keys).
bool parse(const char* text, size_t n, Meta* meta);

constexpr size_t PATH_CAP = 121;  // sys::fsutil::PATH_MAX_LEN + NUL

struct Entry {
  char path[PATH_CAP];  // "/ships/snake.lua"
  Meta meta;            // name is the file name without ".lua" when the header has no @ship
  bool has_header;
};

// Lists /ships/*.lua (files only, no dot files, valid paths), sorted by display name (case-insensitive, then path),
// at most min(max, budget::LAUNCHER_MAX_SHIPS). Reads the first 1 KB of each file. Returns the count (0 when the
// directory is missing).
int scan(Entry* out, int max);

struct Builtin {
  const char* name;  // file name inside /ships, e.g. "snake.lua"
  const char* src;
  size_t len;
};
// Writes each built-in to /ships/<name> when that file is absent (an edited or replaced copy is never touched).
// Returns how many files were written.
int install_builtin(const Builtin* list, size_t n);

// Built-in ship art (N2's generated lua::kBuiltinArt: {name, data, len} rows, the name is a file in /ships/art).
// install_art_file writes /ships/art/<name> when that file is absent (an edited or replaced copy is never touched; art
// comes back on its own when only the file was deleted). True when written. install_builtin_art does it for a table of
// any row type with name / data / len members and returns how many files were written.
bool install_art_file(const char* name, const void* data, size_t len);
template <class Row>
int install_builtin_art(const Row* list, size_t n) {
  int wrote = 0;
  for (size_t i = 0; i < n; i++)
    if (list[i].name && install_art_file(list[i].name, list[i].data, list[i].len)) wrote++;
  return wrote;
}

}  // namespace lua::ship_meta
