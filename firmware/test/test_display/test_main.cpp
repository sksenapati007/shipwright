// test_display (Phase 1, task 1C): display policy (2.5), dirty box, lut_check (S6) against the recording host HAL.
#include <string.h>
#include <unity.h>

#include "board.h"
#include "display/dirty.h"
#include "display/limits.h"
#include "display/lut_check.h"
#include "display/policy.h"
#include "hal/clock.h"
#include "hal/host/hooks.h"

using hal::display::Ctl;
using hal::display::Mode;
namespace H = hal::host;
using display::Policy;
using display::Result;

static Policy pol;

void setUp() {
  H::reset_all();
  pol = Policy();
}
void tearDown() {}

static void dirty_pixel(int x, int y) { hal::display::fb()[y * 100 + x / 8] ^= (uint8_t)(0x80 >> (x % 8)); }
static int count(H::DisplayCall::Kind k) {
  int n = 0;
  for (auto& c : H::display_calls()) n += c.kind == k;
  return n;
}
static const H::DisplayCall& call(size_t i) { return H::display_calls().at(i); }

// ---------------- policy ----------------
void test_fast_served_as_fastsafe_when_disabled() {
  display::Config c;
  c.fast = false;
  pol.boot(c);
  dirty_pixel(10, 10);
  TEST_ASSERT_EQUAL(Result::Drawn, pol.show(Mode::Fast));
  TEST_ASSERT_EQUAL(1, (int)H::display_calls().size());
  TEST_ASSERT_EQUAL(H::DisplayCall::Show, call(0).kind);
  TEST_ASSERT_EQUAL((int)Mode::FastSafe, (int)call(0).mode);
}

void test_fast_windowed_when_enabled_and_small() {
  pol.boot(display::Config());
  dirty_pixel(17, 33);
  TEST_ASSERT_EQUAL(Result::Drawn, pol.show(Mode::Fast));
  TEST_ASSERT_EQUAL(H::DisplayCall::ShowWindow, call(0).kind);
  TEST_ASSERT_EQUAL(16, call(0).x);
  TEST_ASSERT_EQUAL(8, call(0).w);
  TEST_ASSERT_EQUAL(33, call(0).y);
  TEST_ASSERT_EQUAL(1, call(0).h);
  TEST_ASSERT_TRUE(pol.last_was_window());
}

void test_fast_nochange_makes_no_call() {
  pol.boot(display::Config());
  TEST_ASSERT_EQUAL(Result::NoChange, pol.show(Mode::Fast));
  TEST_ASSERT_EQUAL(0, (int)H::display_calls().size());
}

void test_fast_large_box_uses_full_fastsafe() {
  pol.boot(display::Config());
  memset(hal::display::fb(), 0x00, 48000 / 2);  // half the panel changed (50 percent)
  TEST_ASSERT_EQUAL(Result::Drawn, pol.show(Mode::Fast));
  TEST_ASSERT_EQUAL(H::DisplayCall::Show, call(0).kind);
  TEST_ASSERT_EQUAL((int)Mode::FastSafe, (int)call(0).mode);
}

void test_clean_forced_after_clean_every() {
  display::Config c;
  c.clean_every = 3;
  pol.boot(c);
  for (int i = 0; i < 3; i++) {
    dirty_pixel(i * 8, 5);
    pol.show(Mode::FastSafe);
  }
  dirty_pixel(40, 5);
  pol.show(Mode::FastSafe);  // the 4th is forced Clean
  TEST_ASSERT_EQUAL((int)Mode::Clean, (int)call(3).mode);
  dirty_pixel(48, 5);
  pol.show(Mode::FastSafe);  // counter reset
  TEST_ASSERT_EQUAL((int)Mode::FastSafe, (int)call(4).mode);
}

