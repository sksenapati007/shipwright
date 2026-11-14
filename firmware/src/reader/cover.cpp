#include <climits>

#include "reader/cover.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include <epub/ImageProbe.h>

#include "budget.h"
#include "gfx/target.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "reader/pager.h"
#include "reader/session.h"
#include "sys/fsutil.h"
#include "sys/perf.h"
#include "sys/watchdog.h"

namespace reader {
namespace cover {
namespace {

// Draws the cover through the reader's image path into the framebuffer and crops it into `*sbm`. The framebuffer is
// scratch space for this call; the caller draws its screen afterwards.
bool build_cover(Session& s, const char* id8) {
  const char* href = s.cover_href();
  if (!href || !s.zip()) return false;
  const freeink::book::ZipEntry* ze = s.zip()->find(href);
  if (!ze) return false;
  freeink::book::ImageInfo info;
  const size_t mark = s.scratch().mark();
  const freeink::book::BookStatus st = freeink::book::probeImage(s.source(), *ze, s.scratch(), &info);
  s.scratch().release(mark);
  if (st != freeink::book::BookStatus::Ok || info.width == 0 || info.height == 0) return false;
  int w = kW, h = (int)((long)info.height * w / info.width);
  if (h > kH) {
    h = kH;
    w = (int)((long)info.width * h / info.height);
  }
  if (w < 8 || h < 8) return false;
  const int x = 0, y = 0;
  freeink::book::PageImage pi{href, (int16_t)x, (int16_t)y, (uint16_t)w, (uint16_t)h};
  freeink::book::Page page{};
  page.images = &pi;
  page.imageCount = 1;
  ::reader::Source src{&s.source(), s.zip(), &s.scratch()};
  ::reader::render(hal::display::fb(), page, s.fonts(), src, nullptr, ::reader::Orient::Portrait);
  const int stride = (w + 7) / 8;
  const size_t sbm_n = gfx::sbm_size(w, h);
  uint8_t* logical = static_cast<uint8_t*>(hal::power::psram_alloc(gfx::LOGICAL_STRIDE * gfx::H));
  uint8_t* crop = static_cast<uint8_t*>(hal::power::psram_alloc(sbm_n + (size_t)stride * h));
  bool ok = false;
  if (logical && crop) {
    gfx::to_logical(hal::display::fb(), logical);
    uint8_t* rows = crop + sbm_n;
    memset(rows, 0, (size_t)stride * h);
    for (int yy = 0; yy < h; yy++)
      for (int xx = 0; xx < w; xx++) {
        const int sx = x + xx, sy = y + yy;
        if (logical[sy * gfx::LOGICAL_STRIDE + sx / 8] & (0x80 >> (sx & 7))) rows[yy * stride + xx / 8] |= (uint8_t)(0x80 >> (xx & 7));
      }
    const size_t n = gfx::sbm_encode(rows, w, h, crop, sbm_n);
    char path[64];
    cover_path(id8, path, sizeof path);
    ok = n && sys::fsutil::write_atomic(path, crop, n);
  }
  if (logical) hal::power::psram_free_block(logical);
  if (crop) hal::power::psram_free_block(crop);
  return ok;
}

std::string toc_text(Session& s) {
  std::string t;
  TocRow r;
  const uint16_t n = s.toc_count() < kTocRows ? s.toc_count() : (uint16_t)kTocRows;
  for (uint16_t i = 0; i < n; i++) {
    if (!s.toc(i, &r) || r.spine == 0xFFFF || !r.title[0]) continue;
    char line[16];
    snprintf(line, sizeof line, "%u\t", (unsigned)r.spine);
    t += line;
    for (const char* p = r.title; *p; p++) t += (*p == '\t' || *p == '\n' || *p == '\r') ? ' ' : *p;
    t += '\n';
  }
  if (t.empty()) t = "#\n";
  return t;
}

}  // namespace

void cover_path(const char* id8, char* out, size_t cap) { snprintf(out, cap, "/cache/books/%s/cover.sbm", id8); }
void toc_path(const char* id8, char* out, size_t cap) { snprintf(out, cap, "/cache/books/%s/toc.txt", id8); }

bool prepared(const char* id8) {
  if (!hal::fs::mounted() || !id8) return false;
  char p[64];
  toc_path(id8, p, sizeof p);
  return hal::fs::exists(p);
}

bool ensure(const char* book_path, const char* id8) {
  if (!hal::fs::mounted() || !book_path || !id8 || !sys::fsutil::path_ok(book_path)) return false;
  if (prepared(id8)) return true;
  if (hal::power::psram_free() < budget::READER_BOOK_ARENA + budget::READER_SCRATCH_ARENA + budget::READER_GLYPH_CACHE +
                                     budget::READER_PAGE_INDEX_ARENA + budget::READER_TEXT_SCRATCH + budget::PSRAM_FREE_FLOOR)
    return false;
  sys::perf::Boost boost;  // the image decode runs at the boost clock until this function returns
  sys::watchdog::feed();
  void* mem = hal::power::psram_alloc(sizeof(Session));
  if (!mem) return false;
  Session* s = new (mem) Session();
  bool ok = false;
  if (s->open(book_path) == Err::Ok) {
    build_cover(*s, id8);  // no cover (or a broken one) is not a failure: the screen shows a placeholder
    sys::watchdog::feed();
    const std::string toc = toc_text(*s);
    char tp[64];
    toc_path(id8, tp, sizeof tp);
    ok = sys::fsutil::write_atomic(tp, toc.data(), toc.size());
  }
  s->~Session();
  hal::power::psram_free_block(mem);
  return ok;
}

bool load(const char* id8, std::string& buf, gfx::Sbm* out) {
  if (!hal::fs::mounted() || !id8) return false;
  char p[64];
  cover_path(id8, p, sizeof p);
  return sys::fsutil::read_file(p, buf, 1u << 18) &&
         gfx::sbm_parse(reinterpret_cast<const uint8_t*>(buf.data()), buf.size(), out) && out->w <= kW && out->h <= kH;
}

bool chapter_title(const char* id8, int spine, char* out, size_t cap) {
  if (!hal::fs::mounted() || !id8 || cap == 0) return false;
  char p[64];
  toc_path(id8, p, sizeof p);
  std::string t;
  if (!sys::fsutil::read_file(p, t, 64u * 1024)) return false;
  bool found = false;
  for (size_t i = 0; i < t.size();) {
    size_t e = t.find('\n', i);
    if (e == std::string::npos) e = t.size();
    const char* line = t.c_str() + i;
    char* tab = nullptr;
    const long sp = strtol(line, &tab, 10);
    if (tab && tab > line && *tab == '\t' && sp <= spine) {
      const size_t n = e - (size_t)(tab + 1 - t.c_str());
      const size_t m = n < cap - 1 ? n : cap - 1;
      memcpy(out, tab + 1, m);
      out[m] = 0;
      found = true;
    }
    i = e + 1;
  }
  return found;
}

}  // namespace cover
}  // namespace reader
