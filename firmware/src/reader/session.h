// Book session (plan 3A): one open book (EPUB or TXT) with its arenas, fonts, layout parameters, the
// paginate-on-demand page cache in /cache/books/<id8>/, and the position maths the reader and the browser use.
//
// Memory: the four reader arenas of budget.h (book / scratch / glyph cache / page index) are allocated from PSRAM
// on open() and freed on close(). The three reader TTFs are borrowed (flash-mapped on the device).
//
// Reading position is {spine, char}: a chapter character offset that addresses the same text at any text size and
// justification; pages are derived from it. Portable: no Arduino or IDF includes.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <BookCatalog.h>
#include <FreeInkBook.h>
#include <render/TtfFont.h>
#include <cache/PageCache.h>
#include <layout/ChapterLayout.h>

#include "budget.h"
#include "text/deva_chain.h"
#include "text/deva_font.h"
#include "reader/book_io.h"
#include "reader/pager.h"

namespace reader {

// Page geometry and text sizes come from pager.h (apply_geometry, TEXT_SIZES_PX): one source of truth.

enum class Err : uint8_t {
  Ok = 0,
  NoCard,       // card not mounted
  CannotOpen,   // missing, broken ZIP/OPF, empty book
  Encrypted,    // DRM container
  NoMemory,     // arena or PSRAM exhausted
  Io,           // card read/write failed
  NoFont,       // reader fonts unavailable
  Range,        // spine or page out of range, or no book open
};
// UI text for an error ("Cannot open book" for everything that is the book's fault).
const char* err_text(Err e);

// The three reader faces (TTF bytes, borrowed; must outlive the session).
struct FontSet {
  const uint8_t *regular = nullptr, *italic = nullptr, *bold = nullptr;
  uint32_t regular_n = 0, italic_n = 0, bold_n = 0;
};
// NotoSerif Regular/Italic/Bold. Device: the embedded flash copies (platformio.ini embed_files; false until they
// are linked in). Host: read once from <SHIPWRIGHT_FONT_DIR or "assets/fonts">/subset/*.ttf, kept for the run.
bool builtin_fonts(FontSet* out);
// The "Mono" reader face: embedded JetBrains Mono Regular/Bold (platformio.ini embed_files; host: <fonts>/JetBrainsMono/).
// There is no mono italic: the italic slot reuses Regular. ponytail: no mono italic, upgrade path: vendor the Italic TTF.
bool builtin_fonts_mono(FontSet* out);
// Noto Serif Devanagari Regular/Bold (subset U+0900-097F), for Hindi book text (text/deva.h). There is no italic: the
// italic slot is unused. Device: embedded like the others (platformio.ini embed_files; false until linked in, and then
// Hindi text shows no glyphs but everything else is unchanged). Host: <fonts>/subset/NotoSerifDevanagari-*.ttf.
bool builtin_fonts_deva(FontSet* out);

// Arena sizes; default is budget.h (tests shrink them to force exhaustion).
struct Sizes {
  size_t book = budget::READER_BOOK_ARENA;
  size_t scratch = budget::READER_SCRATCH_ARENA;
  size_t glyph = budget::READER_GLYPH_CACHE;
  size_t index = budget::READER_PAGE_INDEX_ARENA;
};

struct Position {
  uint16_t spine = 0;
  uint32_t ch = 0;  // chapter character offset
};
struct PagePos {
  uint16_t spine = 0;
  uint32_t page = 0;  // page within the chapter
};
struct TocRow {
  char title[96];
  uint16_t spine;
  uint8_t depth;
  bool has_fragment;
};

class Session {
 public:
  ~Session() { close(); }

  // Opens an EPUB or a .txt (by extension). Settings text.size / text.justify select the layout. `fonts` null
  // means builtin_fonts(). On any error nothing stays allocated.
  Err open(const char* path, const FontSet* fonts = nullptr, const Sizes* sizes = nullptr);
  void close();
  bool is_open() const { return open_; }
  bool is_text() const { return txt_; }

  const char* path() const { return path_; }
  const char* id8() const { return id8_; }
  const char* title() const { return title_; }
  const char* author() const { return author_; }
  uint16_t spine_count() const { return spine_n_; }

  // Cover image entry (container href), or nullptr.
  const char* cover_href() const { return cover_; }

  // ---- table of contents (EPUB only; a TXT has none) ----
  uint16_t toc_count() const { return toc_n_; }
  bool toc(uint16_t i, TocRow* out) const;
  // Position of a TOC entry (resolves an anchor fragment by laying out its chapter).
  Err toc_position(uint16_t i, Position* out);
  // Title of the TOC entry covering `spine` (last entry at or before it), else the book title.
  const char* chapter_title(uint16_t spine) const;