void test_explicit_clean_resets_counter() {
  display::Config c;
  c.clean_every = 2;
  pol.boot(c);
  pol.show(Mode::FastSafe);
  pol.show(Mode::Clean);
  pol.show(Mode::FastSafe);
  pol.show(Mode::FastSafe);
  TEST_ASSERT_EQUAL((int)Mode::FastSafe, (int)call(3).mode);
  pol.show(Mode::FastSafe);
  TEST_ASSERT_EQUAL((int)Mode::Clean, (int)call(4).mode);
}

void test_clean_every_clamped() {
  display::Config c;
  c.clean_every = 0;
  pol.boot(c);
  TEST_ASSERT_EQUAL(1, pol.config().clean_every);
  c.clean_every = 99;
  pol.boot(c);
  TEST_ASSERT_EQUAL(30, pol.config().clean_every);
}

void test_busy_outside_window_disables_tuning_and_redraws() {
  pol.boot(display::Config());
  H::display_set_controller(Ctl::SSD1677, 1);
  pol.set_expected(Ctl::SSD1677, Mode::Fast, 300);
  dirty_pixel(8, 8);
  H::display_script_busy(2000);  // above 3x
  uint32_t busy = 0;
  TEST_ASSERT_EQUAL(Result::Drawn, pol.show(Mode::Fast, &busy));
  TEST_ASSERT_FALSE(pol.config().fast);
  TEST_ASSERT_TRUE(pol.tuning_off_pending());
  TEST_ASSERT_NOT_EQUAL(0, (int)strlen(pol.last_reason()));
  TEST_ASSERT_EQUAL(2, (int)H::display_calls().size());
  TEST_ASSERT_EQUAL(H::DisplayCall::ShowWindow, call(0).kind);
  TEST_ASSERT_EQUAL(H::DisplayCall::Show, call(1).kind);
  TEST_ASSERT_EQUAL((int)Mode::FastSafe, (int)call(1).mode);
  pol.ack_tuning_off();
  TEST_ASSERT_FALSE(pol.tuning_off_pending());
}

void test_busy_too_fast_also_disables() {
  pol.boot(display::Config());
  pol.set_expected(Ctl::SSD1677, Mode::FastSafe, 600);
  H::display_script_busy(100);  // below one third
  pol.show(Mode::FastSafe);
  TEST_ASSERT_FALSE(pol.config().fast);
}

void test_busy_inside_window_keeps_tuning() {
  pol.boot(display::Config());
  pol.set_expected(Ctl::SSD1677, Mode::Fast, 300);
  dirty_pixel(8, 8);
  H::display_script_busy(900);  // exactly 3x is allowed
  pol.show(Mode::Fast);
  TEST_ASSERT_TRUE(pol.config().fast);
  TEST_ASSERT_EQUAL(1, (int)H::display_calls().size());
}

void test_unlearned_expected_is_not_checked() {
  pol.boot(display::Config());
  dirty_pixel(8, 8);
  H::display_script_busy(100000);
  pol.show(Mode::Fast);
  TEST_ASSERT_TRUE(pol.config().fast);
}

void test_expected_persists_in_kv() {
  pol.boot(display::Config());
  pol.set_expected(Ctl::UC8179, Mode::Clean, 1234);
  Policy p2;
  p2.boot(display::Config());
  TEST_ASSERT_EQUAL_UINT32(1234, p2.expected(Ctl::UC8179, Mode::Clean));
  TEST_ASSERT_EQUAL_UINT32(0, p2.expected(Ctl::UC8179, Mode::Deep));
}

void test_deadline_retries_once_in_deep() {
  pol.boot(display::Config());
  H::display_script_busy(8000, false);
  TEST_ASSERT_EQUAL(Result::Drawn, pol.show(Mode::FastSafe));
  TEST_ASSERT_EQUAL(4, (int)H::display_calls().size());
  TEST_ASSERT_EQUAL(H::DisplayCall::Show, call(0).kind);
  TEST_ASSERT_FALSE(call(0).ok);
  TEST_ASSERT_EQUAL(H::DisplayCall::Sleep, call(1).kind);
  TEST_ASSERT_EQUAL(H::DisplayCall::Begin, call(2).kind);
  TEST_ASSERT_EQUAL(H::DisplayCall::Show, call(3).kind);
  TEST_ASSERT_EQUAL((int)Mode::Deep, (int)call(3).mode);
  TEST_ASSERT_FALSE(pol.unresponsive());
}

