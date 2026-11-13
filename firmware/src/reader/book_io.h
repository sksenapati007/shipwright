// FreeInkBook storage adapters over hal::fs (plan 3A): BookSource for the open book file, CacheStorage for
// /cache/books/<id8>/. Portable: no Arduino or IDF includes.
#pragma once
#include <stdint.h>

#include <BookStorage.h>

#include "hal/fs.h"

namespace reader {

// Random-access view of one card file (an .epub or .txt).
class FsBookSource : public freeink::book::BookSource {
 public:
  ~FsBookSource() override { close(); }
  bool open(const char* path);
  void close();
  bool is_open() const { return f_ != nullptr; }
  int32_t readAt(uint64_t offset, void* dst, uint32_t len) override;
  uint64_t size() const override { return size_; }

 private:
  hal::fs::File* f_ = nullptr;
  uint64_t size_ = 0;
  uint32_t pos_ = 0;  // file position after the last read; skips redundant seeks on sequential reads
};

// Flat files inside one directory. A write goes to "<name>.tmp" and is renamed over "<name>" by endWrite(), so
// an interrupted write leaves the old file or none, never a torn one.
class FsCacheStorage : public freeink::book::CacheStorage {
 public:
  ~FsCacheStorage() override { abort_write(); close_read(); }
  // `dir` is a card-absolute directory (no trailing slash); created on the first write.
  bool set_dir(const char* dir);
  const char* dir() const { return dir_; }

  bool exists(const char* name) override;
  bool remove(const char* name) override;
  int64_t fileSize(const char* name) override;
  int32_t readAt(const char* name, uint32_t offset, void* dst, uint32_t len) override;
  bool beginWrite(const char* name) override;
  bool write(const void* data, uint32_t len) override;
  bool endWrite() override;
  // ponytail: readBackAt (mid-build page access) is unsupported (hal::fs has no flush), so the incremental
  // ChapterLayoutSession is not used; upgrade path: add hal::fs::flush and implement it.

  // Drops a write in progress and its temp file (after a failed layout).
  void abort_write();
  void close_read();

 private:
  bool path_of(const char* name, const char* suffix, char* out, size_t cap) const;
  char dir_[96] = "";
  hal::fs::File* wf_ = nullptr;
  char wname_[48] = "";
  hal::fs::File* rf_ = nullptr;  // cached read handle
  char rname_[48] = "";
};

}  // namespace reader