  // ---- layout ----
  int size_index() const { return size_idx_; }
  bool justify() const { return justify_; }
  // Changes the text size (0..3) and/or justification. Cached pages of the old layout are left on the card (a
  // different generation name) and pruned when the chapter is rebuilt. Positions stay valid.
  void set_layout(int size_idx, bool justify);
  // Reader face and line spacing (settings reader.font = "mono"|"serif", reader.spacing = "roomy"|"normal", read at
  // open()). Mono switches the TTFs; Roomy sets the line-height multiplier. Same cache/position rules as set_layout.
  bool mono() const { return mono_; }
  bool roomy() const { return roomy_; }
  void set_style(bool mono, bool roomy);
  // Reading orientation (setting reader.orientation, read at open(); default portrait). Part of the geometry, so of the
  // layout generation: a change paginates again, and {spine, char} positions stay valid (locate() finds the page that
  // holds the same character). The caller draws with reader::render(..., orientation()).
  Orient orientation() const { return orient_; }
  void set_orientation(Orient o) { orient_ = o; }
  // Extra pixels reserved above the hint bar (the browser's "cached" status line), added to the bottom margin. Kept
  // across close()/open(); part of the layout generation, so a changed value paginates the chapter again. Set it
  // before open() (or before the next page()/locate()): positions stay valid.
  void set_bottom_margin(int px) { extra_bottom_ = px < 0 ? 0 : px; }
  int bottom_margin() const { return extra_bottom_; }

  // ---- pages ----
  // Paginates the chapter on demand (blocking), or reuses the cache. 0 pages with `err` set on failure.
  uint32_t chapter_pages(uint16_t spine, Err* err = nullptr);
  // Reads one page; the Page (and its text) lives in scratch() until the next call that uses scratch.
  Err page(PagePos at, freeink::book::Page* out);
  // Position <-> page. locate() paginates the position's chapter.
  Err locate(Position p, PagePos* out);
  Err position_of(PagePos at, Position* out);
  // Next/previous page across chapter boundaries. False at the end/start of the book, or on error: then `err` (when
  // given) is set and the walk stops at the chapter that failed. Empty chapters are skipped.
  bool next(PagePos* at, Err* err = nullptr);
  bool prev(PagePos* at, Err* err = nullptr);
  // Whole-book progress 0..100 from uncompressed chapter sizes and the page's character offset.
  float percent(PagePos at);

  // ---- for the renderer (3B) ----
  freeink::book::FontChain& fonts() { return chain_; }
  freeink::book::BookSource& source() { return src_; }
  const freeink::book::ZipCatalog* zip() const { return txt_ ? nullptr : &book_.zip(); }
  freeink::font::Arena& scratch() { return scratch_; }

  // Called right before a chapter is paginated (cache miss), so the app can paint a "Working..." frame.
  void set_build_hook(void (*fn)(void*), void* ctx) {
    build_hook_ = fn;
    build_hook_ctx_ = ctx;
  }

  // ---- diagnostics (tests) ----
  uint32_t chapters_built() const { return built_; }
  size_t arena_bytes_allocated() const { return alloc_total_; }

 private:
  Err enter_chapter(uint16_t spine);
  Err build_chapter(uint16_t spine, const char* name, uint32_t gen);
  void free_arenas();
  uint32_t generation() const;
  void layout_params(freeink::book::LayoutParams* p);

  Orient orient_ = Orient::Portrait;
  bool open_ = false, txt_ = false, justify_ = true, mono_ = false, roomy_ = false;
  FontSet serif_, mono_set_;
  bool init_fonts();
  int size_idx_ = 1;
  int extra_bottom_ = 0;
  char path_[128] = "";
  char id8_[9] = "";
  char title_[96] = "";
  char author_[64] = "";
  const char* cover_ = nullptr;

  FsBookSource src_;
  FsCacheStorage cache_;
  freeink::book::Book book_;
  freeink::font::Arena book_arena_, scratch_, index_;
  freeink::font::Arena glyph_[5];  // Latin regular/italic/bold, Devanagari regular/bold
  void* blocks_[4] = {};  // PSRAM blocks: book, scratch, glyph cache (split over the 5 faces), page index
  size_t alloc_total_ = 0;
  freeink::font::TtfFont ttf_[3];
  deva::Face deva_[2];
  deva::Chain chain_;
  FontSet deva_set_;

  uint16_t spine_n_ = 0;
  uint32_t* spine_size_ = nullptr;  // uncompressed bytes per spine item (book arena)
  // Chapters smaller than this (uncompressed) are laid out without the "Working..." frame.
  static constexpr uint32_t kWorkingFrameMinBytes = 32 * 1024;
  uint64_t total_size_ = 0;
  uint16_t toc_n_ = 0;
  uint16_t* toc_spine_ = nullptr;   // spine index per TOC entry, 0xFFFF = not a spine item

  // current chapter (page index in the `index_` arena)
  int cur_spine_ = -1;
  freeink::book::PageCacheReader reader_;
  char cache_name_[32] = "";
  freeink::book::PageCacheWriter writer_;  // only used while building; kept as a member for its arena chunks
  uint32_t built_ = 0;
  void (*build_hook_)(void*) = nullptr;
  void* build_hook_ctx_ = nullptr;
};

}  // namespace reader