void test_two_failures_enter_unresponsive_until_key() {
  pol.boot(display::Config());
  H::display_script_busy(8000, false);
  H::display_script_busy(15000, false);
  TEST_ASSERT_EQUAL(Result::Failed, pol.show(Mode::FastSafe));
  TEST_ASSERT_TRUE(pol.unresponsive());
  H::display_clear_calls();
  TEST_ASSERT_EQUAL(Result::Unresponsive, pol.show(Mode::Deep));
  TEST_ASSERT_EQUAL(0, (int)H::display_calls().size());  // no refresh, no retry
  pol.on_key();
  TEST_ASSERT_FALSE(pol.unresponsive());
  TEST_ASSERT_EQUAL(Result::Drawn, pol.show(Mode::Clean));
  TEST_ASSERT_EQUAL(1, (int)H::display_calls().size());
}

void test_latched_fault_at_boot() {
  H::display_set_fault_latched(true);
  pol.boot(display::Config());
  TEST_ASSERT_FALSE(pol.config().fast);
  TEST_ASSERT_TRUE(pol.tuning_off_pending());
  TEST_ASSERT_EQUAL(1, pol.faults());
  TEST_ASSERT_FALSE(pol.unresponsive());
  TEST_ASSERT_EQUAL(Result::Drawn, pol.show(Mode::FastSafe));
}

void test_three_latched_faults_in_a_row_are_unresponsive() {
  for (int i = 1; i <= 3; i++) {
    H::display_set_fault_latched(true);
    Policy p;
    p.boot(display::Config());
    TEST_ASSERT_EQUAL(i, p.faults());
    TEST_ASSERT_EQUAL(i == 3, p.unresponsive());
    if (i == 3) {
      H::display_clear_calls();
      TEST_ASSERT_EQUAL(Result::Unresponsive, p.show(Mode::Deep));
      TEST_ASSERT_EQUAL(0, (int)H::display_calls().size());
      p.on_key();
      TEST_ASSERT_EQUAL(Result::Drawn, p.show(Mode::Deep));
    }
  }
}

void test_clean_boot_resets_fault_counter() {
  H::display_set_fault_latched(true);
  pol.boot(display::Config());
  pol.boot(display::Config());
  TEST_ASSERT_EQUAL(2, pol.faults());
  H::display_set_fault_latched(false);
  pol.boot(display::Config());
  TEST_ASSERT_EQUAL(0, pol.faults());
  H::display_set_fault_latched(true);
  Policy p;
  p.boot(display::Config());
  TEST_ASSERT_EQUAL(1, p.faults());  // not consecutive any more
}

void test_idle_sleep_tick() {
  pol.boot(display::Config());
  pol.show(Mode::Clean);
  H::display_clear_calls();
  H::advance_ms(2999);
  pol.tick(3000);
  TEST_ASSERT_EQUAL(0, count(H::DisplayCall::Sleep));
  H::advance_ms(1);
  pol.tick(3000);
  TEST_ASSERT_EQUAL(1, count(H::DisplayCall::Sleep));
  H::advance_ms(10000);
  pol.tick(3000);  // already asleep
  TEST_ASSERT_EQUAL(1, count(H::DisplayCall::Sleep));
  pol.show(Mode::FastSafe);  // wakes seamlessly
  H::advance_ms(10000);
  pol.tick(0);  // 0 disables
  TEST_ASSERT_EQUAL(1, count(H::DisplayCall::Sleep));
}

