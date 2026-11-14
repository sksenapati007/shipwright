#include "reader/book_io.h"

#include <stdio.h>
#include <string.h>

#include "sys/log.h"

namespace reader {

bool FsBookSource::open(const char* path) {
  close();
  f_ = hal::fs::open(path, "r");
  if (!f_) return false;
  size_ = hal::fs::size(f_);
  pos_ = 0;
  return true;
}

void FsBookSource::close() {
  if (f_) hal::fs::close(f_);
  f_ = nullptr;
  size_ = 0;
  pos_ = 0;
}

int32_t FsBookSource::readAt(uint64_t offset, void* dst, uint32_t len) {
  if (!f_ || offset > 0xFFFFFFFFull) return -1;
  if (offset >= size_) return 0;
  if ((uint32_t)offset != pos_ && !hal::fs::seek(f_, (uint32_t)offset)) {
    pos_ = 0xFFFFFFFFu;
    return -1;
  }
  size_t n = hal::fs::read(f_, dst, len);
  pos_ = (uint32_t)offset + (uint32_t)n;
  return (int32_t)n;
}

bool FsCacheStorage::set_dir(const char* dir) {
  abort_write();
  close_read();
  if (!dir || strlen(dir) >= sizeof dir_) return false;
  strcpy(dir_, dir);
  return true;
}

bool FsCacheStorage::path_of(const char* name, const char* suffix, char* out, size_t cap) const {
  if (!dir_[0] || !name || !*name || strchr(name, '/')) return false;
  int n = snprintf(out, cap, "%s/%s%s", dir_, name, suffix);
  return n > 0 && (size_t)n < cap;
}

void FsCacheStorage::close_read() {
  if (rf_) hal::fs::close(rf_);
  rf_ = nullptr;
  rname_[0] = 0;
}

bool FsCacheStorage::exists(const char* name) {
  char p[160];
  return path_of(name, "", p, sizeof p) && hal::fs::exists(p);
}

bool FsCacheStorage::remove(const char* name) {
  char p[160];
  if (!path_of(name, "", p, sizeof p)) return false;
  if (!strcmp(rname_, name)) close_read();
  return hal::fs::remove(p);
}

int64_t FsCacheStorage::fileSize(const char* name) {
  char p[160];
  if (!path_of(name, "", p, sizeof p)) return -1;
  hal::fs::File* f = hal::fs::open(p, "r");
  if (!f) return -1;
  int64_t n = hal::fs::size(f);
  hal::fs::close(f);
  return n;
}

int32_t FsCacheStorage::readAt(const char* name, uint32_t offset, void* dst, uint32_t len) {
  if (!name || strlen(name) >= sizeof rname_) return -1;
  if (!rf_ || strcmp(rname_, name) != 0) {
    close_read();
    char p[160];
    if (!path_of(name, "", p, sizeof p)) return -1;
    rf_ = hal::fs::open(p, "r");
    if (!rf_) {
      SW_LOG("reader: cache open %s failed", p);
      return -1;
    }
    strcpy(rname_, name);
  }
  if (!hal::fs::seek(rf_, offset)) {
    SW_LOG("reader: cache seek %s @%lu failed (size %lu)", name, (unsigned long)offset,
           (unsigned long)hal::fs::size(rf_));
    return -1;
  }
  const int32_t got = (int32_t)hal::fs::read(rf_, dst, len);
  if (got != (int32_t)len)
    SW_LOG("reader: cache read %s @%lu: %ld of %lu bytes (size %lu)", name, (unsigned long)offset, (long)got,
           (unsigned long)len, (unsigned long)hal::fs::size(rf_));
  return got;
}

void FsCacheStorage::abort_write() {
  if (!wf_) return;
  hal::fs::close(wf_);
  wf_ = nullptr;
  char p[160];
  if (path_of(wname_, ".tmp", p, sizeof p)) hal::fs::remove(p);
  wname_[0] = 0;
}

bool FsCacheStorage::beginWrite(const char* name) {
  abort_write();
  if (!name || strlen(name) >= sizeof wname_) return false;
  char p[160];
  if (!path_of(name, ".tmp", p, sizeof p)) return false;
  if (!hal::fs::mkdirs(dir_)) return false;
  if (!strcmp(rname_, name)) close_read();
  wf_ = hal::fs::open(p, "w");
  if (!wf_) return false;
  strcpy(wname_, name);
  return true;
}

bool FsCacheStorage::write(const void* data, uint32_t len) {
  return wf_ && hal::fs::write(wf_, data, len) == len;
}

bool FsCacheStorage::endWrite() {
  if (!wf_) return false;
  hal::fs::close(wf_);
  wf_ = nullptr;
  char tmp[160], fin[160];
  bool ok = path_of(wname_, ".tmp", tmp, sizeof tmp) && path_of(wname_, "", fin, sizeof fin);
  if (ok) {
    if (!strcmp(rname_, wname_)) close_read();
    hal::fs::remove(fin);
    ok = hal::fs::rename(tmp, fin);
  }
  wname_[0] = 0;
  return ok;
}

}  // namespace reader
