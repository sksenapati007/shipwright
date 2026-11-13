// FROZEN in Phase 0 (plan 2.4).
// hal/fs.h      (paths are card-absolute, e.g. "/books/a.epub")
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::fs {
struct File;
bool mount();
bool mounted();
void unmount();
File* open(const char* path, const char* mode);  // "r" "w" "a" "r+"
size_t read(File*, void*, size_t);
size_t write(File*, const void*, size_t);
bool seek(File*, uint32_t);
uint32_t tell(File*);
uint32_t size(File*);
void close(File*);
bool exists(const char*);
bool remove(const char*);
bool rename(const char* from, const char* to);
bool mkdirs(const char*);
struct Ent {
  char name[256];
  uint32_t size;
  bool dir;
};
int list(const char* dir, bool (*cb)(void* ctx, const Ent&), void* ctx);
uint64_t free_bytes();
}  // namespace hal::fs
