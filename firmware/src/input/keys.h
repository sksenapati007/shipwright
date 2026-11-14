// Key debounce and press classification (plan 2.6). Pure logic: the caller feeds the raw pressed mask and a
// millisecond timestamp, so there is no HAL dependency. Bit values match hal::input::Bit.
#pragma once
#include <stdint.h>

namespace input {

enum class Key : uint8_t { None = 0, Back, Ok, Left, Right, Prev, Next, Power };

struct Event {
  Key key = Key::None;  // None = nothing happened
  bool held = false;    // true: delivered once when the key crossed HOLD_MS; the later release gives nothing
};

constexpr uint32_t SAMPLE_MS = 10;  // sampling period
constexpr int STABLE_SAMPLES = 3;   // equal consecutive samples to accept a change
constexpr uint32_t HOLD_MS = 600;

class Keys {
 public:
  // Power pressed at wake (the press that woke the device) is ignored until it is released.
  void set_wake_hold(bool v) { wake_hold_ = v; }
  // Feed the raw mask. Samples at most every SAMPLE_MS; returns at most one event per call.
  // Left, Right, Prev and Next deliver their short press (held=false) on key-down, after debounce, so list moves and
  // page turns start without waiting for the release. Back, Ok and Power deliver it on release, because their long
  // press is a different action. Every key delivers a long press at HOLD_MS (held=true), once, no repeat; for the
  // four arrow keys it comes after the short press that key-down already gave.
  // On a chord the first-seen key wins; the others are ignored until everything is released.
  Event poll(uint8_t raw, uint32_t now_ms);

 private:
  bool started_ = false;
  bool wake_hold_ = false;
  uint32_t last_sample_ = 0;
  uint8_t stable_ = 0;     // debounced mask
  uint8_t cand_ = 0;       // candidate mask being confirmed
  int cand_n_ = 0;
  uint32_t cand_since_ = 0;  // time of the first sample of the candidate
  Key active_ = Key::None;   // the key that owns the current press
  uint32_t active_since_ = 0;
  bool held_sent_ = false;
  bool short_sent_ = false;  // the short press went out on key-down (arrow keys)
  bool locked_ = false;      // chord leftovers: wait for all-released
};

Key key_from_bit(uint8_t bit);
// True for the keys that deliver the short press on key-down: Left, Right, Prev, Next (logical keys).
bool press_on_down(Key k);

// Button remap (settings keys.layout). Applied in the mapping layer only: Keys::poll remaps the raw mask, so every
// screen sees logical keys. default = identity; swap_sides = Prev/Next swapped; left_handed = also Left/Right swapped.
enum class Layout : uint8_t { Default, SwapSides, LeftHanded };
void set_layout(Layout l);
Layout layout();
Layout layout_from_string(const char* s);  // unknown/null -> Default
const char* layout_name(Layout l);
// Logical key produced by a physical button, and the physical slot that produces a logical key (the swap is its
// own inverse, so both are the same map). The hint bar draws the label of logical key K at slot_for(K).
Key remap(Key physical);
Key slot_for(Key logical);

}  // namespace input
