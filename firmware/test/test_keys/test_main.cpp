// test_keys (Phase 1, task 1E): debounce, hold, chord, Power wake hold. No HAL dependency.
#include <unity.h>
#include <vector>

#include "input/keys.h"

using namespace input;

namespace {
struct Rec {
  Key key;
  bool held;
  uint32_t t;
};
Keys k;
uint32_t T;
std::vector<Rec> ev;

void run(uint8_t mask, uint32_t ms) {
  for (uint32_t i = 0; i < ms; i++, T++) {
    Event e = k.poll(mask, T);
    if (e.key != Key::None) ev.push_back({e.key, e.held, T});
  }
}
}  // namespace

void setUp() {
  set_layout(Layout::Default);
  k = Keys();
  T = 1000;
  ev.clear();
}
void tearDown() {}

void test_bounce_under_30ms_ignored() {
  run(0, 50);
  run(2, 19);  // at most 2 samples at 10 ms; ponytail: 20-29 ms pulses can still land 3 samples, raise STABLE_SAMPLES if the switches need it
  run(0, 100);
  TEST_ASSERT_EQUAL(0, (int)ev.size());
  // A flickering line never stabilises.
  for (int i = 0; i < 20; i++) {
    run(2, 8);
    run(0, 8);
  }
  run(0, 100);
  TEST_ASSERT_EQUAL(0, (int)ev.size());
}

void test_short_press_delivered_on_release() {
  run(0, 50);
  run(2, 200);
  TEST_ASSERT_EQUAL(0, (int)ev.size());
  run(0, 100);
  TEST_ASSERT_EQUAL(1, (int)ev.size());
  TEST_ASSERT_EQUAL((int)Key::Ok, (int)ev[0].key);
  TEST_ASSERT_FALSE(ev[0].held);
}

void test_press_with_contact_bounce_still_one_event() {
  run(0, 50);
  run(2, 40);
  run(0, 5);
  run(2, 200);
  run(0, 5);
  run(2, 20);
  run(0, 100);
  TEST_ASSERT_EQUAL(1, (int)ev.size());
  TEST_ASSERT_EQUAL((int)Key::Ok, (int)ev[0].key);
}

void test_hold_600ms_once_no_repeat() {
  run(0, 50);
  uint32_t t0 = T;
  run(2, 2000);  // Ok: no key-down press, one hold
  TEST_ASSERT_EQUAL(1, (int)ev.size());
  TEST_ASSERT_EQUAL((int)Key::Ok, (int)ev[0].key);
  TEST_ASSERT_TRUE(ev[0].held);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(t0 + 600, ev[0].t);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(t0 + 600 + 20, ev[0].t);
  run(0, 100);  // release after a hold gives nothing more
  TEST_ASSERT_EQUAL(1, (int)ev.size());
}

void test_not_held_just_under_600() {
  run(0, 50);
  run(2, 560);
  TEST_ASSERT_EQUAL(0, (int)ev.size());
  run(0, 100);
  TEST_ASSERT_EQUAL(1, (int)ev.size());
  TEST_ASSERT_FALSE(ev[0].held);
}

void test_chord_first_seen_wins() {
  run(0, 50);
  run(2, 100);        // Ok first
  run(2 | 4, 100);    // Left joins
  run(2 | 4 | 32, 100);
  run(0, 100);
  TEST_ASSERT_EQUAL(1, (int)ev.size());
  TEST_ASSERT_EQUAL((int)Key::Ok, (int)ev[0].key);
  TEST_ASSERT_FALSE(ev[0].held);
}

void test_chord_first_key_released_first_ignores_rest() {
  run(0, 50);
  run(4, 100);
  run(4 | 8, 100);
  run(8, 100);  // Left up, Right stays: Left delivered, Right ignored
  run(8, 1000);
  run(0, 100);
  TEST_ASSERT_EQUAL(1, (int)ev.size());
  TEST_ASSERT_EQUAL((int)Key::Left, (int)ev[0].key);
}

