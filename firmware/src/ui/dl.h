// Display list (plan 2.4, 3.1): the single rendering path for C++ screens and ships. A screen (or a ship's
// ship.render(ui)) appends flow-layout entries; ui/dl_render draws them. Limits come from budget.h: 256 entries and
// 32 KB of strings per frame, both held in one fixed arena (budget::UI_DISPLAY_LIST_ARENA, PSRAM on device).
// Portable: no Arduino or SDK hardware includes.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "budget.h"

namespace ui {

enum class Op : uint8_t { Heading, Para, Note, Item, Divider, Space, Picture, Qr, Align, Grid, Hand, Status, Footer };
enum class Align : uint8_t { Left = 0, Center = 1 };

constexpr uint16_t NO_STR = 0xFFFF;
constexpr uint8_t F_SELECTED = 1;

struct Entry {
  Op op;
  uint8_t flags;
  uint16_t a, b;          // Space: px. Grid: cols, rows. Hand: card count. Align: Align value
  uint16_t s0, s1, s2;    // string offsets into the arena (NO_STR = none)
};
static_assert(sizeof(Entry) == 12, "entries stay 12 bytes");

class DisplayList {
 public:
  static constexpr size_t MAX_ENTRIES = budget::DL_MAX_ENTRIES;
  static constexpr size_t MAX_STRING_BYTES = budget::DL_MAX_STRING_BYTES;  // each string counts its NUL
  static constexpr size_t ARENA_BYTES = MAX_ENTRIES * sizeof(Entry) + MAX_STRING_BYTES;
  static_assert(ARENA_BYTES <= budget::UI_DISPLAY_LIST_ARENA, "display list fits its arena");

  // Binds caller memory of at least ARENA_BYTES (aligned for Entry). False when too small.
  bool bind(void* mem, size_t n);
  // Allocates the arena with hal::power::psram_alloc(); false on failure. Freed by release().
  bool alloc();
  void release();

  void clear();  // empties the list and clears the overflow latch

  // Every adder returns false when the frame would exceed 256 entries or 32 KB of strings (and then latches
  // overflowed(): the frame is invalid until clear()), or when an argument is out of range (nothing is added).
  bool heading(const char* text);
  bool para(const char* text);
  bool note(const char* text);
  bool item(const char* label, bool selected = false, const char* value = nullptr, const char* icon = nullptr);
  bool divider();
  bool space(int px);                       // 0..budget::SPACE_PX_MAX
  bool picture(const char* name);
  bool qr(const char* text);                // 1..budget::QR_TEXT_MAX bytes
  bool align(Align a);                      // for the entries that follow
  bool grid(int cols, int rows, const char* cells, const char* banner = nullptr);  // 1..32 each; strlen(cells)==cols*rows
  bool hand(const char* const* cards, int n, const char* label = nullptr);         // cards like "AS" "10H" "??"
  bool status(const char* text);
  bool footer(const char* text);

  size_t count() const { return n_; }
  size_t string_bytes() const { return str_used_; }
  bool overflowed() const { return overflow_; }
  const Entry& at(size_t i) const { return entries_[i]; }
  const char* str(uint16_t off) const { return off == NO_STR ? nullptr : strings_ + off; }

 private:
  bool add(Op op, uint8_t flags, uint16_t a, uint16_t b, const char* s0, const char* s1, const char* s2);
  bool intern(const char* s, uint16_t* off);

  Entry* entries_ = nullptr;
  char* strings_ = nullptr;
  void* owned_ = nullptr;
  size_t n_ = 0;
  size_t str_used_ = 0;
  bool overflow_ = false;
};

}  // namespace ui
