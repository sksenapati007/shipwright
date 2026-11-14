// StarDict dictionaries on the card (Phase 7.5, task R2). Each dictionary is a directory /dict/<name>/ holding
// <base>.ifo, <base>.idx and either <base>.dict or the dictzip <base>.dict.dz. Lookups never load the .idx whole: open()
// streams it once to build a sparse offset table (one entry per `stride` words, PSRAM), a lookup binary-searches that
// table (reading one word per probe) and then scans one block. A .dict.dz is read chunk by chunk with the vendored
// miniz inflate (tinfl): only the chunks a definition touches are decompressed.
// Portable: hal/fs and hal::power::psram_alloc only.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "hal/fs.h"

namespace reader {
namespace dict {

constexpr const char* ROOT = "/dict";
constexpr int MAX_DICTS = 6;
constexpr size_t DEF_MAX = 16 * 1024;        // longest definition text kept (longer is cut)
constexpr uint32_t DEF_RAW_MAX = 64 * 1024;  // longest raw .dict entry read
constexpr int TABLE_MAX = 16384;             // sparse table entries (u32 each = 64 KB of PSRAM)
constexpr int DEFAULT_STRIDE = 16;           // words per table entry (grows with wordcount to fit TABLE_MAX)

struct Info {
  char dir[48];    // directory name under /dict (what the "dict.name" setting stores)
  char name[40];   // bookname from the .ifo, else the directory name
  bool dz = false; // definitions are dictzip-compressed
};

// Lists the dictionaries under /dict (a directory with an .ifo and an .idx). Returns the count (<= max).
int list(Info* out, int max);

enum class Status : uint8_t {
  Ok = 0,
  NotFound,     // word not in this dictionary
  NoDict,       // not open / nothing found
  BadFiles,     // missing, truncated or unparsable .ifo / .idx / .dict
  Unsupported,  // 64-bit offsets over 4 GB, .idx.gz, .dict.dz with a missing chunk table, oversize chunk
  NoMemory,
  Io,
};
const char* status_text(Status s);

class Dict {
 public:
  ~Dict() { close(); }
  // Opens /dict/<dir>. `stride` words per sparse entry (tests use 2 to force many blocks; 0 = default).
  Status open(const char* dir, int stride = 0);
  void close();
  bool is_open() const { return open_; }
  const char* name() const { return name_; }
  const char* dir() const { return dir_; }
  bool compressed() const { return dz_; }
  uint32_t wordcount() const { return wordcount_; }
  int blocks() const { return nblocks_; }

  // Looks `word` up (ASCII case-insensitive; an exact-case entry wins) and writes the definition as plain UTF-8 text
  // (markup stripped) into out. Cut at DEF_MAX / cap with "..." appended.
  Status lookup(const char* word, char* out, size_t cap);

 private:
  struct Rec {
    uint32_t off = 0, size = 0;
  };
  Status fetch(const Rec& r, uint8_t* raw, uint32_t* n);
  Status inflate_chunk(uint32_t chunk);
  bool parse_ifo(const char* path);

  bool open_ = false, dz_ = false, off64_ = false;
  char dir_[48] = "";
  char name_[64] = "";
  char seq_[16] = "";
  char idx_path_[112] = "", dict_path_[112] = "";
  uint32_t wordcount_ = 0, idx_size_ = 0;
  int stride_ = DEFAULT_STRIDE;
  uint32_t* table_ = nullptr;  // PSRAM: idx byte offset of word 0, stride, 2*stride, ...
  int nblocks_ = 0;
  // dictzip
  uint16_t chlen_ = 0;
  uint16_t nchunks_ = 0;
  uint32_t* chunk_off_ = nullptr;  // PSRAM: nchunks + 1 file offsets of the compressed chunks
  void* tinfl_ = nullptr;
  uint8_t* cin_ = nullptr;
  uint8_t* cout_ = nullptr;
  int cached_chunk_ = -1;
  uint32_t cached_n_ = 0;
  hal::fs::File* idx_f_ = nullptr;  // open while open_ (random reads for probes and block scans)
};

// Plain text from a stored definition: type-letter fields of `seq` (sametypesequence, or "" = each field carries its own
// type letter), html/pango/xdxf tags stripped, entities decoded. Pure; tested directly.
size_t definition_text(const uint8_t* raw, uint32_t n, const char* seq, char* out, size_t cap);

// Trims punctuation from both ends of s[0..n): ASCII non-alphanumerics, curly quotes, dashes, ellipsis and guillemets
// (UTF-8). Returns the start; *out_n is the trimmed length (0 when nothing is left).
const char* trim_punct(const char* s, size_t n, size_t* out_n);

// Plain-text lookup keys for an inflected or punctuated word: trims non-letters from both ends, then yields the
// word itself, lower-cased, then simple suffix strips ("'s", "ies", "es", "s", "ed", "ing", "ly"). Returns the count (<= max).
int candidates(const char* word, char out[][48], int max);

}  // namespace dict
}  // namespace reader
