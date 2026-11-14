#include "input/keys.h"

#include <string.h>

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

bool press_on_down(Key k) {
  return k == Key::Left || k == Key::Right || k == Key::Prev || k == Key::Next;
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

static Layout g_layout = Layout::Default;
void set_layout(Layout l) { g_layout = l; }  // ponytail: a press in flight across a layout change is remapped mid-press, acceptable for a settings toggle
Layout layout() { return g_layout; }
Layout layout_from_string(const char* s) {
  if (!s) return Layout::Default;
  if (!strcmp(s, "swap_sides")) return Layout::SwapSides;
  if (!strcmp(s, "left_handed")) return Layout::LeftHanded;
  return Layout::Default;
}
const char* layout_name(Layout l) {
  return l == Layout::SwapSides ? "swap_sides" : l == Layout::LeftHanded ? "left_handed" : "default";
}
Key remap(Key k) {
  if (g_layout == Layout::Default) return k;
  if (k == Key::Prev) return Key::Next;
  if (k == Key::Next) return Key::Prev;
  if (g_layout == Layout::LeftHanded) {
    if (k == Key::Left) return Key::Right;
    if (k == Key::Right) return Key::Left;
  }
  return k;
}
Key slot_for(Key k) { return remap(k); }

static uint8_t remap_mask(uint8_t m) {
  uint8_t out = m & (uint8_t)~(4 | 8 | 16 | 32);
  for (uint8_t b = 4; b <= 32; b = (uint8_t)(b << 1))
    if (m & b) out |= bit_of(remap(key_from_bit(b)));
  return out;
}

Event Keys::poll(uint8_t raw, uint32_t now_ms) {
  Event ev;
  raw &= 0x7F;
  raw = remap_mask(raw);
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
      if (active_ != Key::None && !held_sent_ && !short_sent_) {
        ev.key = active_;
        ev.held = false;
      }
      active_ = Key::None;
      held_sent_ = false;
      short_sent_ = false;
      return ev;
    }
    if (active_ != Key::None && !(stable_ & bit_of(active_))) {
      // The owning key went up while others remain: deliver its short press, ignore the rest.
      if (!held_sent_ && !short_sent_) {
        ev.key = active_;
        ev.held = false;
      }
      active_ = Key::None;
      held_sent_ = false;
      short_sent_ = false;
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
        short_sent_ = false;
        // Chord seen in the same sample: the lowest bit wins; extras stay ignored.
        if (press_on_down(active_)) {
          short_sent_ = true;
          ev.key = active_;
          ev.held = false;
          return ev;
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
