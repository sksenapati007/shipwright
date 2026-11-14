#include "reader/session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/power.h"
#include "sys/fsutil.h"
#include "sys/log.h"
#include "sys/perf.h"
#include "sys/settings.h"
#include "sys/watchdog.h"

namespace reader {

using freeink::book::BookStatus;
using freeink::book::ChapterLayout;
using freeink::book::LayoutParams;
using freeink::book::PageCacheReader;
using freeink::book::PageCacheWriter;
using freeink::book::TextAlign;
using freeink::book::ZipCatalog;
using freeink::book::ZipEntry;

const char* err_text(Err e) {
  switch (e) {
    case Err::Ok: return "";
    case Err::NoCard: return "No card";
    case Err::NoMemory: return "Out of memory";
    case Err::Io: return "Card error";
    case Err::NoFont: return "Reader fonts missing";
    case Err::Range: return "Page not found";
    case Err::Encrypted:
    case Err::CannotOpen: break;
  }
  return "Cannot open book";
}

namespace {

// Forwards to the cache writer and feeds the task watchdog once per page: layout of a huge chapter (a multi-MB
// TXT is a single spine item) can run far past the 30 s task watchdog otherwise.
class FeedSink : public freeink::book::PageSink {
 public:
  explicit FeedSink(PageCacheWriter& w) : w_(w) {}
  void onAnchor(uint32_t idHash, uint32_t charStart) override { w_.onAnchor(idHash, charStart); }
  bool onPage(const freeink::book::Page& page) override {
    sys::watchdog::feed();
    return w_.onPage(page);
  }

