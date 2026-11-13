#include "ui/screen.h"

namespace ui {

static void do_enter(const Screen* s) {
  if (s && s->enter) s->enter();
}
static void do_leave(const Screen* s) {
  if (s && s->leave) s->leave();
}

bool ScreenStack::push(const Screen* s) {
  if (!s || n_ >= DEPTH) return false;
  do_leave(top());
  stack_[n_++] = s;
  dirty_ = true;
  do_enter(s);
  return true;
}

bool ScreenStack::pop() {
  if (n_ <= 1) return false;
  do_leave(stack_[n_ - 1]);
  n_--;
  dirty_ = true;
  do_enter(stack_[n_ - 1]);
  return true;
}

bool ScreenStack::replace(const Screen* s) {
  if (!s || n_ == 0) return false;
  do_leave(stack_[n_ - 1]);
  stack_[n_ - 1] = s;
  dirty_ = true;
  do_enter(s);
  return true;
}

bool ScreenStack::pop_to_root() {
  if (n_ <= 1) return false;
  while (n_ > 1) {
    do_leave(stack_[n_ - 1]);
    n_--;
  }
  dirty_ = true;
  do_enter(stack_[0]);
  return true;
}

void ScreenStack::key(input::Key k, bool held) {
  const Screen* s = top();
  if (s && s->key) s->key(k, held);
}

void ScreenStack::tick() {
  const Screen* s = top();
  if (s && s->tick) s->tick();
}

void ScreenStack::draw() {
  const Screen* s = top();
  dirty_ = false;
  if (s && s->draw) s->draw();
}

}  // namespace ui