void test_chord_held_reports_first_key_only() {
  run(0, 50);
  run(16, 100);
  run(16 | 32, 1000);
  run(0, 100);
  TEST_ASSERT_EQUAL(2, (int)ev.size());  // Prev: the key-down press, then the hold; Next is ignored
  TEST_ASSERT_EQUAL((int)Key::Prev, (int)ev[0].key);
  TEST_ASSERT_FALSE(ev[0].held);
  TEST_ASSERT_EQUAL((int)Key::Prev, (int)ev[1].key);
  TEST_ASSERT_TRUE(ev[1].held);
}

// Arrow keys: the short press goes out on key-down (after the 30 ms debounce), the release gives nothing.
void test_arrow_press_on_key_down() {
  const uint8_t bits[4] = {4, 8, 16, 32};
  const Key keys[4] = {Key::Left, Key::Right, Key::Prev, Key::Next};
  for (int i = 0; i < 4; i++) {
    ev.clear();
    run(0, 50);
    const uint32_t t0 = T;
    run(bits[i], 100);
    TEST_ASSERT_EQUAL(1, (int)ev.size());
    TEST_ASSERT_EQUAL((int)keys[i], (int)ev[0].key);
    TEST_ASSERT_FALSE(ev[0].held);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(t0 + 40, ev[0].t);
    run(0, 100);
    TEST_ASSERT_EQUAL(1, (int)ev.size());
  }
}

// An arrow hold: the key-down press, then one hold at 600 ms, then nothing on release.
void test_arrow_hold_after_press() {
  run(0, 50);
  const uint32_t t0 = T;
  run(8, 2000);
  TEST_ASSERT_EQUAL(2, (int)ev.size());
  TEST_ASSERT_FALSE(ev[0].held);
  TEST_ASSERT_TRUE(ev[1].held);
  TEST_ASSERT_EQUAL((int)Key::Right, (int)ev[1].key);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(t0 + 600, ev[1].t);
  run(0, 100);
  TEST_ASSERT_EQUAL(2, (int)ev.size());
}

// A bounce on an arrow key gives no press.
void test_arrow_bounce_no_press() {
  run(0, 50);
  run(32, 19);
  run(0, 100);
  TEST_ASSERT_EQUAL(0, (int)ev.size());
}

void test_power_short_press() {
  run(0, 50);
  run(64, 150);
  run(0, 100);
  TEST_ASSERT_EQUAL(1, (int)ev.size());
  TEST_ASSERT_EQUAL((int)Key::Power, (int)ev[0].key);
  TEST_ASSERT_FALSE(ev[0].held);
}

void test_power_wake_hold_ignored_until_release() {
  k.set_wake_hold(true);
  run(64, 1500);  // the press that woke the device, held a long time
  run(0, 100);
  TEST_ASSERT_EQUAL(0, (int)ev.size());
  run(64, 150);  // a later short press counts again
  run(0, 100);
  TEST_ASSERT_EQUAL(1, (int)ev.size());
  TEST_ASSERT_EQUAL((int)Key::Power, (int)ev[0].key);
  TEST_ASSERT_FALSE(ev[0].held);
}

void test_sampling_is_rate_limited() {
  // Polling every 1 ms must not stabilise a 20 ms pulse (only 2 samples).
  run(0, 50);
  run(2, 20);
  run(0, 100);
  TEST_ASSERT_EQUAL(0, (int)ev.size());
}