void test_policy_apply_tuning_checks_first() {
  pol.boot(display::Config());
  H::display_set_controller(Ctl::SSD1677, 1);
  uint8_t blob[112];
  TEST_ASSERT_TRUE(display::lut_build_fast({10, 0x22}, blob));
  TEST_ASSERT_TRUE(pol.apply_tuning(blob, 112));
  TEST_ASSERT_EQUAL(1, count(H::DisplayCall::Tuning));
  blob[display::limits::OFF_VSH1] = 0x42;
  H::display_clear_calls();
  TEST_ASSERT_FALSE(pol.apply_tuning(blob, 112));
  TEST_ASSERT_EQUAL(0, (int)H::display_calls().size());  // never reached the HAL
  H::display_set_controller(Ctl::UC8179, 2);
  TEST_ASSERT_TRUE(display::lut_build_fast({10, 0x22}, blob));
  TEST_ASSERT_FALSE(pol.apply_tuning(blob, 112));
  TEST_ASSERT_EQUAL(0, (int)H::display_calls().size());
}

// ---------------- dirty ----------------
static uint8_t A[48000], B[48000];
static void same() {
  memset(A, 0xFF, sizeof(A));
  memset(B, 0xFF, sizeof(B));
}

void test_dirty_none() {
  same();
  TEST_ASSERT_TRUE(display::dirty_box(A, B).empty());
  TEST_ASSERT_FALSE(display::use_window(display::dirty_box(A, B)));
}

void test_dirty_one_pixel_is_byte_aligned() {
  same();
  A[100 * 100 + 5] = 0xFE;  // x = 40..47, last pixel of the byte
  auto b = display::dirty_box(A, B);
  TEST_ASSERT_EQUAL(40, b.x);
  TEST_ASSERT_EQUAL(8, b.w);
  TEST_ASSERT_EQUAL(100, b.y);
  TEST_ASSERT_EQUAL(1, b.h);
  A[100 * 100 + 5] = 0x7F;  // first pixel of the same byte: same box
  b = display::dirty_box(A, B);
  TEST_ASSERT_EQUAL(40, b.x);
  TEST_ASSERT_EQUAL(8, b.w);
}

void test_dirty_full() {
  same();
  memset(A, 0, sizeof(A));
  auto b = display::dirty_box(A, B);
  TEST_ASSERT_EQUAL(0, b.x);
  TEST_ASSERT_EQUAL(800, b.w);
  TEST_ASSERT_EQUAL(0, b.y);
  TEST_ASSERT_EQUAL(480, b.h);
  TEST_ASSERT_FALSE(display::use_window(b));
}

void test_dirty_two_frames_union_box() {
  same();
  A[10 * 100 + 2] = 0x00;     // x 16..23, y 10
  A[300 * 100 + 90] = 0x0F;   // x 720..727, y 300
  auto b = display::dirty_box(A, B);
  TEST_ASSERT_EQUAL(16, b.x);
  TEST_ASSERT_EQUAL(720 + 8 - 16, b.w);
  TEST_ASSERT_EQUAL(10, b.y);
  TEST_ASSERT_EQUAL(291, b.h);
  // identical frames again after a "show": none
  memcpy(B, A, sizeof(A));
  TEST_ASSERT_TRUE(display::dirty_box(A, B).empty());
}

void test_window_threshold_40_percent() {
  display::Box b;
  b.x = 0;
  b.w = 800;
  b.y = 0;
  b.h = 191;  // 39.8 percent
  TEST_ASSERT_TRUE(display::use_window(b));
  b.h = 192;  // exactly 40 percent: not under
  TEST_ASSERT_FALSE(display::use_window(b));
  b.h = 300;
  TEST_ASSERT_FALSE(display::use_window(b));
}

// ---------------- lut_check ----------------
using display::LutVerdict;
namespace L = display::limits;
static uint8_t blob[112];
static LutVerdict chk(Ctl c = Ctl::SSD1677, size_t n = 112) { return display::lut_check(c, blob, n); }
static void stock() { memcpy(blob, display::lut_stock(), 112); }

