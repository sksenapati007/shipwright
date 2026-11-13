// Screen stack (plan 2.4): a screen is a table of callbacks; the stack is fixed at 6. Exactly one screen is live
// (the top). push() leaves the old top before entering the new one, pop() leaves the popped screen and re-enters the
// one it uncovers. Portable.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "input/keys.h"

namespace ui {

struct Screen {
  void (*enter)();
  void (*key)(input::Key, bool held);
  void (*tick)();
  void (*draw)();
  void (*leave)();
};

class ScreenStack {
 public:
  static constexpr int DEPTH = 6;

  // False when the stack is full or `s` is null. Calls top.leave() then s->enter().
  bool push(const Screen* s);
  // Calls top.leave(), removes it, then enter() on the screen it uncovers. The root screen cannot be popped (false).
  bool pop();
  // Swaps the top screen: leave() old, enter() new. False when empty or `s` is null.
  bool replace(const Screen* s);
  // Pops down to the root (leave() on each popped screen, enter() once on the root). False when already at root.
  bool pop_to_root();

  int depth() const { return n_; }
  const Screen* top() const { return n_ ? stack_[n_ - 1] : nullptr; }

  // Forward to the top screen; null callbacks are skipped. Any call may request a redraw via mark_dirty().
  void key(input::Key k, bool held);
  void tick();
  void draw();  // calls the top screen's draw() and clears the dirty flag

  void mark_dirty() { dirty_ = true; }
  bool dirty() const { return dirty_; }

 private:
  const Screen* stack_[DEPTH] = {};
  int n_ = 0;
  bool dirty_ = false;
};

}  // namespace ui
