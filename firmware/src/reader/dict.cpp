#include "reader/dict.h"

#include <climits>
#include <initializer_list>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <epub/MinizConfig.h>

#include "budget.h"
#include "hal/power.h"
#include "text/entities.h"

namespace reader {
namespace dict {

static_assert((size_t)TABLE_MAX * 4 <= budget::DICT_TABLE_MAX_BYTES, "dictionary index table exceeds DICT_TABLE_MAX_BYTES");

namespace {

constexpr size_t WORD_MAX = 256;

int casecmp(const char* a, const char* b) {
  for (;; a++, b++) {
    int x = (unsigned char)*a, y = (unsigned char)*b;
    if (x >= 'A' && x <= 'Z') x += 32;
    if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return x < y ? -1 : 1;
    if (!x) return 0;
  }
}

bool ends_with(const char* s, const char* suf) {
  const size_t n = strlen(s), m = strlen(suf);
  return n >= m && !strcmp(s + n - m, suf);
}

uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

// Buffered sequential reader over one open file starting at any offset.
struct Rd {
  hal::fs::File* f = nullptr;
  uint8_t buf[512];
  uint32_t base = 0, n = 0, i = 0;
  bool start(hal::fs::File* file, uint32_t pos) {
    f = file;
    base = pos;
    n = i = 0;
    return hal::fs::seek(f, pos);
  }
  uint32_t pos() const { return base + i; }
  int get() {
    if (i == n) {
      base += n;
      n = (uint32_t)hal::fs::read(f, buf, sizeof buf);
      i = 0;
      if (!n) return -1;
    }
    return buf[i++];
  }
};

// One .idx record: word NUL offset(4|8 bytes BE) size(4). False at the end of the file or on a torn record.
struct IdxRec {
  uint32_t off, size;
};
bool read_rec(Rd& r, bool off64, char* word, size_t cap, IdxRec* out) {
  size_t w = 0;
  for (;;) {
    const int c = r.get();
    if (c < 0) return false;
    if (c == 0) break;
    if (w + 1 < cap) word[w++] = (char)c;
  }
  word[w] = 0;
  uint8_t t[12];
  const int nb = off64 ? 12 : 8;
  for (int k = 0; k < nb; k++) {
    const int c = r.get();
    if (c < 0) return false;
    t[k] = (uint8_t)c;
  }
  if (off64) {
    if (be32(t) != 0) return false;  // offsets over 4 GB do not exist on a FAT card of this size
    out->off = be32(t + 4);
    out->size = be32(t + 8);
  } else {
    out->off = be32(t);
    out->size = be32(t + 4);
  }
  return true;
}

struct Files {
  char ifo[64] = "", idx[64] = "", dict[64] = "";
  bool dz = false, idx_gz = false;
};
bool files_cb(void* ctx, const hal::fs::Ent& e) {
  Files* f = (Files*)ctx;
  if (e.dir || strlen(e.name) >= 64) return true;
  if (ends_with(e.name, ".ifo") && !f->ifo[0]) snprintf(f->ifo, sizeof f->ifo, "%s", e.name);
  else if (ends_with(e.name, ".idx") && !f->idx[0]) snprintf(f->idx, sizeof f->idx, "%s", e.name);
  else if (ends_with(e.name, ".idx.gz")) f->idx_gz = true;
  else if (ends_with(e.name, ".dict.dz") && !f->dz) {
    f->dz = true;
    snprintf(f->dict, sizeof f->dict, "%s", e.name);
  } else if (ends_with(e.name, ".dict") && !f->dict[0]) snprintf(f->dict, sizeof f->dict, "%s", e.name);
  return true;
}
bool scan_files(const char* dir, Files* f) {
  char path[80];
  snprintf(path, sizeof path, "%s/%s", ROOT, dir);
  hal::fs::list(path, files_cb, f);
  return f->ifo[0] != 0;
}

bool read_small(const char* path, char* out, size_t cap) {
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return false;
  const size_t n = hal::fs::read(f, out, cap - 1);
  hal::fs::close(f);
  out[n] = 0;
  return true;
}

// "key=value" line lookup in an .ifo text; returns false when absent.
bool ifo_get(const char* text, const char* key, char* out, size_t cap) {
  const size_t kl = strlen(key);
  const char* p = text;
  while (*p) {
    const char* e = strchr(p, '\n');
    const size_t ll = e ? (size_t)(e - p) : strlen(p);
    if (ll > kl && !strncmp(p, key, kl) && p[kl] == '=') {
      size_t vl = ll - kl - 1;
      while (vl && (p[kl + vl] == '\r')) vl--;
      if (vl >= cap) vl = cap - 1;
      memcpy(out, p + kl + 1, vl);
      out[vl] = 0;
      return true;
    }
    if (!e) break;
    p = e + 1;
  }
  return false;
}

}  // namespace

const char* status_text(Status s) {
  switch (s) {
    case Status::Ok: return "Ok";
    case Status::NotFound: return "Word not found";
    case Status::NoDict: return "No dictionary found";
    case Status::BadFiles: return "Dictionary files are damaged";
    case Status::Unsupported: return "Unsupported dictionary format";
    case Status::NoMemory: return "Not enough memory";
    case Status::Io: return "Card read failed";
  }
  return "";
}

namespace {
struct Names {
  char n[MAX_DICTS * 2][48];
  int c = 0;
};
bool names_cb(void* ctx, const hal::fs::Ent& e) {
  Names* nm = (Names*)ctx;
  if (e.dir && e.name[0] != '.' && strlen(e.name) < 48 && nm->c < MAX_DICTS * 2) snprintf(nm->n[nm->c++], 48, "%s", e.name);
  return true;
}
}  // namespace

int list(Info* out, int max) {
  Names names;
  hal::fs::list(ROOT, names_cb, &names);
  // insertion sort: the card's directory order is not stable
  for (int i = 1; i < names.c; i++)
    for (int j = i; j > 0 && casecmp(names.n[j - 1], names.n[j]) > 0; j--) {
      char t[48];
      memcpy(t, names.n[j - 1], 48);
      memcpy(names.n[j - 1], names.n[j], 48);
      memcpy(names.n[j], t, 48);
    }
  int n = 0;
  for (int i = 0; i < names.c && n < max && n < MAX_DICTS; i++) {
    Files f;
    if (!scan_files(names.n[i], &f) || (!f.idx[0] && !f.idx_gz)) continue;
    Info& in = out[n];
    in = Info();
    snprintf(in.dir, sizeof in.dir, "%s", names.n[i]);
    snprintf(in.name, sizeof in.name, "%s", names.n[i]);
    in.dz = f.dz;
    char path[160], txt[1024], v[64];
    snprintf(path, sizeof path, "%s/%s/%s", ROOT, names.n[i], f.ifo);
    if (read_small(path, txt, sizeof txt) && ifo_get(txt, "bookname", v, sizeof v) && v[0]) snprintf(in.name, sizeof in.name, "%s", v);
    n++;
  }
  return n;
}

// ---------------------------------------------------------------- Dict

void Dict::close() {
  if (idx_f_) hal::fs::close(idx_f_);
  idx_f_ = nullptr;
  if (table_) hal::power::psram_free_block(table_);
  if (chunk_off_) hal::power::psram_free_block(chunk_off_);
  if (tinfl_) hal::power::psram_free_block(tinfl_);
  if (cin_) hal::power::psram_free_block(cin_);
  if (cout_) hal::power::psram_free_block(cout_);
  table_ = nullptr;
  chunk_off_ = nullptr;
  tinfl_ = nullptr;
  cin_ = cout_ = nullptr;
  open_ = dz_ = off64_ = false;
  nblocks_ = 0;
  nchunks_ = 0;
  chlen_ = 0;
  cached_chunk_ = -1;
  name_[0] = dir_[0] = seq_[0] = 0;
}

Status Dict::open(const char* dir, int stride) {
  close();
  if (!dir || !dir[0] || strlen(dir) >= sizeof dir_ || strchr(dir, '/')) return Status::NoDict;
  Files f;
  if (!scan_files(dir, &f)) return Status::NoDict;
  if (!f.idx[0]) return f.idx_gz ? Status::Unsupported : Status::BadFiles;
  if (!f.dict[0]) return Status::BadFiles;
  snprintf(dir_, sizeof dir_, "%s", dir);
  char ifo_path[160], txt[2048];
  snprintf(ifo_path, sizeof ifo_path, "%s/%s/%s", ROOT, dir, f.ifo);
  snprintf(idx_path_, sizeof idx_path_, "%s/%s/%s", ROOT, dir, f.idx);
  snprintf(dict_path_, sizeof dict_path_, "%s/%s/%s", ROOT, dir, f.dict);
  if (!read_small(ifo_path, txt, sizeof txt) || strncmp(txt, "StarDict's dict ifo file", 24) != 0) {
    close();
    return Status::BadFiles;
  }
  char v[64];
  snprintf(name_, sizeof name_, "%s", dir);
  if (ifo_get(txt, "bookname", v, sizeof v) && v[0]) snprintf(name_, sizeof name_, "%s", v);
  if (ifo_get(txt, "wordcount", v, sizeof v)) wordcount_ = (uint32_t)strtoul(v, nullptr, 10);
  if (ifo_get(txt, "sametypesequence", v, sizeof v)) snprintf(seq_, sizeof seq_, "%s", v);
  if (ifo_get(txt, "idxoffsetbits", v, sizeof v)) off64_ = atoi(v) == 64;
  dz_ = f.dz;

  idx_f_ = hal::fs::open(idx_path_, "r");
  if (!idx_f_) {
    close();
    return Status::Io;
  }
  idx_size_ = hal::fs::size(idx_f_);
  // Sparse table: every `stride`-th record's byte offset. Streamed once; the .idx is never held in memory.
  stride_ = stride > 0 ? stride : DEFAULT_STRIDE;
  const uint32_t guess = wordcount_ ? wordcount_ : idx_size_ / 16 + 1;  // rough when the .ifo has no count
  while ((int)(guess / (uint32_t)stride_ + 2) > TABLE_MAX) stride_ *= 2;
  const int cap = (int)(guess / (uint32_t)stride_ + 2);
  table_ = (uint32_t*)hal::power::psram_alloc((size_t)cap * 4);
  if (!table_) {
    close();
    return Status::NoMemory;
  }
  Rd rd;
  if (!rd.start(idx_f_, 0)) {
    close();
    return Status::Io;
  }
  char w[WORD_MAX];
  IdxRec r;
  uint32_t count = 0;
  for (;;) {
    const uint32_t at = rd.pos();
    if (!read_rec(rd, off64_, w, sizeof w, &r)) break;
    if (count % (uint32_t)stride_ == 0 && nblocks_ < cap) table_[nblocks_++] = at;
    count++;
  }
  if (!count) {
    close();
    return Status::BadFiles;
  }
  wordcount_ = count;

  if (dz_) {
    hal::fs::File* z = hal::fs::open(dict_path_, "r");
    if (!z) {
      close();
      return Status::Io;
    }
    uint8_t h[12];
    Status st = Status::Ok;
    if (hal::fs::read(z, h, 12) != 12 || h[0] != 0x1f || h[1] != 0x8b || h[2] != 8 || !(h[3] & 4)) st = Status::Unsupported;
    const uint32_t xlen = h[10] | (h[11] << 8);
    if (st == Status::Ok) {
      uint8_t* extra = (uint8_t*)hal::power::psram_alloc(xlen ? xlen : 1);
      if (!extra) st = Status::NoMemory;
      else if (hal::fs::read(z, extra, xlen) != xlen) st = Status::BadFiles;
      else {
        uint32_t p = 0;
        bool found = false;
        while (p + 4 <= xlen) {
          const uint32_t sl = extra[p + 2] | (extra[p + 3] << 8);
          if (p + 4 + sl > xlen) break;
          if (extra[p] == 'R' && extra[p + 1] == 'A' && sl >= 6) {
            const uint8_t* b = extra + p + 4;
            chlen_ = (uint16_t)(b[2] | (b[3] << 8));
            nchunks_ = (uint16_t)(b[4] | (b[5] << 8));
            if (b[0] != 1 || chlen_ == 0 || nchunks_ == 0 || sl < 6u + 2u * nchunks_) {
              st = Status::Unsupported;
            } else {
              chunk_off_ = (uint32_t*)hal::power::psram_alloc(((size_t)nchunks_ + 1) * 4);
              if (!chunk_off_) {
                st = Status::NoMemory;
              } else {
                // compressed sizes now, turned into offsets once the data start is known
                uint32_t maxc = 0;
                for (int k = 0; k < nchunks_; k++) {
                  chunk_off_[k] = (uint32_t)(b[6 + 2 * k] | (b[7 + 2 * k] << 8));
                  if (chunk_off_[k] > maxc) maxc = chunk_off_[k];
                }
                cin_ = (uint8_t*)hal::power::psram_alloc(maxc ? maxc : 1);
                cout_ = (uint8_t*)hal::power::psram_alloc(chlen_);
                tinfl_ = hal::power::psram_alloc(sizeof(tinfl_decompressor));
                if (!cin_ || !cout_ || !tinfl_) st = Status::NoMemory;
              }
            }
            found = true;
            break;
          }
          p += 4 + sl;
        }
        if (!found && st == Status::Ok) st = Status::Unsupported;
      }
      if (extra) hal::power::psram_free_block(extra);
    }
    if (st == Status::Ok) {
      // optional NUL-terminated name / comment, optional header CRC
      Rd zr;
      zr.start(z, 12 + xlen);
      for (int bit : {8, 16}) {
        if (h[3] & bit)
          for (int c; (c = zr.get()) > 0;) {
          }
      }
      if (h[3] & 2) {
        zr.get();
        zr.get();
      }
      uint32_t at = zr.pos();
      for (int k = 0; k < nchunks_; k++) {
        const uint32_t sz = chunk_off_[k];
        chunk_off_[k] = at;
        at += sz;
      }
      chunk_off_[nchunks_] = at;
    }
    hal::fs::close(z);
    if (st != Status::Ok) {
      close();
      return st;
    }
  }
  open_ = true;
  return Status::Ok;
}

Status Dict::inflate_chunk(uint32_t k) {
  if ((int)k == cached_chunk_) return Status::Ok;
  hal::fs::File* z = hal::fs::open(dict_path_, "r");
  if (!z) return Status::Io;
  const uint32_t csz = chunk_off_[k + 1] - chunk_off_[k];
  const bool ok = hal::fs::seek(z, chunk_off_[k]) && hal::fs::read(z, cin_, csz) == csz;
  hal::fs::close(z);
  if (!ok) return Status::Io;
  tinfl_decompressor* d = (tinfl_decompressor*)tinfl_;
  tinfl_init(d);
  size_t in_n = csz, out_n = chlen_;
  // Every chunk is an independent raw deflate stream. A non-final chunk ends with an empty stored block (full flush), so
  // HAS_MORE_INPUT keeps tinfl from calling that an error; the bytes are already in the output buffer.
  const tinfl_status s = tinfl_decompress(d, cin_, &in_n, cout_, cout_, &out_n,
                                          TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | TINFL_FLAG_HAS_MORE_INPUT);
  if (s < TINFL_STATUS_DONE) {
    cached_chunk_ = -1;
    return Status::BadFiles;
  }
  cached_chunk_ = (int)k;
  cached_n_ = (uint32_t)out_n;
  return Status::Ok;
}

Status Dict::fetch(const Rec& r, uint8_t* raw, uint32_t* n) {
  const uint32_t want = r.size > DEF_RAW_MAX ? DEF_RAW_MAX : r.size;
  *n = 0;
  if (!dz_) {
    hal::fs::File* f = hal::fs::open(dict_path_, "r");
    if (!f) return Status::Io;
    const bool ok = hal::fs::seek(f, r.off);
    const size_t got = ok ? hal::fs::read(f, raw, want) : 0;
    hal::fs::close(f);
    if (!ok || got != want) return Status::BadFiles;
    *n = want;
    return Status::Ok;
  }
  uint32_t off = r.off, done = 0;
  while (done < want) {
    const uint32_t k = off / chlen_;
    if (k >= nchunks_) return Status::BadFiles;
    const Status s = inflate_chunk(k);
    if (s != Status::Ok) return s;
    const uint32_t in_chunk = off - k * chlen_;
    if (in_chunk >= cached_n_) return Status::BadFiles;
    uint32_t take = cached_n_ - in_chunk;
    if (take > want - done) take = want - done;
    memcpy(raw + done, cout_ + in_chunk, take);
    done += take;
    off += take;
  }
  *n = done;
  return Status::Ok;
}

Status Dict::lookup(const char* word, char* out, size_t cap) {
  if (out && cap) out[0] = 0;
  if (!open_ || !word || !word[0] || !out || cap < 8) return Status::NoDict;
  Rd rd;
  char w[WORD_MAX];
  IdxRec r;
  // Last block whose first word sorts strictly before the key (so a run of equal words that straddles a block border
  // is still scanned from its start).
  int lo = 0, hi = nblocks_ - 1, best = -1;
  while (lo <= hi) {
    const int mid = (lo + hi) / 2;
    if (!rd.start(idx_f_, table_[mid]) || !read_rec(rd, off64_, w, sizeof w, &r)) return Status::Io;
    if (casecmp(w, word) < 0) {
      best = mid;
      lo = mid + 1;
    } else {
      hi = mid - 1;
    }
  }
  if (!rd.start(idx_f_, table_[best < 0 ? 0 : best])) return Status::Io;
  Rec hit;
  bool found = false;
  while (read_rec(rd, off64_, w, sizeof w, &r)) {
    const int c = casecmp(w, word);
    if (c > 0) break;
    if (c == 0) {
      const bool exact = !strcmp(w, word);
      if (!found || exact) {
        hit.off = r.off;
        hit.size = r.size;
        found = true;
      }
      if (exact) break;  // exact case wins
    }
  }
  if (!found) return Status::NotFound;
  const uint32_t want = hit.size > DEF_RAW_MAX ? DEF_RAW_MAX : hit.size;
  uint8_t* raw = (uint8_t*)hal::power::psram_alloc(want ? want : 1);
  if (!raw) return Status::NoMemory;
  uint32_t n = 0;
  const Status s = fetch(hit, raw, &n);
  if (s == Status::Ok) definition_text(raw, n, seq_, out, cap);
  hal::power::psram_free_block(raw);
  return s;
}

// ---------------------------------------------------------------- text

namespace {

struct Out {
  char* p;
  size_t cap;
  size_t n = 0;
  bool cut = false;
  void put(char c) {
    if (n + 4 < cap) p[n++] = c;  // keep room for "..." and the NUL
    else cut = true;
  }
  void nl(int max_run = 2) {  // newline, never more than max_run in a row, never first
    if (!n) return;
    int run = 0;
    for (size_t k = n; k > 0 && p[k - 1] == '\n'; k--) run++;
    if (run < max_run) put('\n');
  }
  void finish() {
    while (n && p[n - 1] == '\n') n--;
    if (cut) {
      while (n && ((unsigned char)p[n - 1] & 0xC0) == 0x80) n--;  // do not leave half a UTF-8 sequence
      if (n && ((unsigned char)p[n - 1] >= 0xC0)) n--;
      memcpy(p + n, "...", 3);
      n += 3;
    }
    p[n] = 0;
  }
};

void emit_plain(Out& o, const uint8_t* d, size_t len) {
  for (size_t i = 0; i < len; i++) {
    const char c = (char)d[i];
    if (c == '\r') continue;
    if (c == '\n') o.nl(2);
    else o.put(c);
  }
}

bool tag_is(const char* t, size_t tl, const char* name) {
  if (tl && t[0] == '/') {
    t++;
    tl--;
  }
  const size_t nl = strlen(name);
  if (tl < nl) return false;
  for (size_t i = 0; i < nl; i++) {
    char c = t[i];
    if (c >= 'A' && c <= 'Z') c += 32;
    if (c != name[i]) return false;
  }
  return tl == nl || t[nl] == ' ' || t[nl] == '/';
}

void emit_markup(Out& o, const uint8_t* d, size_t len) {
  for (size_t i = 0; i < len; i++) {
    const char c = (char)d[i];
    if (c == '<') {
      size_t j = i + 1;
      while (j < len && d[j] != '>') j++;
      const char* t = (const char*)d + i + 1;
      const size_t tl = j - i - 1;
      if (tag_is(t, tl, "br")) {
        o.nl(1);
      } else if (tag_is(t, tl, "p") || tag_is(t, tl, "div") || tag_is(t, tl, "tr") || tag_is(t, tl, "h1") ||
                 tag_is(t, tl, "h2") || tag_is(t, tl, "h3") || tag_is(t, tl, "ul") || tag_is(t, tl, "ol") ||
                 tag_is(t, tl, "ex") || tag_is(t, tl, "def")) {
        o.nl(2);
      } else if (tag_is(t, tl, "li") && t[0] != '/') {
        o.nl(1);
        o.put('-');
        o.put(' ');
      }
      i = j;  // past '>'
    } else if (c == '&') {
      size_t j = i + 1;
      while (j < len && j - i < 12 && d[j] != ';' && d[j] != ' ' && d[j] != '<') j++;
      const uint32_t cp = (j < len && d[j] == ';') ? text::entity_codepoint((const char*)d + i + 1, j - i - 1) : 0;
      if (cp) {
        char u[4];
        const size_t n = text::utf8_encode(cp, u);
        for (size_t k = 0; k < n; k++) o.put(u[k]);
        i = j;
      } else {
        o.put('&');
      }
    } else if (c == '\r') {
      continue;
    } else if (c == '\n') {
      o.put(' ');
    } else {
      o.put(c);
    }
  }
}

}  // namespace

size_t definition_text(const uint8_t* raw, uint32_t n, const char* seq, char* out, size_t cap) {
  if (!out || cap < 8) return 0;
  Out o{out, cap};
  const size_t seqn = seq ? strlen(seq) : 0;
  uint32_t i = 0;
  size_t k = 0;
  while (i < n) {
    char t;
    bool last = false;
    if (seqn) {
      if (k >= seqn) break;
      t = seq[k];
      last = k == seqn - 1;
    } else {
      t = (char)raw[i++];
    }
    k++;
    uint32_t len;
    const bool lower = t >= 'a' && t <= 'z';
    if (lower) {
      if (last && seqn) {
        len = n - i;
      } else {
        len = 0;
        while (i + len < n && raw[i + len] != 0) len++;
      }
    } else {
      if (last && seqn) {
        len = n - i;
      } else {
        if (i + 4 > n) break;
        len = be32(raw + i);
        i += 4;
        if (len > n - i) len = n - i;
      }
    }
    const uint8_t* data = raw + i;
    i += len;
    if (lower && !(last && seqn) && i < n) i++;  // the NUL
    if (!len) continue;
    o.nl(1);
    switch (t) {
      case 'm':
      case 'l':
        emit_plain(o, data, len);
        break;
      case 't':
      case 'y':
        o.put('/');
        emit_plain(o, data, len);
        o.put('/');
        o.nl(1);
        break;
      case 'h':
      case 'g':
      case 'x':
        emit_markup(o, data, len);
        break;
      default:  // w, W, P, r, X, ...: not text
        break;
    }
  }
  o.finish();
  return o.n;
}

namespace {
// Length of the punctuation character starting at s[i] (ASCII, or one of the common UTF-8 marks), 0 for a word byte.
size_t punct_at(const char* s, size_t n, size_t i) {
  const unsigned char c = (unsigned char)s[i];
  if (c < 0x80) return ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) ? 0 : 1;
  if (c == 0xC2 && i + 1 < n && ((unsigned char)s[i + 1] == 0xAB || (unsigned char)s[i + 1] == 0xBB)) return 2;  // << >>
  if (c == 0xE2 && i + 2 < n && (unsigned char)s[i + 1] == 0x80) {
    const unsigned char d = (unsigned char)s[i + 2];
    if (d >= 0x90 && d <= 0xA6) return 3;  // hyphens, dashes, curly quotes, bullets, ellipsis
  }
  return 0;
}
// Same for the character ending at s[i] (i = one past its last byte).
size_t punct_before(const char* s, size_t i) {
  if (i >= 1 && (unsigned char)s[i - 1] < 0x80) return punct_at(s, i, i - 1);
  if (i >= 2 && punct_at(s, i, i - 2) == 2) return 2;
  if (i >= 3 && punct_at(s, i, i - 3) == 3) return 3;
  return 0;
}
}  // namespace

const char* trim_punct(const char* s, size_t n, size_t* out_n) {
  size_t a = 0, b = n, k;
  while (a < b && (k = punct_at(s, b, a)) != 0) a += k;
  while (b > a && (k = punct_before(s + a, b - a)) != 0) b -= k;
  *out_n = b - a;
  return s + a;
}

int candidates(const char* word, char out[][48], int max) {
  size_t n = 0;
  const char* b = trim_punct(word ? word : "", word ? strlen(word) : 0, &n);
  if (!n || n >= 48) return 0;
  char w[48];
  size_t m = 0;
  for (size_t i = 0; i < n; i++) {  // curly apostrophe (E2 80 99) -> '
    if (i + 2 < n && (unsigned char)b[i] == 0xE2 && (unsigned char)b[i + 1] == 0x80 && (unsigned char)b[i + 2] == 0x99) {
      w[m++] = '\'';
      i += 2;
    } else {
      w[m++] = b[i];
    }
  }
  w[m] = 0;
  int c = 0;
  auto add = [&](const char* s) {
    if (c >= max || !s[0] || strlen(s) >= 48) return;
    for (int i = 0; i < c; i++)
      if (!strcmp(out[i], s)) return;
    snprintf(out[c++], 48, "%s", s);
  };
  add(w);
  char l[48];
  for (size_t i = 0; i <= m; i++) l[i] = (w[i] >= 'A' && w[i] <= 'Z') ? (char)(w[i] + 32) : w[i];
  add(l);
  const size_t ln = strlen(l);
  char t[48];
  auto stem = [&](size_t cut, const char* tail) {
    if (ln <= cut + 1) return;
    memcpy(t, l, ln - cut);
    t[ln - cut] = 0;
    strcat(t, tail);
    add(t);
  };
  if (ln > 3 && !strcmp(l + ln - 2, "'s")) stem(2, "");
  if (ln > 4 && !strcmp(l + ln - 3, "ies")) stem(3, "y");
  if (ln > 3 && !strcmp(l + ln - 2, "es")) stem(2, "");
  if (ln > 2 && l[ln - 1] == 's' && l[ln - 2] != 's') stem(1, "");
  if (ln > 4 && !strcmp(l + ln - 3, "ied")) stem(3, "y");
  if (ln > 3 && !strcmp(l + ln - 2, "ed")) {
    stem(2, "");
    stem(1, "");
    if (ln > 4 && l[ln - 3] == l[ln - 4]) stem(3, "");
  }
  if (ln > 4 && !strcmp(l + ln - 3, "ing")) {
    stem(3, "");
    stem(3, "e");
    if (ln > 5 && l[ln - 4] == l[ln - 5]) stem(4, "");
  }
  if (ln > 3 && !strcmp(l + ln - 2, "ly")) stem(2, "");
  return c;
}

}  // namespace dict
}  // namespace reader