void test_lut_stock_layout() {
  stock();
  TEST_ASSERT_EQUAL_HEX8(0x17, blob[L::OFF_VGH]);
  TEST_ASSERT_EQUAL_HEX8(0x41, blob[L::OFF_VSH1]);
  TEST_ASSERT_EQUAL_HEX8(0xA8, blob[L::OFF_VSH2]);
  TEST_ASSERT_EQUAL_HEX8(0x32, blob[L::OFF_VSL]);
  TEST_ASSERT_EQUAL_HEX8(0x30, blob[L::OFF_VCOM]);
  TEST_ASSERT_EQUAL_HEX8(0x8F, blob[100]);
  TEST_ASSERT_EQUAL_HEX8(0xA2, blob[30]);
  TEST_ASSERT_EQUAL(12, display::lut_total_frames(blob));
}

void test_lut_accepts_stock() {
  stock();
  TEST_ASSERT_EQUAL(LutVerdict::Ok, chk());
}

void test_lut_rejects_length() {
  stock();
  TEST_ASSERT_EQUAL(LutVerdict::NullOrLength, chk(Ctl::SSD1677, 111));
  TEST_ASSERT_EQUAL(LutVerdict::NullOrLength, chk(Ctl::SSD1677, 113));
  TEST_ASSERT_EQUAL(LutVerdict::NullOrLength, chk(Ctl::SSD1677, 0));
  TEST_ASSERT_EQUAL(LutVerdict::NullOrLength, display::lut_check(Ctl::SSD1677, nullptr, 112));
}

void test_lut_rejects_each_voltage_over() {
  struct { int off; LutVerdict v; uint8_t over; } t[] = {
      {L::OFF_VGH, LutVerdict::VghOver, 0x18},
      {L::OFF_VSH1, LutVerdict::Vsh1Over, 0x42},
      {L::OFF_VSH2, LutVerdict::Vsh2Over, 0xA9},
      {L::OFF_VSL, LutVerdict::VslOver, 0x33},
  };
  for (auto& c : t) {
    stock();
    blob[c.off] = c.over;
    TEST_ASSERT_EQUAL(c.v, chk());
  }
  stock();
  blob[L::OFF_VSH1] = 0x40;  // below the ceiling is fine
  TEST_ASSERT_EQUAL(LutVerdict::Ok, chk());
}

void test_lut_rejects_vcom_not_stock() {
  stock();
  blob[L::OFF_VCOM] = 0x31;
  TEST_ASSERT_EQUAL(LutVerdict::VcomNotStock, chk());
  blob[L::OFF_VCOM] = 0x2F;
  TEST_ASSERT_EQUAL(LutVerdict::VcomNotStock, chk());
}

void test_lut_rejects_nonzero_unchanged_and_vcom_rows() {
  for (int i = 0; i < 10; i++) {
    stock();
    blob[L::ENTRY_UNCHANGED * 10 + i] = 0x01;
    TEST_ASSERT_EQUAL(LutVerdict::UnchangedRowNonZero, chk());
    stock();
    blob[L::ENTRY_VCOM * 10 + i] = 0x40;
    TEST_ASSERT_EQUAL(LutVerdict::VcomRowNonZero, chk());
  }
}

void test_lut_frame_limit_64() {
  stock();
  memset(blob + L::OFF_TP, 0, 50);
  blob[L::OFF_TP + 0] = 64;  // 64 frames exactly
  TEST_ASSERT_EQUAL(LutVerdict::Ok, chk());
  blob[L::OFF_TP + 0] = 65;
  TEST_ASSERT_EQUAL(LutVerdict::TooManyFrames, chk());
  // repeats count: 16 frames x (3+1) = 64 ok, x (4+1) = 80 not
  memset(blob + L::OFF_TP, 0, 50);
  blob[L::OFF_TP + 0] = 16;
  blob[L::OFF_TP + 4] = 3;
  TEST_ASSERT_EQUAL(64, display::lut_total_frames(blob));
  TEST_ASSERT_EQUAL(LutVerdict::Ok, chk());
  blob[L::OFF_TP + 4] = 4;
  TEST_ASSERT_EQUAL(LutVerdict::TooManyFrames, chk());
  // spread over groups: 33 + 32 = 65
  memset(blob + L::OFF_TP, 0, 50);
  blob[L::OFF_TP + 0] = 33;
  blob[L::OFF_TP + 5] = 32;
  TEST_ASSERT_EQUAL(LutVerdict::TooManyFrames, chk());
}

