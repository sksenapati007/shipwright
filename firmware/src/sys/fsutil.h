// Storage helpers over hal::fs (plan 2.9): the single path validator, atomic writes with .tmp fallback,
// jsonl append/trim, book ids. Portable: no Arduino/IDF includes.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

namespace sys::fsutil {

constexpr size_t PATH_MAX_LEN = 120;

// The ONE validator for card paths coming from outside (sync, transfer, Dock, ships). Accepts only absolute
// paths of at most 120 bytes with no control characters, no backslash, no empty/"."/".." components, whose
// first component is one of: books ships data cache update, or exactly /log.txt.
bool path_ok(const char* path);

// Writes `<path>.tmp`, removes the old file, renames the temp into place. Creates parent directories.
// Returns false on any failure (a failed write leaves the old file or the .tmp, both readable by read_file).
bool write_atomic(const char* path, const void* data, size_t n);

// Reads a whole file; if `path` is missing, falls back to `<path>.tmp`. Fails when larger than max_bytes.
bool read_file(const char* path, std::string& out, size_t max_bytes = 1u << 20);

// Appends `line` plus '\n' (a '\n' already at the end is not doubled).
bool jsonl_append(const char* path, const char* line);
// Keeps only the last `keep` non-empty lines (rewritten atomically). Returns false on I/O failure.
bool jsonl_trim(const char* path, size_t keep);

uint32_t crc32(const void* data, size_t n);
// id8 = crc32 of "name|size" as 8 lowercase hex digits (plus NUL). `name` is the card path or file name used
// by the caller consistently.
void id8(const char* name, uint32_t size, char out[9]);

}  // namespace sys::fsutil
