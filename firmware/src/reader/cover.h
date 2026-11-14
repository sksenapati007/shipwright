// Book cover and chapter-title cache for the Now Reading screen (Phase 8.5 N1).
//   /cache/books/<id8>/cover.sbm  the EPUB cover image, scaled to fit kW x kH and dithered to 1 bit (Floyd-Steinberg, done by
//                                 the FreeInkBook image decoders inside reader::render). Absent when the book has none.
//   /cache/books/<id8>/toc.txt    "<spine>\t<title>\n" per table-of-contents row (at most kTocRows). Written together with
//                                 the cover, so its existence means "this book was prepared"; a book without a TOC (TXT)
//                                 gets a single "#" line.
// ensure() opens the book once (a reader::Session in PSRAM, under perf::Boost), so it is the only expensive call here;
// everything else reads the small cache files. The cache lives under /cache and may be deleted at any time: the screen
// falls back to a placeholder card and the book title.
// Portable: hal/*, sys/*, reader/*, gfx/*.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

#include "gfx/sbm.h"

namespace reader {
namespace cover {

constexpr int kW = 250, kH = 370;  // the cover box on the Now Reading screen
constexpr int kTocRows = 400;      // TOC rows cached per book

// Card paths of the cache files for a book id (id8 as sys::fsutil::id8 makes it).
void cover_path(const char* id8, char* out, size_t cap);
void toc_path(const char* id8, char* out, size_t cap);
// True when ensure() already ran for this book (toc.txt exists).
bool prepared(const char* id8);
// Builds both cache files from the book at `book_path` unless prepared. True when the cache exists afterwards (with or
// without a cover). False when the card is missing, the book cannot be opened or PSRAM is short (nothing is cached then,
// so a later call tries again).
bool ensure(const char* book_path, const char* id8);
// Reads cover.sbm into `buf` (kept alive by the caller) and parses it. False when there is no usable cover.
bool load(const char* id8, std::string& buf, gfx::Sbm* out);
// Title of the TOC row covering `spine` (the last row at or before it) into out; false when there is no cache or no row.
bool chapter_title(const char* id8, int spine, char* out, size_t cap);

}  // namespace cover
}  // namespace reader