void test_lut_rejects_bad_frame_rate() {
  stock();
  blob[102] = 0x77;
  TEST_ASSERT_EQUAL(LutVerdict::BadFrameRate, chk());
  stock();
  blob[100] = 0x00;
  TEST_ASSERT_EQUAL(LutVerdict::BadFrameRate, chk());
}

void test_lut_rejects_any_blob_for_uc_and_unknown() {
  stock();
  TEST_ASSERT_EQUAL(LutVerdict::WrongController, chk(Ctl::UC8179));
  TEST_ASSERT_EQUAL(LutVerdict::WrongController, chk(Ctl::UC8279));
  TEST_ASSERT_EQUAL(LutVerdict::WrongController, chk(Ctl::Unknown));
  TEST_ASSERT_EQUAL(LutVerdict::WrongController, display::lut_check(Ctl::UC8279, nullptr, 0));
}

void test_lut_build_fast_passes_check() {
  for (uint8_t f : {1, 7, 16, 64}) {
    for (uint8_t r : L::kRateBytes) {
      TEST_ASSERT_TRUE(display::lut_build_fast({f, r}, blob));
      TEST_ASSERT_EQUAL(LutVerdict::Ok, chk());
      TEST_ASSERT_EQUAL(f, display::lut_total_frames(blob));
    }
  }
  TEST_ASSERT_FALSE(display::lut_build_fast({0, 0x22}, blob));
  TEST_ASSERT_FALSE(display::lut_build_fast({65, 0x22}, blob));
}

void test_lut_verdict_names() {
  for (int v = 0; v <= (int)LutVerdict::BadFrameRate; v++)
    TEST_ASSERT_TRUE(strcmp(display::lut_verdict_name((LutVerdict)v), "?") != 0);
}