// ---------------- layouts ----------------
static Key press_one(uint8_t mask) {
  ev.clear();
  k = Keys();
  run(0, 50);
  run(mask, 100);
  run(0, 100);
  return ev.size() == 1 ? ev[0].key : Key::None;
}
void test_layout_default_identity() {
  set_layout(Layout::Default);
  TEST_ASSERT_EQUAL((int)Key::Prev, (int)press_one(16));
  TEST_ASSERT_EQUAL((int)Key::Next, (int)press_one(32));
  TEST_ASSERT_EQUAL((int)Key::Left, (int)press_one(4));
  TEST_ASSERT_EQUAL((int)Key::Right, (int)press_one(8));
  TEST_ASSERT_EQUAL((int)Key::Left, (int)slot_for(Key::Left));
}
void test_layout_swap_sides() {
  set_layout(Layout::SwapSides);
  TEST_ASSERT_EQUAL((int)Key::Next, (int)press_one(16));
  TEST_ASSERT_EQUAL((int)Key::Prev, (int)press_one(32));
  TEST_ASSERT_EQUAL((int)Key::Left, (int)press_one(4));
  TEST_ASSERT_EQUAL((int)Key::Right, (int)press_one(8));
  TEST_ASSERT_EQUAL((int)Key::Back, (int)press_one(1));
  TEST_ASSERT_EQUAL((int)Key::Ok, (int)press_one(2));
  TEST_ASSERT_EQUAL((int)Key::Power, (int)press_one(64));
  TEST_ASSERT_EQUAL((int)Key::Next, (int)slot_for(Key::Prev));
  TEST_ASSERT_EQUAL((int)Key::Left, (int)slot_for(Key::Left));
  set_layout(Layout::Default);
}
void test_layout_left_handed() {
  set_layout(Layout::LeftHanded);
  TEST_ASSERT_EQUAL((int)Key::Next, (int)press_one(16));
  TEST_ASSERT_EQUAL((int)Key::Prev, (int)press_one(32));
  TEST_ASSERT_EQUAL((int)Key::Right, (int)press_one(4));
  TEST_ASSERT_EQUAL((int)Key::Left, (int)press_one(8));
  TEST_ASSERT_EQUAL((int)Key::Back, (int)press_one(1));
  TEST_ASSERT_EQUAL((int)Key::Ok, (int)press_one(2));
  TEST_ASSERT_EQUAL((int)Key::Right, (int)slot_for(Key::Left));
  TEST_ASSERT_EQUAL((int)Key::Left, (int)slot_for(Key::Right));
  set_layout(Layout::Default);
}
void test_layout_hold_follows_remap() {
  set_layout(Layout::SwapSides);
  k = Keys();
  run(0, 50);
  run(16, 700);
  TEST_ASSERT_EQUAL(2, (int)ev.size());
  TEST_ASSERT_EQUAL((int)Key::Next, (int)ev[0].key);
  TEST_ASSERT_FALSE(ev[0].held);
  TEST_ASSERT_EQUAL((int)Key::Next, (int)ev[1].key);
  TEST_ASSERT_TRUE(ev[1].held);
  set_layout(Layout::Default);
}
void test_layout_strings() {
  TEST_ASSERT_EQUAL((int)Layout::Default, (int)layout_from_string("default"));
  TEST_ASSERT_EQUAL((int)Layout::Default, (int)layout_from_string(nullptr));
  TEST_ASSERT_EQUAL((int)Layout::Default, (int)layout_from_string("bogus"));
  TEST_ASSERT_EQUAL((int)Layout::SwapSides, (int)layout_from_string("swap_sides"));
  TEST_ASSERT_EQUAL((int)Layout::LeftHanded, (int)layout_from_string("left_handed"));
  TEST_ASSERT_EQUAL_STRING("left_handed", layout_name(Layout::LeftHanded));
  TEST_ASSERT_EQUAL_STRING("swap_sides", layout_name(Layout::SwapSides));
  TEST_ASSERT_EQUAL_STRING("default", layout_name(Layout::Default));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_bounce_under_30ms_ignored);
  RUN_TEST(test_short_press_delivered_on_release);
  RUN_TEST(test_press_with_contact_bounce_still_one_event);
  RUN_TEST(test_hold_600ms_once_no_repeat);
  RUN_TEST(test_not_held_just_under_600);
  RUN_TEST(test_chord_first_seen_wins);
  RUN_TEST(test_chord_first_key_released_first_ignores_rest);
  RUN_TEST(test_chord_held_reports_first_key_only);
  RUN_TEST(test_arrow_press_on_key_down);
  RUN_TEST(test_arrow_hold_after_press);
  RUN_TEST(test_arrow_bounce_no_press);
  RUN_TEST(test_power_short_press);
  RUN_TEST(test_power_wake_hold_ignored_until_release);
  RUN_TEST(test_sampling_is_rate_limited);
  RUN_TEST(test_layout_default_identity);
  RUN_TEST(test_layout_swap_sides);
  RUN_TEST(test_layout_left_handed);
  RUN_TEST(test_layout_hold_follows_remap);
  RUN_TEST(test_layout_strings);
  return UNITY_END();
}
