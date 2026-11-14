#include "reader/notes.h"

#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "budget.h"
#include "gfx/target.h"
#include "hal/power.h"
#include "reader/pager.h"
#include "sys/fsutil.h"

// Arduino.h defines a function-like macro word(); Selector::word() must not be expanded by it on the device build.
#ifdef word
#undef word
#endif

namespace reader {
namespace notes {

using freeink::book::FontChain;
using freeink::book::Page;

namespace {

static_assert((size_t)MAX_NOTES * sizeof(Note) <= budget::NOTES_TABLE_BYTES, "note table exceeds budget::NOTES_TABLE_BYTES");

Note* g_n = nullptr;
int g_count = 0, g_cap = 0;
bool g_open = false;
char g_id[9] = "";
char g_title[96] = "";
char g_store[40] = "";
char g_export[40] = "";
uint16_t g_view_spine = 0;

bool id_ok(const char* id) {
  if (!id) return false;
  for (int i = 0; i < 8; i++)
    if (!((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f'))) return false;
  return id[8] == 0;
}

// Copies at most cap - 1 bytes of `s`, never cutting a UTF-8 sequence.
void copy_cut(char* dst, size_t cap, const char* s) {
  size_t n = strlen(s);
  if (n > cap - 1) {
    n = cap - 1;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;  // s[n] is a continuation byte: back up to a lead byte
  }
  memcpy(dst, s, n);
  dst[n] = 0;
}

bool less(const Note& a, uint16_t sp, uint32_t cs, uint32_t ce) {
  if (a.spine != sp) return a.spine < sp;
  if (a.cs != cs) return a.cs < cs;
  return a.ce < ce;
}

bool grow() {
  if (g_count < g_cap) return true;
  int nc = g_cap + 32;
  if (nc > MAX_NOTES) nc = MAX_NOTES;
  if (nc <= g_cap) return false;
  Note* nb = (Note*)hal::power::psram_alloc((size_t)nc * sizeof(Note));
  if (!nb) return false;
  if (g_n) {
    memcpy(nb, g_n, (size_t)g_count * sizeof(Note));
    hal::power::psram_free_block(g_n);
  }
  g_n = nb;
  g_cap = nc;
  return true;
}

// ---- JSON out ----
void esc(std::string& out, const char* s) {
  for (; *s; s++) {
    const unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c == '\n') {
      out += "\\n";
    } else if (c < 0x20 || c == 0x7F) {
      char b[8];
      snprintf(b, sizeof b, "\\u%04x", c);
      out += b;
    } else {
      out += (char)c;
    }
  }
}

bool save() {
  if (!g_open) return false;
  std::string out = "{\"v\":1,\"notes\":[\n";
  for (int i = 0; i < g_count; i++) {
    const Note& n = g_n[i];
    char head[96];
    snprintf(head, sizeof head, "{\"s\":%u,\"a\":%u,\"b\":%u,\"c\":%lld,\"t\":\"", (unsigned)n.spine, (unsigned)n.cs,
             (unsigned)n.ce, (long long)n.created);
    out += head;
    esc(out, n.text);
    out += "\",\"n\":\"";
    esc(out, n.note);
    out += i + 1 < g_count ? "\"},\n" : "\"}\n";
  }
  out += "]}\n";
  return sys::fsutil::write_atomic(g_store, out.data(), out.size());
}

// ---- JSON in: one flat object per line ----
void put_utf8(char* dst, size_t cap, size_t* n, uint32_t cp) {
  char b[4];
  int k = 0;
  if (cp < 0x80) b[k++] = (char)cp;
  else if (cp < 0x800) { b[k++] = (char)(0xC0 | (cp >> 6)); b[k++] = (char)(0x80 | (cp & 0x3F)); }
  else { b[k++] = (char)(0xE0 | (cp >> 12)); b[k++] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[k++] = (char)(0x80 | (cp & 0x3F)); }
  if (*n + (size_t)k >= cap) return;
  for (int i = 0; i < k; i++) dst[(*n)++] = b[i];
}

// Parses a JSON string starting after its opening quote; returns the pointer after the closing quote, nullptr on error.
const char* parse_str(const char* p, const char* end, char* dst, size_t cap) {
  size_t n = 0;
  while (p < end && *p != '"') {
    if (*p == '\\' && p + 1 < end) {
      p++;
      switch (*p) {
        case 'n': if (n + 1 < cap) dst[n++] = '\n'; break;
        case 't': if (n + 1 < cap) dst[n++] = '\t'; break;
        case 'r': case 'b': case 'f': if (n + 1 < cap) dst[n++] = ' '; break;
        case 'u': {
          if (p + 4 >= end) return nullptr;
          uint32_t cp = 0;
          for (int i = 1; i <= 4; i++) {
            const char c = p[i];
            cp <<= 4;
            if (c >= '0' && c <= '9') cp |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') cp |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') cp |= (uint32_t)(c - 'A' + 10);
            else return nullptr;
          }
          p += 4;
          put_utf8(dst, cap, &n, cp);
          break;
        }
        default: if (n + 1 < cap) dst[n++] = *p; break;
      }
      p++;
    } else {
      if (n + 1 < cap) dst[n++] = *p;
      p++;
    }
  }
  if (p >= end) return nullptr;
  dst[n] = 0;
  // A cut may have split a UTF-8 sequence: trim a dangling lead byte.
  size_t k = n;
  while (k > 0 && ((unsigned char)dst[k - 1] & 0xC0) == 0x80) k--;
  if (k > 0 && (unsigned char)dst[k - 1] >= 0xC0) {
    const unsigned char lead = (unsigned char)dst[k - 1];
    const size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
    if (n - (k - 1) < need) dst[k - 1] = 0;
  }
  return p + 1;
}

bool parse_line(const char* line, size_t len, Note* out) {
  const char* p = line;
  const char* end = line + len;
  while (p < end && (*p == ' ' || *p == '\t')) p++;
  if (p >= end || *p != '{') return false;
  p++;
  memset(out, 0, sizeof *out);
  bool has_s = false, has_a = false, has_b = false;
  while (p < end) {
    while (p < end && (*p == ' ' || *p == ',')) p++;
    if (p >= end || *p == '}') break;
    if (*p != '"') return false;
    p++;
    char key[8];
    p = parse_str(p, end, key, sizeof key);
    if (!p) return false;
    while (p < end && *p == ' ') p++;
    if (p >= end || *p != ':') return false;
    p++;
    while (p < end && *p == ' ') p++;
    if (p >= end) return false;
    if (*p == '"') {
      p++;
      if (!strcmp(key, "t")) p = parse_str(p, end, out->text, sizeof out->text);
      else if (!strcmp(key, "n")) p = parse_str(p, end, out->note, sizeof out->note);
      else {
        char skip[8];
        p = parse_str(p, end, skip, sizeof skip);
      }
      if (!p) return false;
    } else {
      char* ep = nullptr;
      const long long v = strtoll(p, &ep, 10);
      if (ep == p) return false;
      p = ep;
      if (!strcmp(key, "s")) { out->spine = (uint16_t)v; has_s = true; }
      else if (!strcmp(key, "a")) { out->cs = (uint32_t)v; has_a = true; }
      else if (!strcmp(key, "b")) { out->ce = (uint32_t)v; has_b = true; }
      else if (!strcmp(key, "c")) out->created = v;
    }
  }
  return has_s && has_a && has_b && out->ce > out->cs && out->text[0];
}

void load() {
  std::string data;
  if (!sys::fsutil::read_file(g_store, data, 1u << 20)) return;
  size_t i = 0;
  while (i < data.size() && g_count < MAX_NOTES) {
    size_t e = data.find('\n', i);
    if (e == std::string::npos) e = data.size();
    Note n;
    if (parse_line(data.data() + i, e - i, &n) && grow()) {
      // insertion keeps the table sorted whatever order the file had
      int at = g_count;
      while (at > 0 && less(n, g_n[at - 1].spine, g_n[at - 1].cs, g_n[at - 1].ce)) at--;
      memmove(&g_n[at + 1], &g_n[at], (size_t)(g_count - at) * sizeof(Note));
      g_n[at] = n;
      g_count++;
    }
    i = e + 1;
  }
}

void overlay_fn(uint8_t* fb, const Page& page, FontChain& fonts, Orient o) {
  if (is_landscape(o)) return;  // ponytail in notes.h
  draw_underlines(fb, page, fonts, g_view_spine);
}

void put_black(uint8_t* fb, int x, int y) {
  if (x < 0 || y < 0 || x >= gfx::W || y >= gfx::H) return;
  int nx, ny;
  if (!gfx::to_native(x, y, board::UI_ORIENTATION, &nx, &ny)) return;
  fb[ny * gfx::NATIVE_STRIDE + (nx >> 3)] &= (uint8_t)~(0x80u >> (nx & 7));
}

}  // namespace

bool open(const char* id, const char* title) {
  if (!id_ok(id)) return false;
  if (g_open && !strcmp(id, g_id)) {
    if (title) copy_cut(g_title, sizeof g_title, title);
    return true;
  }
  close();
  memcpy(g_id, id, 9);
  copy_cut(g_title, sizeof g_title, title ? title : "");
  snprintf(g_store, sizeof g_store, "/data/books/%s/notes.json", g_id);
  snprintf(g_export, sizeof g_export, "/data/books/%s/notes.md", g_id);
  g_count = 0;
  g_open = true;
  if (!grow()) {  // no PSRAM at all: refuse rather than lose notes silently
    close();
    return false;
  }
  load();
  set_overlay(overlay_fn);
  return true;
}

void close() {
  if (g_n) hal::power::psram_free_block(g_n);
  g_n = nullptr;
  g_count = g_cap = 0;
  g_open = false;
  g_id[0] = g_title[0] = g_store[0] = g_export[0] = 0;
  set_overlay(nullptr);
}

bool is_open() { return g_open; }
const char* id8() { return g_id; }
const char* title() { return g_title; }
const char* export_path() { return g_export; }
const char* store_path() { return g_store; }
int count() { return g_count; }
const Note* at(int i) { return i >= 0 && i < g_count ? &g_n[i] : nullptr; }

AddResult add(const select::Range& r, const char* note, int64_t created) {
  if (!g_open || !r.valid || r.char_end <= r.char_start || !r.text[0]) return AddResult::Invalid;
  if (!note) note = "";
  for (int i = 0; i < g_count; i++) {
    if (g_n[i].spine == r.spine && g_n[i].cs == r.char_start && g_n[i].ce == r.char_end) {
      copy_cut(g_n[i].note, sizeof g_n[i].note, note);
      return save() ? AddResult::Updated : AddResult::WriteFailed;
    }
  }
  if (g_count >= MAX_NOTES) return AddResult::Full;
  if (!grow()) return AddResult::NoMemory;
  Note n;
  memset(&n, 0, sizeof n);
  n.spine = r.spine;
  n.cs = r.char_start;
  n.ce = r.char_end;
  n.created = created;
  copy_cut(n.text, sizeof n.text, r.text);
  copy_cut(n.note, sizeof n.note, note);
  int at = g_count;
  while (at > 0 && less(n, g_n[at - 1].spine, g_n[at - 1].cs, g_n[at - 1].ce)) at--;
  memmove(&g_n[at + 1], &g_n[at], (size_t)(g_count - at) * sizeof(Note));
  g_n[at] = n;
  g_count++;
  return save() ? AddResult::Added : AddResult::WriteFailed;
}

bool set_note(int i, const char* note) {
  if (i < 0 || i >= g_count) return false;
  copy_cut(g_n[i].note, sizeof g_n[i].note, note ? note : "");
  return save();
}

bool remove(int i) {
  if (i < 0 || i >= g_count) return false;
  memmove(&g_n[i], &g_n[i + 1], (size_t)(g_count - i - 1) * sizeof(Note));
  g_count--;
  return save();
}

std::string markdown(ChapterTitleFn chapter_title) {
  std::string out = "# ";
  out += g_title[0] ? g_title : "Untitled book";
  out += "\n\n";
  char line[64];
  snprintf(line, sizeof line, "%d highlight%s and note%s\n", g_count, g_count == 1 ? "" : "s", g_count == 1 ? "" : "s");
  out += line;
  int last_spine = -1;
  for (int i = 0; i < g_count; i++) {
    const Note& n = g_n[i];
    if ((int)n.spine != last_spine) {
      last_spine = n.spine;
      const char* ct = chapter_title ? chapter_title(n.spine) : nullptr;
      if (ct && ct[0]) {
        out += "\n## ";
        out += ct;
        out += "\n";
      }
    }
    out += "\n> ";
    for (const char* c = n.text; *c; c++) out += (*c == '\n') ? ' ' : *c;
    out += "\n";
    if (n.note[0]) {
      out += "\n**Note:** ";
      for (const char* c = n.note; *c; c++) out += (*c == '\n') ? ' ' : *c;
      out += "\n";
    }
  }
  return out;
}

bool export_markdown(ChapterTitleFn chapter_title) {
  if (!g_open) return false;
  const std::string md = markdown(chapter_title);
  return sys::fsutil::write_atomic(g_export, md.data(), md.size());
}

void set_view_spine(uint16_t spine) { g_view_spine = spine; }

int draw_underlines(uint8_t* fb, const Page& page, FontChain& fonts, uint16_t spine) {
  if (!g_open || !fb || page.runCount == 0) return 0;
  // Cheap test first: is any highlight of this chapter near this page? (a page holds well under 4000 characters)
  bool any = false;
  for (int i = 0; i < g_count && !any; i++)
    any = g_n[i].spine == spine && g_n[i].ce > page.charStart && g_n[i].cs < page.charStart + 4000;
  if (!any) return 0;
  select::Selector s;
  if (!s.begin(page, fonts, spine)) return 0;
  int segs = 0;
  const int cnt = s.count();
  auto hit = [&](const select::Word& w) {
    for (int i = 0; i < g_count; i++)
      if (g_n[i].spine == spine && w.cs < g_n[i].ce && w.ce > g_n[i].cs) return true;
    return false;
  };
  int i = 0;
  while (i < cnt) {
    const select::Word* w = s.word(i);
    if (!hit(*w)) {
      i++;
      continue;
    }
    // a run of highlighted words on one line becomes one segment (the spaces between them are underlined too)
    int j = i;
    while (j + 1 < cnt && s.word(j + 1)->line == w->line && hit(*s.word(j + 1))) j++;
    int bot = w->y + w->h;
    for (int k = i; k <= j; k++)
      if (s.word(k)->y + s.word(k)->h > bot) bot = s.word(k)->y + s.word(k)->h;
    const int x0 = w->x, x1 = s.word(j)->x + s.word(j)->w;
    for (int x = x0; x < x1; x++) put_black(fb, x, bot - 1);
    segs++;
    i = j + 1;
  }
  return segs;
}

}  // namespace notes
}  // namespace reader