 private:
  PageCacheWriter& w_;
};

constexpr uint32_t FONT_FINGERPRINT = 0x4E535331;  // "NSS1": bump when the embedded reader fonts change
constexpr uint32_t DEVA_FINGERPRINT = 0x44455641;  // "DEVA": mixed in while the Devanagari faces are loaded (pages hold atoms)

Err map_status(BookStatus s) {
  switch (s) {
    case BookStatus::Ok: return Err::Ok;
    case BookStatus::Encrypted: return Err::Encrypted;
    case BookStatus::OutOfMemory: return Err::NoMemory;
    case BookStatus::IoError: return Err::Io;
    default: return Err::CannotOpen;
  }
}

bool ends_with_nocase(const char* s, const char* suffix) {
  size_t n = strlen(s), m = strlen(suffix);
  if (n < m) return false;
  for (size_t i = 0; i < m; i++) {
    char a = s[n - m + i], b = suffix[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (a != b) return false;
  }
  return true;
}

// "/books/sub/The Book.epub" -> "The Book"
void title_from_path(const char* path, char* out, size_t cap) {
  const char* base = strrchr(path, '/');
  base = base ? base + 1 : path;
  snprintf(out, cap, "%s", base);
  char* dot = strrchr(out, '.');
  if (dot && dot != out) *dot = 0;
}

struct Prune {
  char prefix[16];
  const char* keep;
  char names[8][48];
  int n = 0;
};
bool prune_cb(void* ctx, const hal::fs::Ent& e) {
  Prune* p = (Prune*)ctx;
  if (e.dir || strncmp(e.name, p->prefix, strlen(p->prefix)) != 0 || !ends_with_nocase(e.name, ".fibp")) return true;
  if (!strcmp(e.name, p->keep) || strlen(e.name) >= sizeof p->names[0] || p->n >= 8) return true;
  strcpy(p->names[p->n++], e.name);
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- fonts

#if defined(FREEINK_DEVICE_X4CLASSIC)
// Linked in by board_build.embed_files; weak so the firmware still links until platformio.ini lists the files.
extern "C" {
extern const uint8_t _binary_assets_fonts_subset_NotoSerif_Regular_ttf_start[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerif_Regular_ttf_end[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerif_Italic_ttf_start[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerif_Italic_ttf_end[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerif_Bold_ttf_start[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerif_Bold_ttf_end[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_JetBrainsMono_Medium_ttf_start[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_JetBrainsMono_Medium_ttf_end[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_JetBrainsMono_Bold_ttf_start[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_JetBrainsMono_Bold_ttf_end[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerifDevanagari_Regular_ttf_start[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerifDevanagari_Regular_ttf_end[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerifDevanagari_Bold_ttf_start[] __attribute__((weak));
extern const uint8_t _binary_assets_fonts_subset_NotoSerifDevanagari_Bold_ttf_end[] __attribute__((weak));
}
bool builtin_fonts_deva(FontSet* out) {
  const uint8_t* const volatile a = _binary_assets_fonts_subset_NotoSerifDevanagari_Regular_ttf_start;
  const uint8_t* const volatile ae = _binary_assets_fonts_subset_NotoSerifDevanagari_Regular_ttf_end;
  const uint8_t* const volatile c = _binary_assets_fonts_subset_NotoSerifDevanagari_Bold_ttf_start;
  const uint8_t* const volatile ce = _binary_assets_fonts_subset_NotoSerifDevanagari_Bold_ttf_end;
  if (!a || !c) return false;
  *out = FontSet();
  out->regular = a;
  out->regular_n = (uint32_t)(ae - a);
  out->bold = c;
  out->bold_n = (uint32_t)(ce - c);
  return true;
}
bool builtin_fonts_mono(FontSet* out) {
  const uint8_t* const volatile a = _binary_assets_fonts_subset_JetBrainsMono_Medium_ttf_start;
  const uint8_t* const volatile ae = _binary_assets_fonts_subset_JetBrainsMono_Medium_ttf_end;
  const uint8_t* const volatile c = _binary_assets_fonts_subset_JetBrainsMono_Bold_ttf_start;
  const uint8_t* const volatile ce = _binary_assets_fonts_subset_JetBrainsMono_Bold_ttf_end;
  if (!a || !c) return false;
  out->regular = out->italic = a;
  out->regular_n = out->italic_n = (uint32_t)(ae - a);
  out->bold = c;
  out->bold_n = (uint32_t)(ce - c);
  return true;
}
bool builtin_fonts(FontSet* out) {
  const uint8_t* const volatile a = _binary_assets_fonts_subset_NotoSerif_Regular_ttf_start;
  const uint8_t* const volatile ae = _binary_assets_fonts_subset_NotoSerif_Regular_ttf_end;
  const uint8_t* const volatile b = _binary_assets_fonts_subset_NotoSerif_Italic_ttf_start;
  const uint8_t* const volatile be = _binary_assets_fonts_subset_NotoSerif_Italic_ttf_end;
  const uint8_t* const volatile c = _binary_assets_fonts_subset_NotoSerif_Bold_ttf_start;
  const uint8_t* const volatile ce = _binary_assets_fonts_subset_NotoSerif_Bold_ttf_end;
  if (!a || !b || !c) return false;
  out->regular = a;
  out->regular_n = (uint32_t)(ae - a);
  out->italic = b;
  out->italic_n = (uint32_t)(be - b);
  out->bold = c;
  out->bold_n = (uint32_t)(ce - c);
  return true;
}
#else
namespace {
bool load_ttf(const char* dir, const char* sub, const char* file, const uint8_t** data, uint32_t* n) {
  char p[512];
  snprintf(p, sizeof p, "%s/%s/%s", dir, sub, file);
  FILE* f = fopen(p, "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t* buf = sz > 0 ? (uint8_t*)malloc((size_t)sz) : nullptr;  // host only: kept for the run
  bool ok = buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz;
  fclose(f);
  if (!ok) {
    free(buf);
    return false;
  }
  *data = buf;
  *n = (uint32_t)sz;
  return true;
}
}  // namespace
bool builtin_fonts(FontSet* out) {
  static FontSet cached;
  static bool have = false;
  if (!have) {
    const char* dir = getenv("SHIPWRIGHT_FONT_DIR");
    if (!dir || !*dir) dir = "assets/fonts";
    FontSet f;
    if (!load_ttf(dir, "subset", "NotoSerif-Regular.ttf", &f.regular, &f.regular_n) ||
        !load_ttf(dir, "subset", "NotoSerif-Italic.ttf", &f.italic, &f.italic_n) ||
        !load_ttf(dir, "subset", "NotoSerif-Bold.ttf", &f.bold, &f.bold_n))
      return false;
    cached = f;
    have = true;
  }
  *out = cached;
  return true;
}
bool builtin_fonts_deva(FontSet* out) {
  static FontSet cached;
  static bool have = false;
  if (!have) {
    const char* dir = getenv("SHIPWRIGHT_FONT_DIR");
    if (!dir || !*dir) dir = "assets/fonts";
    FontSet f;
    if (!load_ttf(dir, "subset", "NotoSerifDevanagari-Regular.ttf", &f.regular, &f.regular_n) ||
        !load_ttf(dir, "subset", "NotoSerifDevanagari-Bold.ttf", &f.bold, &f.bold_n))
      return false;
    cached = f;
    have = true;
  }
  *out = cached;
  return true;
}
bool builtin_fonts_mono(FontSet* out) {
  static FontSet cached;
  static bool have = false;
  if (!have) {
    const char* dir = getenv("SHIPWRIGHT_FONT_DIR");
    if (!dir || !*dir) dir = "assets/fonts";
    FontSet f;
    if (!load_ttf(dir, "subset", "JetBrainsMono-Medium.ttf", &f.regular, &f.regular_n) ||
        !load_ttf(dir, "subset", "JetBrainsMono-Bold.ttf", &f.bold, &f.bold_n))
      return false;
    f.italic = f.regular;
    f.italic_n = f.regular_n;
    cached = f;
    have = true;
  }
  *out = cached;
  return true;
}
#endif

// ---------------------------------------------------------------------------------------------- open/close

// A two-state setting stored as a string ("mono") or a number (1 = yes). Unset: the built-in default string.
static bool setting_is(const char* key, const char* yes) {
  char v[16];
  const bool stored_str = sys::settings::get_str(key, v, sizeof v);
  if (!stored_str && sys::settings::has(key)) return sys::settings::get_int(key, 0) == 1;  // stored number
  for (char* c = v; *c; c++)
    if (*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
  return !strcmp(v, yes);
}

// (Re)loads the three faces of the current style into the glyph arenas and the chain.
bool Session::init_fonts() {
  const FontSet& fs = mono_ ? mono_set_ : serif_;
  const uint8_t* data[3] = {fs.regular, fs.italic, fs.bold};
  const uint32_t len[3] = {fs.regular_n, fs.italic_n, fs.bold_n};
  const uint8_t flags[3] = {freeink::book::StyleNone, freeink::book::StyleItalic, freeink::book::StyleBold};
  for (auto& d : deva_) d.reset();  // before its arena is rewound: the face keeps its handle block there
  chain_ = deva::Chain();
  for (int i = 0; i < 5; i++) glyph_[i].reset();
  for (int i = 0; i < 3; i++) {
    ttf_[i] = freeink::font::TtfFont();
    if (!ttf_[i].init(data[i], len[i], glyph_[i]) || !chain_.add(&ttf_[i], flags[i])) return false;
  }
  // Hindi: the Devanagari faces come after the Latin ones (line metrics stay the Latin face's) and only when the
  // fonts exist; a failure here is not fatal, the book just has no Devanagari.
  chain_.set_enabled(false);
  FontSet dv;
  if (builtin_fonts_deva(&dv) && deva_[0].init(dv.regular, dv.regular_n, glyph_[3], fs.regular, fs.regular_n) &&
      deva_[1].init(dv.bold, dv.bold_n, glyph_[4], fs.regular, fs.regular_n) &&
      chain_.add(&deva_[0], freeink::book::StyleNone) && chain_.add(&deva_[1], freeink::book::StyleBold)) {
    chain_.set_enabled(true);
  } else {
    for (auto& d : deva_) d.reset();
    chain_ = deva::Chain();
    for (int i = 0; i < 3; i++)
      if (!chain_.add(&ttf_[i], flags[i])) return false;
  }
  return true;
}

void Session::free_arenas() {
  for (void*& b : blocks_) {
    if (b) hal::power::psram_free_block(b);
    b = nullptr;
  }
  book_arena_ = freeink::font::Arena();
  scratch_ = freeink::font::Arena();
  index_ = freeink::font::Arena();
  for (auto& g : glyph_) g = freeink::font::Arena();
  alloc_total_ = 0;
}

void Session::close() {
  reader_ = PageCacheReader();
  writer_ = PageCacheWriter();
  cache_.set_dir("");
  src_.close();
  book_ = freeink::book::Book();
  for (auto& t : ttf_) t = freeink::font::TtfFont();
  for (auto& d : deva_) d.reset();
  chain_ = deva::Chain();
  free_arenas();
  open_ = false;
  txt_ = false;
  cur_spine_ = -1;
  cache_name_[0] = 0;
  spine_n_ = toc_n_ = 0;
  spine_size_ = nullptr;
  toc_spine_ = nullptr;
  cover_ = nullptr;
  total_size_ = 0;
  title_[0] = author_[0] = path_[0] = id8_[0] = 0;
}

Err Session::open(const char* path, const FontSet* fonts, const Sizes* sizes) {
  close();
  built_ = 0;
  if (!path || !*path || strlen(path) >= sizeof path_) return Err::CannotOpen;
  if (!hal::fs::mounted()) return Err::NoCard;
  serif_ = FontSet();
  if (fonts) serif_ = *fonts;
  else if (!builtin_fonts(&serif_)) return Err::NoFont;
  if (!serif_.regular || !serif_.italic || !serif_.bold) return Err::NoFont;
  mono_ = setting_is("reader.font", "mono") && builtin_fonts_mono(&mono_set_);  // no mono TTFs: Serif
  roomy_ = setting_is("reader.spacing", "roomy");
  {
    char ov[24] = "";
    sys::settings::get_str("reader.orientation", ov, sizeof ov);
    orient_ = orient_from_setting(ov);
  }
  Sizes sz = sizes ? *sizes : Sizes();

  const size_t want[4] = {sz.book, sz.scratch, sz.glyph, sz.index};
  for (int i = 0; i < 4; i++) {
    blocks_[i] = hal::power::psram_alloc(want[i]);
    if (!blocks_[i]) {
      free_arenas();
      return Err::NoMemory;
    }
    alloc_total_ += want[i];
  }
  book_arena_.init(blocks_[0], sz.book);
  scratch_.init(blocks_[1], sz.scratch);
  index_.init(blocks_[3], sz.index);
  const size_t part = (sz.glyph / 5) & ~(size_t)15;
  for (int i = 0; i < 5; i++) glyph_[i].init((uint8_t*)blocks_[2] + (size_t)i * part, part);

  if (!init_fonts()) {
    close();
    return Err::NoFont;
  }

  strcpy(path_, path);
  txt_ = ends_with_nocase(path, ".txt");
  if (!src_.open(path)) {
    close();
    return Err::CannotOpen;
  }
  sys::fsutil::id8(path, (uint32_t)src_.size(), id8_);
  char dir[48];
  snprintf(dir, sizeof dir, "/cache/books/%s", id8_);
  cache_.set_dir(dir);

  if (txt_) {
    if (src_.size() == 0) {
      close();
      return Err::CannotOpen;
    }
    title_from_path(path, title_, sizeof title_);
    spine_n_ = 1;
    spine_size_ = book_arena_.allocArray<uint32_t>(1);
    if (!spine_size_) {
      close();
      return Err::NoMemory;
    }
    spine_size_[0] = (uint32_t)src_.size();
    total_size_ = src_.size();
  } else {
    BookStatus st = book_.open(src_, book_arena_, scratch_);
    scratch_.reset();
    if (st != BookStatus::Ok || book_.spineCount() == 0 || book_.spineCount() > 0xFFFE) {
      Err e = st == BookStatus::Ok ? Err::CannotOpen : map_status(st);
      close();
      return e;
    }
    spine_n_ = (uint16_t)book_.spineCount();
    toc_n_ = (uint16_t)(book_.tocCount() > 0xFFFE ? 0xFFFE : book_.tocCount());
    spine_size_ = book_arena_.allocArray<uint32_t>(spine_n_);
    toc_spine_ = toc_n_ ? book_arena_.allocArray<uint16_t>(toc_n_) : nullptr;
    if (!spine_size_ || (toc_n_ && !toc_spine_)) {
      close();
      return Err::NoMemory;
    }
    for (uint16_t i = 0; i < spine_n_; i++) {
      const ZipEntry* e = book_.zip().find(book_.spineItem(i)->href);
      spine_size_[i] = e ? e->uncompressedSize : 0;
      total_size_ += spine_size_[i];
    }
    for (uint16_t t = 0; t < toc_n_; t++) {
      toc_spine_[t] = 0xFFFF;
      const char* href = book_.tocEntry(t)->href;
      for (uint16_t i = 0; i < spine_n_; i++)
        if (!strcmp(book_.spineItem(i)->href, href)) {
          toc_spine_[t] = i;
          break;
        }
    }
    for (size_t m = 0; m < book_.manifestCount(); m++)
      if (book_.manifestItem(m)->isCoverImage) {
        cover_ = book_.manifestItem(m)->href;
        break;
      }
    snprintf(title_, sizeof title_, "%s", book_.metadata().title);
    snprintf(author_, sizeof author_, "%s", book_.metadata().author);
    if (!title_[0]) title_from_path(path, title_, sizeof title_);
  }

  int32_t si = sys::settings::get_int("text.size");
  size_idx_ = si < 0 ? 0 : si >= NUM_TEXT_SIZES ? NUM_TEXT_SIZES - 1 : (int)si;
  justify_ = sys::settings::get_bool("text.justify");
  open_ = true;
  return Err::Ok;
}

// ---------------------------------------------------------------------------------------------- layout

void Session::layout_params(LayoutParams* p) {
  apply_geometry(*p, orient_);
  p->marginBottom += extra_bottom_;
  p->baseSizePx = TEXT_SIZES_PX[size_idx_];
  p->lineSpacingPct = roomy_ ? SPACING_ROOMY_PCT : SPACING_NORMAL_PCT;
  const char* lang = txt_ ? "" : book_.metadata().language;
  p->language = (lang && *lang) ? lang : "en";
  p->font = &chain_;
  p->defaultAlign = justify_ ? TextAlign::Justify : TextAlign::Left;
  // ponytail: no hyphenation and book CSS unused (plain flow), upgrade path: load hyph-en-us.fibh and
  // BookCatalog::stylesheet() once the reader is judged on device.
}

uint32_t Session::generation() const {
  LayoutParams p;
  const_cast<Session*>(this)->layout_params(&p);
  return freeink::book::layoutGenerationHash(p, FONT_FINGERPRINT ^ (mono_ ? 0x4D4F4E4Fu : 0u) ^ chain_.styleCoverage() ^
                                              (chain_.enabled() ? DEVA_FINGERPRINT : 0u));
}

void Session::set_layout(int size_idx, bool justify) {
  size_idx_ = size_idx < 0 ? 0 : size_idx >= NUM_TEXT_SIZES ? NUM_TEXT_SIZES - 1 : size_idx;
  justify_ = justify;
}

void Session::set_style(bool mono, bool roomy) {
  roomy_ = roomy;
  if (mono && !mono_set_.regular && !builtin_fonts_mono(&mono_set_)) mono = false;
  if (mono == mono_ || !open_) {
    mono_ = mono;
    return;
  }
  mono_ = mono;
  // The glyph arenas are rewound: nothing may hold a Page or glyph from before (pages are read again on demand).
  if (!init_fonts()) {
    mono_ = !mono;
    init_fonts();  // the other face loaded a moment ago, it loads again
  }
}

// ---------------------------------------------------------------------------------------------- chapters

Err Session::build_chapter(uint16_t spine, const char* name, uint32_t gen) {
  // Drop pages cached for this chapter under other layouts.
  Prune pr;
  snprintf(pr.prefix, sizeof pr.prefix, "s%04u-", (unsigned)spine);
  pr.keep = name;
  hal::fs::list(cache_.dir(), prune_cb, &pr);
  for (int i = 0; i < pr.n; i++) cache_.remove(pr.names[i]);

  index_.reset();
  scratch_.reset();
  writer_ = PageCacheWriter();
  if (!writer_.begin(cache_, name, gen, index_)) {
    SW_LOG("reader: cache write begin %s/%s failed", cache_.dir(), name);
    return Err::Io;
  }
  LayoutParams params;
  layout_params(&params);
  uint32_t pages = 0, chars = 0;
  BookStatus st;
  FeedSink sink(writer_);
  sys::watchdog::feed();
  sys::perf::Boost boost;  // chapter layout and pagination run at the boost clock until this function returns
  if (txt_) {
    st = ChapterLayout::layoutPlainText(src_, params, scratch_, sink, &pages, &chars);
  } else {
    const freeink::book::ManifestItem* item = book_.spineItem(spine);
    const ZipEntry* entry = item ? book_.zip().find(item->href) : nullptr;
    if (!entry) return Err::CannotOpen;
    st = ChapterLayout::layout(src_, book_.zip(), *entry, entry->name, params, scratch_, sink, &pages, &chars);
  }
  scratch_.reset();
  if (st != BookStatus::Ok) {
    SW_LOG("reader: chapter %u layout: %s (%lu pages)", (unsigned)spine, freeink::book::bookStatusName(st),
           (unsigned long)pages);
    cache_.abort_write();
    return map_status(st);
  }
  if (writer_.failed()) {
    SW_LOG("reader: cache write %s failed after %lu pages", name, (unsigned long)pages);
    cache_.abort_write();
    return Err::Io;
  }
  writer_.setTotalChars(chars);
  if (!writer_.finish()) {
    SW_LOG("reader: cache finish %s failed", name);
    cache_.abort_write();
    return Err::Io;
  }
  built_++;
  return Err::Ok;
}

Err Session::enter_chapter(uint16_t spine) {
  if (!open_ || spine >= spine_n_) return Err::Range;
  const uint32_t gen = generation();
  char name[32];
  if (!freeink::book::pageCacheName(spine, gen, name, sizeof name)) return Err::Io;
  if (cur_spine_ == (int)spine && !strcmp(name, cache_name_)) return Err::Ok;
  cur_spine_ = -1;
  index_.reset();
  reader_ = PageCacheReader();
  strcpy(cache_name_, name);
  BookStatus st = reader_.open(cache_, cache_name_, gen, index_);
  if (st != BookStatus::Ok && st != BookStatus::NotFound)
    SW_LOG("reader: cache %s open: %s, rebuilding", cache_name_, freeink::book::bookStatusName(st));
  if (st != BookStatus::Ok || reader_.isPartial()) {
    // Missing, stale (wrong generation) or damaged: rebuild. The app paints "Working..." first, but only for a
    // chapter big enough that its layout takes a noticeable time: a small chapter lays out faster than the extra
    // panel refresh (about 0.5 s) would take, so the frame would only add a refresh.
    const bool big = txt_ || !spine_size_ || spine_size_[spine] >= kWorkingFrameMinBytes;
    if (build_hook_ && big) build_hook_(build_hook_ctx_);
    Err e = build_chapter(spine, cache_name_, gen);
    if (e != Err::Ok) {
      SW_LOG("reader: chapter %u build failed: %s", (unsigned)spine, err_text(e));
      cache_name_[0] = 0;
      return e;
    }
    index_.reset();
    reader_ = PageCacheReader();
    st = reader_.open(cache_, cache_name_, gen, index_);
    if (st != BookStatus::Ok) {
      SW_LOG("reader: cache %s reopen after build: %s", cache_name_, freeink::book::bookStatusName(st));
      cache_name_[0] = 0;
      return st == BookStatus::OutOfMemory ? Err::NoMemory : Err::Io;
    }
  }
  cur_spine_ = spine;
  return Err::Ok;
}

uint32_t Session::chapter_pages(uint16_t spine, Err* err) {
  Err e = enter_chapter(spine);
  if (err) *err = e;
  return e == Err::Ok ? reader_.pageCount() : 0;
}

Err Session::page(PagePos at, freeink::book::Page* out) {
  Err e = enter_chapter(at.spine);
  if (e != Err::Ok) return e;
  if (at.page >= reader_.pageCount()) return Err::Range;
  scratch_.reset();
  BookStatus st = reader_.readPage(at.page, scratch_, out);
  if (st != BookStatus::Ok)
    SW_LOG("reader: page %u/%u of chapter %u (%s): %s", (unsigned)at.page, (unsigned)reader_.pageCount(),
           (unsigned)at.spine, cache_name_, freeink::book::bookStatusName(st));
  return st == BookStatus::Ok ? Err::Ok : (st == BookStatus::OutOfMemory ? Err::NoMemory : Err::Io);
}

Err Session::locate(Position p, PagePos* out) {
  Err e = enter_chapter(p.spine);
  if (e != Err::Ok) return e;
  uint32_t n = reader_.pageCount();
  out->spine = p.spine;
  out->page = n ? reader_.pageForChar(p.ch) : 0;
  if (n && out->page >= n) out->page = n - 1;
  return Err::Ok;
}

Err Session::position_of(PagePos at, Position* out) {
  Err e = enter_chapter(at.spine);
  if (e != Err::Ok) return e;
  if (at.page >= reader_.pageCount() && !(at.page == 0 && reader_.pageCount() == 0)) return Err::Range;
  out->spine = at.spine;
  out->ch = reader_.charStart(at.page);
  return Err::Ok;
}

// A chapter that fails to lay out stops the walk with its error. Before this rule, a failure in one chapter made
// next() try every later chapter, each with a "Working..." frame, until the task watchdog reset the device (on-device
// session 1, core dump: Session::next -> enter_chapter(23) -> working_frame).
bool Session::next(PagePos* at, Err* err) {
  if (err) *err = Err::Ok;
  Err e = Err::Ok;
  uint32_t n = chapter_pages(at->spine, &e);
  if (e != Err::Ok) {
    if (err) *err = e;
    return false;
  }
  if (at->page + 1 < n) {
    at->page++;
    return true;
  }
  for (uint16_t s = (uint16_t)(at->spine + 1); s < spine_n_; s++) {
    sys::watchdog::feed();
    const uint32_t m = chapter_pages(s, &e);
    if (e != Err::Ok) {
      if (err) *err = e;
      return false;
    }
    if (m > 0) {
      at->spine = s;
      at->page = 0;
      return true;
    }
  }
  return false;
}

bool Session::prev(PagePos* at, Err* err) {
  if (err) *err = Err::Ok;
  if (at->page > 0) {
    at->page--;
    return true;
  }
  for (int s = (int)at->spine - 1; s >= 0; s--) {
    sys::watchdog::feed();
    Err e = Err::Ok;
    const uint32_t n = chapter_pages((uint16_t)s, &e);
    if (e != Err::Ok) {
      if (err) *err = e;
      return false;
    }
    if (n > 0) {
      at->spine = (uint16_t)s;
      at->page = n - 1;
      return true;
    }
  }
  return false;
}

float Session::percent(PagePos at) {
  if (!open_ || total_size_ == 0 || at.spine >= spine_n_) return 0.f;
  float frac = 0.f;
  if (enter_chapter(at.spine) == Err::Ok && reader_.totalChars() > 0)
    frac = (float)reader_.charStart(at.page) / (float)reader_.totalChars();
  uint64_t before = 0;
  for (uint16_t i = 0; i < at.spine; i++) before += spine_size_[i];
  float p = ((float)before + frac * (float)spine_size_[at.spine]) * 100.f / (float)total_size_;
  return p > 100.f ? 100.f : p;
}

// ---------------------------------------------------------------------------------------------- TOC

bool Session::toc(uint16_t i, TocRow* out) const {
  if (!open_ || i >= toc_n_) return false;
  const freeink::book::TocEntry* e = book_.tocEntry(i);
  snprintf(out->title, sizeof out->title, "%s", e->title);
  out->spine = toc_spine_[i];
  out->depth = e->depth;
  out->has_fragment = e->fragment && *e->fragment;
  return true;
}

Err Session::toc_position(uint16_t i, Position* out) {
  if (!open_ || i >= toc_n_ || toc_spine_[i] == 0xFFFF) return Err::Range;
  const freeink::book::TocEntry* e = book_.tocEntry(i);
  out->spine = toc_spine_[i];
  out->ch = 0;
  if (e->fragment && *e->fragment) {
    Err er = enter_chapter(out->spine);
    if (er != Err::Ok) return er;
    uint32_t ch = 0;
    if (reader_.charForAnchor(ZipCatalog::hashPath(e->fragment), &ch)) out->ch = ch;
  }
  return Err::Ok;
}

const char* Session::chapter_title(uint16_t spine) const {
  const char* t = title_;
  for (uint16_t i = 0; open_ && i < toc_n_; i++) {
    if (toc_spine_[i] != 0xFFFF && toc_spine_[i] <= spine) t = book_.tocEntry(i)->title;
  }
  return t;
}

}  // namespace reader