// ---------------- invert colours ----------------
static void fill_fb(uint8_t v) { memset(hal::display::fb(), v, 48000); }
void test_invert_off_leaves_frame() {
  pol.boot(display::Config());
  fill_fb(0xFF);
  pol.show(Mode::Clean);
  TEST_ASSERT_EQUAL_HEX8(0xFF, hal::display::prev()[0]);
}
void test_invert_on_inverts_panel_frame_not_app_buffer() {
  display::Config c;
  c.invert = true;
  pol.boot(c);
  fill_fb(0xFF);
  hal::display::fb()[5] = 0x0F;
  pol.show(Mode::Clean);
  TEST_ASSERT_EQUAL_HEX8(0x00, hal::display::prev()[0]);
  TEST_ASSERT_EQUAL_HEX8(0xF0, hal::display::prev()[5]);
  TEST_ASSERT_EQUAL_HEX8(0xFF, hal::display::fb()[0]);  // app buffer back in logical colours
  TEST_ASSERT_EQUAL_HEX8(0x0F, hal::display::fb()[5]);
}
void test_invert_fast_dirty_box_still_works() {
  display::Config c;
  c.invert = true;
  c.fast = true;
  pol.boot(c);
  fill_fb(0xFF);
  pol.show(Mode::Clean);
  TEST_ASSERT_EQUAL((int)Result::NoChange, (int)pol.show(Mode::Fast));  // unchanged logical frame
  dirty_pixel(10, 10);
  TEST_ASSERT_EQUAL((int)Result::Drawn, (int)pol.show(Mode::Fast));
}
void test_invert_toggle_forces_full_refresh() {
  pol.boot(display::Config());
  fill_fb(0xFF);
  pol.show(Mode::Clean);
  display::Config c;
  c.invert = true;
  pol.set_config(c);
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)Result::Drawn, (int)pol.show(Mode::Fast));
  TEST_ASSERT_EQUAL((int)Mode::Clean, (int)pol.last_mode());
  TEST_ASSERT_EQUAL_HEX8(0x00, hal::display::prev()[0]);
  c.invert = false;
  pol.set_config(c);
  TEST_ASSERT_EQUAL((int)Result::Drawn, (int)pol.show(Mode::Fast));
  TEST_ASSERT_EQUAL((int)Mode::Clean, (int)pol.last_mode());
  TEST_ASSERT_EQUAL_HEX8(0xFF, hal::display::prev()[0]);
}
void test_invert_applies_to_every_tier_incl_deep_sleep_screen() {
  display::Config c;
  c.invert = true;
  pol.boot(c);
  fill_fb(0xFF);
  pol.show(Mode::Deep);
  TEST_ASSERT_EQUAL_HEX8(0x00, hal::display::prev()[47999]);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fast_served_as_fastsafe_when_disabled);
  RUN_TEST(test_fast_windowed_when_enabled_and_small);
  RUN_TEST(test_fast_nochange_makes_no_call);
  RUN_TEST(test_fast_large_box_uses_full_fastsafe);
  RUN_TEST(test_clean_forced_after_clean_every);
  RUN_TEST(test_explicit_clean_resets_counter);
  RUN_TEST(test_clean_every_clamped);
  RUN_TEST(test_busy_outside_window_disables_tuning_and_redraws);
  RUN_TEST(test_busy_too_fast_also_disables);
  RUN_TEST(test_busy_inside_window_keeps_tuning);
  RUN_TEST(test_unlearned_expected_is_not_checked);
  RUN_TEST(test_expected_persists_in_kv);
  RUN_TEST(test_deadline_retries_once_in_deep);
  RUN_TEST(test_two_failures_enter_unresponsive_until_key);
  RUN_TEST(test_latched_fault_at_boot);
  RUN_TEST(test_three_latched_faults_in_a_row_are_unresponsive);
  RUN_TEST(test_clean_boot_resets_fault_counter);
  RUN_TEST(test_idle_sleep_tick);
  RUN_TEST(test_policy_apply_tuning_checks_first);
  RUN_TEST(test_dirty_none);
  RUN_TEST(test_dirty_one_pixel_is_byte_aligned);
  RUN_TEST(test_dirty_full);
  RUN_TEST(test_dirty_two_frames_union_box);
  RUN_TEST(test_window_threshold_40_percent);
  RUN_TEST(test_lut_stock_layout);
  RUN_TEST(test_lut_accepts_stock);
  RUN_TEST(test_lut_rejects_length);
  RUN_TEST(test_lut_rejects_each_voltage_over);
  RUN_TEST(test_lut_rejects_vcom_not_stock);
  RUN_TEST(test_lut_rejects_nonzero_unchanged_and_vcom_rows);
  RUN_TEST(test_lut_frame_limit_64);
  RUN_TEST(test_lut_rejects_bad_frame_rate);
  RUN_TEST(test_lut_rejects_any_blob_for_uc_and_unknown);
  RUN_TEST(test_lut_build_fast_passes_check);
  RUN_TEST(test_lut_verdict_names);
  RUN_TEST(test_invert_off_leaves_frame);
  RUN_TEST(test_invert_on_inverts_panel_frame_not_app_buffer);
  RUN_TEST(test_invert_fast_dirty_box_still_works);
  RUN_TEST(test_invert_toggle_forces_full_refresh);
  RUN_TEST(test_invert_applies_to_every_tier_incl_deep_sleep_screen);
  return UNITY_END();
}
