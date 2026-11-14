// Device fs HAL: SDCardManager (SdFat over the SDMMC block device). Paths are card-absolute.
#include <SDCardManager.h>
#include <string.h>

#include "hal/fs.h"

namespace hal::fs {
struct File {
  FsFile f;
};

bool mount() { return SdMan.begin(); }
bool mounted() { return SdMan.ready(); }
void unmount() { SdMan.shutdown(); }

File* open(const char* path, const char* mode) {
  if (!path || !mode || !SdMan.ready()) return nullptr;
  oflag_t fl;
  if (!strcmp(mode, "r")) fl = O_RDONLY;
  else if (!strcmp(mode, "w")) fl = O_WRONLY | O_CREAT | O_TRUNC;
  else if (!strcmp(mode, "a")) fl = O_WRONLY | O_CREAT | O_APPEND;
  else if (!strcmp(mode, "r+")) fl = O_RDWR;
  else return nullptr;
  File* h = new File();
  if (!h) return nullptr;
  h->f = SdMan.open(path, fl);
  if (!h->f) {
    delete h;
    return nullptr;
  }
  return h;
}
size_t read(File* f, void* p, size_t n) {
  if (!f) return 0;
  const int r = f->f.read(p, n);
  return r < 0 ? 0 : (size_t)r;
}
size_t write(File* f, const void* p, size_t n) { return f ? f->f.write((const uint8_t*)p, n) : 0; }
bool seek(File* f, uint32_t pos) { return f && f->f.seekSet(pos); }
uint32_t tell(File* f) { return f ? (uint32_t)f->f.curPosition() : 0; }
uint32_t size(File* f) { return f ? (uint32_t)f->f.fileSize() : 0; }
void close(File* f) {
  if (!f) return;
  f->f.close();
  delete f;
}
bool exists(const char* p) { return p && SdMan.exists(p); }
bool remove(const char* p) { return p && SdMan.remove(p); }
bool rename(const char* a, const char* b) { return a && b && SdMan.rename(a, b); }
// SdFat's mkdir() fails when the directory already exists. The host HAL (and every caller) treats "already there" as
// success, so use the SDK's ensureDirectoryExists() (exists-and-is-a-directory, else mkdir with parents). Before this,
// the second chapter of every book failed with "Card error": its cache folder existed after the first chapter
// (on-device session 1, log: "cache write begin ... failed").
bool mkdirs(const char* p) { return p && SdMan.ensureDirectoryExists(p); }

int list(const char* dir, bool (*cb)(void*, const Ent&), void* ctx) {
  if (!dir || !cb || !SdMan.ready()) return -1;
  FsFile d = SdMan.open(dir, O_RDONLY);
  if (!d || !d.isDirectory()) return -1;
  int n = 0;
  FsFile e;
  while (e.openNext(&d, O_RDONLY)) {
    Ent ent;
    memset(&ent, 0, sizeof ent);
    e.getName(ent.name, sizeof ent.name);
    ent.dir = e.isDirectory();
    ent.size = ent.dir ? 0 : (uint32_t)e.fileSize();
    e.close();
    n++;
    if (!cb(ctx, ent)) break;
  }
  d.close();
  return n;
}

uint64_t free_bytes() {
  uint64_t used = 0;
  if (!SdMan.ready() || !SdMan.sdUsedBytes(used)) return 0;
  const uint64_t total = SdMan.sdTotalBytes();
  return total > used ? total - used : 0;
}
}  // namespace hal::fs
