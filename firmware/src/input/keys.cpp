#include "input/keys.h"

namespace input {

Key key_from_bit(uint8_t bit) {
  switch (bit) {
    case 1: return Key::Back;
    case 2: return Key::Ok;
    case 4: return Key::Left;
    case 8: return Key::Right;
    case 16: return Key::Prev;
    case 32: return Key::Next;
    case 64: return Key::Power;
    default: return Key::None;
  }
}

static uint8_t bit_of(Key k) {
  switch (k) {
    case Key::Back: return 1;
    case Key::Ok: return 2;
    case Key::Left: return 4;
    case Key::Right: return 8;
    case Key::Prev: return 16;
    case Key::Next: return 32;
    case Key::Power: return 64;
    default: return 0;
  }
}

Event Keys::poll(uint8_t raw, uint32_t now_ms) {
  Event ev;
  raw &= 0x7F;
  if (!started_) {
    started_ = true;
    last_sample_ = now_ms - SAMPLE_MS;
  }
  // Sampling and debounce.
  bool changed = false;
  if (now_ms - last_sample_ >= SAMPLE_MS) {
    last_sample_ = now_ms;
    if (raw == stable_) {
      cand_n_ = 0;
    } else if (cand_n_ > 0 && raw == cand_) {
      if (++cand_n_ >= STABLE_SAMPLES) {
        uint8_t prev = stable_;
        stable_ = cand_;
        cand_n_ = 0;
        (void)prev;
        changed = true;
      }
    } else {
      cand_ = raw;
      cand_n_ = 1;
      cand_since_ = now_ms;
    }
  }

  if (changed) {
    if (wake_hold_ && !(stable_ & 64)) wake_hold_ = false;
    if (stable_ == 0) {
      // Everything released.
      locked_ = false;
      if (active_ != Key::None && !held_sent_) {
        ev.key = active_;
        ev.held = false;
      }
      active_ = Key::None;
      held_sent_ = false;
      return ev;
    }
    if (active_ != Key::None && !(stable_ & bit_of(active_))) {
      // The owning key went up while others remain: deliver its short press, ignore the rest.
      if (!held_sent_) {
        ev.key = active_;
        ev.held = false;
      }
      active_ = Key::None;
      held_sent_ = false;
      locked_ = true;
      return ev;
    }
    if (active_ == Key::None && !locked_) {
      uint8_t m = stable_;
      if (wake_hold_) m &= (uint8_t)~64;
      if (m) {
        for (uint8_t b = 1; b <= 64 && b; b = (uint8_t)(b << 1)) {
          if (m & b) {
            active_ = key_from_bit(b);
            break;
          }
        }
        active_since_ = cand_since_;
        held_sent_ = false;
        if (stable_ != bit_of(active_)) {
          // Chord seen in the same sample: the lowest bit wins; extras stay ignored.
        }
      } else {
        locked_ = true;  // only the wake-held Power is down
      }
    }
  }

  if (active_ != Key::None && !held_sent_ && now_ms - active_since_ >= HOLD_MS) {
    held_sent_ = true;
    ev.key = active_;
    ev.held = true;
  }
  return ev;
}

}  // namespace input
