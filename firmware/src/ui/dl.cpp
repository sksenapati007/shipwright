#include "ui/dl.h"

#include <string.h>

#include "hal/power.h"

namespace ui {

bool DisplayList::bind(void* mem, size_t n) {
  if (!mem || n < ARENA_BYTES || ((uintptr_t)mem & (alignof(Entry) - 1))) return false;
  entries_ = (Entry*)mem;
  strings_ = (char*)mem + MAX_ENTRIES * sizeof(Entry);
  clear();
  return true;
}

bool DisplayList::alloc() {
  void* m = hal::power::psram_alloc(ARENA_BYTES);
  if (!m) return false;
  release();
  owned_ = m;
  return bind(m, ARENA_BYTES);
}

void DisplayList::release() {
  if (owned_) hal::power::psram_free_block(owned_);
  owned_ = nullptr;
  entries_ = nullptr;
  strings_ = nullptr;
  n_ = str_used_ = 0;
}

void DisplayList::clear() {
  n_ = 0;
  str_used_ = 0;
  overflow_ = false;
}

bool DisplayList::intern(const char* s, uint16_t* off) {
  if (!s) {
    *off = NO_STR;
    return true;
  }
  const size_t need = strlen(s) + 1;
  if (need > MAX_STRING_BYTES - str_used_) return false;
  memcpy(strings_ + str_used_, s, need);
  *off = (uint16_t)str_used_;
  str_used_ += need;
  return true;
}

bool DisplayList::add(Op op, uint8_t flags, uint16_t a, uint16_t b, const char* s0, const char* s1, const char* s2) {
  if (!entries_ || overflow_) return false;
  const size_t saved = str_used_;
  Entry e{op, flags, a, b, NO_STR, NO_STR, NO_STR};
  if (n_ >= MAX_ENTRIES || !intern(s0, &e.s0) || !intern(s1, &e.s1) || !intern(s2, &e.s2)) {
    str_used_ = saved;
    overflow_ = true;
    return false;
  }
  entries_[n_++] = e;
  return true;
}

bool DisplayList::heading(const char* t) { return add(Op::Heading, 0, 0, 0, t ? t : "", nullptr, nullptr); }
bool DisplayList::para(const char* t) { return add(Op::Para, 0, 0, 0, t ? t : "", nullptr, nullptr); }
bool DisplayList::note(const char* t) { return add(Op::Note, 0, 0, 0, t ? t : "", nullptr, nullptr); }
bool DisplayList::item(const char* label, bool sel, const char* value, const char* icon) {
  return add(Op::Item, sel ? F_SELECTED : 0, 0, 0, label ? label : "", value, icon);
}
bool DisplayList::divider() { return add(Op::Divider, 0, 0, 0, nullptr, nullptr, nullptr); }
bool DisplayList::space(int px) {
  if (px < 0 || px > (int)budget::SPACE_PX_MAX) return false;
  return add(Op::Space, 0, (uint16_t)px, 0, nullptr, nullptr, nullptr);
}
bool DisplayList::picture(const char* name) {
  if (!name || !*name) return false;
  return add(Op::Picture, 0, 0, 0, name, nullptr, nullptr);
}
bool DisplayList::qr(const char* text) {
  if (!text || !*text || strlen(text) > budget::QR_TEXT_MAX) return false;
  return add(Op::Qr, 0, 0, 0, text, nullptr, nullptr);
}
bool DisplayList::align(Align a) { return add(Op::Align, 0, (uint16_t)a, 0, nullptr, nullptr, nullptr); }
bool DisplayList::grid(int cols, int rows, const char* cells, const char* banner) {
  if (cols < 1 || rows < 1 || cols > budget::GRID_MAX_DIM || rows > budget::GRID_MAX_DIM || !cells) return false;
  if (strlen(cells) != (size_t)cols * (size_t)rows) return false;
  return add(Op::Grid, 0, (uint16_t)cols, (uint16_t)rows, cells, banner, nullptr);
}
bool DisplayList::hand(const char* const* cards, int n, const char* label) {
  if (!cards || n < 1 || n > 64) return false;
  // Cards are joined with single spaces into one arena string.
  char joined[64 * 5 + 1];
  size_t len = 0;
  for (int i = 0; i < n; i++) {
    const char* c = cards[i];
    const size_t cl = c ? strlen(c) : 0;
    if (cl < 2 || cl > 4 || strchr(c, ' ')) return false;
    if (len) joined[len++] = ' ';
    memcpy(joined + len, c, cl);
    len += cl;
  }
  joined[len] = 0;
  return add(Op::Hand, 0, (uint16_t)n, 0, joined, label, nullptr);
}
bool DisplayList::status(const char* t) { return add(Op::Status, 0, 0, 0, t ? t : "", nullptr, nullptr); }
bool DisplayList::footer(const char* t) { return add(Op::Footer, 0, 0, 0, t ? t : "", nullptr, nullptr); }

}  // namespace ui
