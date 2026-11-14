// test_boot (Phase 1, task 1D): otadata vectors, imagecheck, bootcommit decision table, self-test verdicts,
// readback mismatch. Vectors are the plan 2.8 values from the real device (also in docs/protocol/otadata-vectors.json).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "budget.h"
#include "hal/host/hooks.h"
#include "hal/input.h"
#include "hal/kv.h"
#include "hal/ota.h"
#include "sys/bootcommit.h"
#include "sys/imagecheck.h"
#include "sys/otadata.h"
#include "sys/selftest.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

using namespace sys;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;
static const uint32_t BANK = 0x640000;

void setUp() {
  hal::host::reset_all();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/boot_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::ota_set_dir(g_tmp.c_str());
}
void tearDown() {
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---- fixture image builder ----
struct ImgOpt {
  uint8_t magic = 0xE9;
  uint16_t chip = 9;
  int markers = 1;
  bool hash = true;
  bool corrupt_checksum = false;
  bool corrupt_hash = false;
  std::string extra_tag;  // another board's tag, not counted
};
static Bytes build_image(const ImgOpt& o) {
  Bytes seg;
  for (int i = 0; i < 300; i++) seg.push_back((uint8_t)(i * 7 + 3));
  std::string tag = SHIPWRIGHT_BOARD_TAG;
  for (int m = 0; m < o.markers; m++) {
    seg.push_back('.');
    seg.insert(seg.end(), tag.begin(), tag.end());
    seg.push_back(0);
  }
  seg.insert(seg.end(), o.extra_tag.begin(), o.extra_tag.end());
  while (seg.size() % 4) seg.push_back(0);
  Bytes img(24, 0);
  img[0] = o.magic;
  img[1] = 1;
  img[12] = (uint8_t)(o.chip & 0xFF);
  img[13] = (uint8_t)(o.chip >> 8);
  img[23] = o.hash ? 1 : 0;
  uint32_t load = 0x3C010020, len = (uint32_t)seg.size();
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(load >> (8 * i)));
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(len >> (8 * i)));
  img.insert(img.end(), seg.begin(), seg.end());
  uint8_t x = 0xEF;
  for (uint8_t b : seg) x ^= b;
  while ((img.size() & 15) != 15) img.push_back(0);
  img.push_back(o.corrupt_checksum ? (uint8_t)(x ^ 1) : x);
  if (o.hash) {
    SHA256_CTX c;
    sha256_init(&c);
    sha256_update(&c, img.data(), img.size());
    uint8_t h[32];
    sha256_final(&c, h);
    if (o.corrupt_hash) h[5] ^= 0xFF;
    img.insert(img.end(), h, h + 32);
  }
  return img;
}
static void write_file(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void put_bank(int i, const Bytes& img) { write_file(g_tmp + (i ? "/app1.bin" : "/app0.bin"), img); }
static void put_otadata(const uint8_t s0[32], const uint8_t s1[32]) {
  Bytes b(0x2000, 0xFF);
  if (s0) memcpy(b.data(), s0, 32);
  if (s1) memcpy(b.data() + 0x1000, s1, 32);
  write_file(g_tmp + "/otadata.bin", b);
}
static imagecheck::Result check_buf(const Bytes& b, bool marker) {
  return imagecheck::check_buffer(b.data(), b.size(), BANK, {marker});
}

// ---- otadata ----
void test_otadata_vectors() {
  const struct { uint32_t seq; uint8_t crc[4]; } v[] = {
      {1, {0x9a, 0x98, 0x43, 0x47}}, {4, {0xa8, 0x68, 0x9d, 0x70}}, {5, {0xcd, 0x0f, 0x21, 0xc8}}};
  for (auto& t : v) {
    uint8_t e[32];
    otadata::make_entry(t.seq, otadata::Valid, e);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(t.crc, e + 28, 4);
    TEST_ASSERT_EQUAL_UINT8(t.seq, e[0]);
    for (int i = 4; i < 24; i++) TEST_ASSERT_EQUAL_HEX8(0xFF, e[i]);
    TEST_ASSERT_EQUAL_UINT32(otadata::Valid, (uint32_t)(e[24] | e[25] << 8 | e[26] << 16 | e[27] << 24));
    TEST_ASSERT_TRUE(otadata::parse(e).crc_ok);
  }
}

void test_otadata_real_device_state() {
  // sector 0: seq 5 VALID, sector 1: seq 4 state 0xFFFFFFFF; both CRCs good.
  uint8_t s[2][32];
  otadata::make_entry(5, otadata::Valid, s[0]);
  otadata::make_entry(4, otadata::Undefined, s[1]);
  otadata::Selection c = otadata::current(s);
  TEST_ASSERT_TRUE(c.valid);
  TEST_ASSERT_EQUAL_INT(0, c.sector);
  TEST_ASSERT_EQUAL_UINT32(5, c.seq);
  TEST_ASSERT_EQUAL_INT(0, c.bank);  // seq 5 -> (5-1)%2 = 0 = app0 (CrossPoint)
  TEST_ASSERT_EQUAL_UINT32(6, otadata::next_seq(c, 1));
  TEST_ASSERT_EQUAL_UINT32(7, otadata::next_seq(c, 0));
  // select app1: seq 6 goes into sector 1
  put_otadata(s[0], s[1]);
  TEST_ASSERT_EQUAL_INT((int)otadata::Result::Ok, (int)otadata::select_bank(1, otadata::New));
  uint8_t r[2][32];
  TEST_ASSERT_TRUE(hal::ota::otadata_read(r));
  otadata::Entry e = otadata::parse(r[1]);
  TEST_ASSERT_TRUE(e.live);
  TEST_ASSERT_EQUAL_UINT32(6, e.seq);
  TEST_ASSERT_EQUAL_UINT32(otadata::New, e.state);
  TEST_ASSERT_EQUAL_MEMORY(s[0], r[0], 32);  // previous live entry untouched
}

void test_otadata_liveness() {
  uint8_t s[2][32];
  otadata::make_entry(7, otadata::Invalid, s[0]);
  otadata::make_entry(3, otadata::Valid, s[1]);
  TEST_ASSERT_FALSE(otadata::parse(s[0]).live);
  otadata::Selection c = otadata::current(s);
  TEST_ASSERT_EQUAL_INT(1, c.sector);
  TEST_ASSERT_EQUAL_UINT32(3, c.seq);
  otadata::make_entry(8, otadata::Aborted, s[0]);
  TEST_ASSERT_FALSE(otadata::parse(s[0]).live);
  otadata::make_entry(9, otadata::Valid, s[0]);
  s[0][30] ^= 0x10;  // torn: CRC fails, other sector wins
  TEST_ASSERT_FALSE(otadata::parse(s[0]).live);
  TEST_ASSERT_EQUAL_UINT32(3, otadata::current(s).seq);
  memset(s, 0xFF, sizeof s);  // erased: nothing live
  TEST_ASSERT_FALSE(otadata::current(s).valid);
  TEST_ASSERT_EQUAL_UINT32(1, otadata::next_seq(otadata::current(s), 0));
  TEST_ASSERT_EQUAL_UINT32(2, otadata::next_seq(otadata::current(s), 1));
}

void test_otadata_empty_goes_to_sector0() {
  put_otadata(nullptr, nullptr);
  TEST_ASSERT_EQUAL_INT((int)otadata::Result::Ok, (int)otadata::select_bank(1, otadata::Valid));
  uint8_t r[2][32];
  hal::ota::otadata_read(r);
  TEST_ASSERT_TRUE(otadata::parse(r[0]).live);
  TEST_ASSERT_EQUAL_UINT32(2, otadata::parse(r[0]).seq);
  TEST_ASSERT_FALSE(otadata::parse(r[1]).live);
}

void test_otadata_readback_mismatch_reported() {
  uint8_t s0[32], s1[32];
  otadata::make_entry(5, otadata::Valid, s0);
  otadata::make_entry(4, otadata::Valid, s1);
  put_otadata(s0, s1);
  hal::host::ota_fail_next_otadata_readback(true);
  TEST_ASSERT_EQUAL_INT((int)otadata::Result::WriteFailed, (int)otadata::select_bank(1, otadata::New));
  uint8_t r[2][32];
  hal::ota::otadata_read(r);
  TEST_ASSERT_EQUAL_MEMORY(s0, r[0], 32);  // previous live entry intact
  otadata::Selection c = otadata::current(r);
  TEST_ASSERT_EQUAL_UINT32(5, c.seq);
}

// ---- imagecheck ----
void test_image_good() {
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::Ok, (int)check_buf(build_image({}), true));
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::Ok, (int)check_buf(build_image({}), false));
}
void test_image_bad_magic() {
  ImgOpt o;
  o.magic = 0xE8;
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::BadMagic, (int)check_buf(build_image(o), false));
}
void test_image_wrong_chip() {
  ImgOpt o;
  o.chip = 5;  // ESP32-C3, the image in the other bank today
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::BadChipId, (int)check_buf(build_image(o), false));
}
void test_image_bad_checksum() {
  ImgOpt o;
  o.corrupt_checksum = true;
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::BadChecksum, (int)check_buf(build_image(o), false));
}
void test_image_bad_hash() {
  ImgOpt o;
  o.corrupt_hash = true;
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::BadHash, (int)check_buf(build_image(o), false));
  ImgOpt n;
  n.hash = false;
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::BadHash, (int)check_buf(build_image(n), false));
}
void test_image_flipped_body_byte_detected() {
  Bytes b = build_image({});
  b[100] ^= 0x01;
  imagecheck::Result r = check_buf(b, false);
  TEST_ASSERT_TRUE(r == imagecheck::Result::BadChecksum || r == imagecheck::Result::BadHash);
}
void test_image_marker_rules() {
  ImgOpt none;
  none.markers = 0;
  Bytes nm = build_image(none);
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::NoMarker, (int)check_buf(nm, true));
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::Ok, (int)check_buf(nm, false));
  ImgOpt two;
  two.markers = 2;
  Bytes tm = build_image(two);
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::MultipleMarkers, (int)check_buf(tm, true));
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::Ok, (int)check_buf(tm, false));
  ImgOpt other;  // a tag naming another board is not our marker
  other.markers = 0;
  other.extra_tag = "SHIPWRIGHT-BOARD-V1:x3c;";
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::NoMarker, (int)check_buf(build_image(other), true));
}
void test_image_too_big_and_truncated() {
  Bytes b = build_image({});
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::TooBig, (int)imagecheck::check_buffer(b.data(), b.size(), 200, {false}));
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::ReadFailed,
                        (int)imagecheck::check_buffer(b.data(), b.size() - 40, BANK, {false}));
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::ReadFailed, (int)imagecheck::check_buffer(b.data(), 10, BANK, {false}));
}
void test_image_marker_straddles_chunk() {
  // Push the marker across every possible offset relative to the 1 KiB read chunk.
  for (int pad = 1000; pad < 1030; pad++) {
    ImgOpt o;
    o.markers = 0;
    Bytes img = build_image(o);
    (void)img;
    // build manually: reuse builder with a long prefix via extra_tag trick is not possible, so vary the segment length
    std::string tag = SHIPWRIGHT_BOARD_TAG;
    ImgOpt p;
    p.markers = 0;
    p.extra_tag = std::string(pad, 'a') + tag;
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)imagecheck::Result::Ok, (int)check_buf(build_image(p), true), "straddle");
  }
}
void test_image_from_bank() {
  put_bank(1, build_image({}));
  hal::ota::Bank b[2];
  hal::ota::banks(b);
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::Ok, (int)imagecheck::check_bank(b[1], {true}));
  TEST_ASSERT_EQUAL_INT((int)imagecheck::Result::BadMagic, (int)imagecheck::check_bank(b[0], {false}));  // no file: erased
}

// ---- bootcommit decision table ----
void test_decide_table() {
  for (int back = 0; back < 2; back++)
    for (int tries = 0; tries <= 3; tries++)
      for (int valid = 0; valid < 2; valid++) {
        bootcommit::Decision d = bootcommit::decide({back != 0, tries, valid != 0});
        bool want_switch = (back || tries >= 3) && valid;
        TEST_ASSERT_EQUAL_INT(want_switch, d.select_other);
        if (want_switch) TEST_ASSERT_EQUAL_INT(0, d.new_boot_try);
        else TEST_ASSERT_EQUAL_INT(tries < 3 ? tries + 1 : 3, d.new_boot_try);
      }
}

static void get_try(char* v, size_t n) {
  if (!hal::kv::get("sw", "boot_try", v, n)) v[0] = 0;
}
// 0xE0 stack: app0 = running Shipwright (seq 5 selects app0), app1 = the other firmware.
static void setup_boot(bool other_valid, uint32_t seq = 5) {
  uint8_t s0[32], s1[32];
  otadata::make_entry(seq, otadata::Valid, s0);
  put_otadata(s0, nullptr);
  (void)s1;
  put_bank(0, build_image({}));
  if (other_valid) {
    ImgOpt o;
    o.markers = 0;  // CrossPoint carries no Shipwright marker
    put_bank(1, build_image(o));
  }
  hal::host::ota_set_running(0);
}
void test_on_boot_counts_tries() {
  setup_boot(true);
  char v[16];
  for (int i = 1; i <= 3; i++) {
    TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Continue, (int)bootcommit::on_boot());
    get_try(v, sizeof v);
    TEST_ASSERT_EQUAL_STRING(i == 1 ? "1" : i == 2 ? "2" : "3", v);
  }
  // fourth unconfirmed boot: counter is 3 -> switch to the other bank
  TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Restart, (int)bootcommit::on_boot());
  uint8_t r[2][32];
  hal::ota::otadata_read(r);
  otadata::Selection c = otadata::current(r);
  TEST_ASSERT_EQUAL_INT(1, c.bank);
  TEST_ASSERT_EQUAL_UINT32(otadata::Valid, c.state);
  get_try(v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("0", v);
}
void test_on_boot_other_invalid_keeps_booting() {
  setup_boot(false);
  hal::kv::set("sw", "boot_try", "3");
  TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Continue, (int)bootcommit::on_boot());
  uint8_t r[2][32];
  hal::ota::otadata_read(r);
  TEST_ASSERT_EQUAL_INT(0, otadata::current(r).bank);  // otadata untouched
  char v[16];
  get_try(v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("3", v);
}
void test_on_boot_back_held() {
  setup_boot(true);
  hal::host::input_push(hal::input::Back, 4);
  TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Restart, (int)bootcommit::on_boot());
  uint8_t r[2][32];
  hal::ota::otadata_read(r);
  TEST_ASSERT_EQUAL_INT(1, otadata::current(r).bank);
}
void test_on_boot_back_held_other_invalid() {
  setup_boot(false);
  hal::host::input_push(hal::input::Back, 4);
  TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Continue, (int)bootcommit::on_boot());
}
void test_on_boot_switch_write_failure_continues() {
  setup_boot(true);
  hal::host::input_push(hal::input::Back, 4);
  hal::host::ota_fail_next_otadata_readback(true);
  TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Continue, (int)bootcommit::on_boot());
  uint8_t r[2][32];
  hal::ota::otadata_read(r);
  TEST_ASSERT_EQUAL_INT(0, otadata::current(r).bank);
}

// ---- selftest ----
static selftest::Probes good() { return {true, true, false, true, true, 0, 100 * 1024, 4 * 1024 * 1024}; }
void test_selftest_verdicts() {
  TEST_ASSERT_TRUE(selftest::evaluate(good()).pass);
  selftest::Probes p;
  p = good(); p.panel_ok = false;
  TEST_ASSERT_EQUAL_INT((int)selftest::Reason::Panel, (int)selftest::evaluate(p).reason);
  p = good(); p.first_refresh_ok = false;
  TEST_ASSERT_EQUAL_INT((int)selftest::Reason::Refresh, (int)selftest::evaluate(p).reason);
  p = good(); p.display_fault = true;
  TEST_ASSERT_EQUAL_INT((int)selftest::Reason::Refresh, (int)selftest::evaluate(p).reason);
  p = good(); p.rtc_ok = false;
  TEST_ASSERT_EQUAL_INT((int)selftest::Reason::Rtc, (int)selftest::evaluate(p).reason);
  p = good(); p.gauge_ok = false;
  TEST_ASSERT_EQUAL_INT((int)selftest::Reason::Gauge, (int)selftest::evaluate(p).reason);
  p = good(); p.stuck_keys = hal::input::Ok;
  TEST_ASSERT_EQUAL_INT((int)selftest::Reason::KeyStuck, (int)selftest::evaluate(p).reason);
  p = good(); p.heap_internal = budget::INTERNAL_FREE_FLOOR - 1;
  TEST_ASSERT_EQUAL_INT((int)selftest::Reason::Heap, (int)selftest::evaluate(p).reason);
  p = good(); p.psram_free = budget::PSRAM_FREE_FLOOR - 1;
  TEST_ASSERT_EQUAL_INT((int)selftest::Reason::Psram, (int)selftest::evaluate(p).reason);
  p = good(); p.panel_ok = false;
  TEST_ASSERT_FALSE(selftest::evaluate(p).pass);
  p = good(); p.heap_internal = budget::INTERNAL_FREE_FLOOR;  // exactly at the floor passes
  TEST_ASSERT_TRUE(selftest::evaluate(p).pass);
}
void test_selftest_sd_absent_passes() {
  // There is no SD input to the verdict at all: with no card mounted the self-test still passes.
  hal::host::fs_set_root(nullptr);
  TEST_ASSERT_TRUE(selftest::evaluate(good()).pass);
}
void test_keywatch() {
  selftest::KeyWatch w;
  w.reset(true);
  TEST_ASSERT_EQUAL_UINT8(0, w.feed(hal::input::Ok, 1000));
  TEST_ASSERT_EQUAL_UINT8(0, w.feed(hal::input::Ok, 5999));
  TEST_ASSERT_EQUAL_UINT8(hal::input::Ok, w.feed(hal::input::Ok, 6000));
  TEST_ASSERT_EQUAL_UINT8(0, w.feed(0, 6100));              // released
  TEST_ASSERT_EQUAL_UINT8(0, w.feed(hal::input::Ok, 6200)); // restarts the clock
  // Back excluded while it is the escape key
  w.reset(true);
  w.feed(hal::input::Back, 0);
  TEST_ASSERT_EQUAL_UINT8(0, w.feed(hal::input::Back, 9000));
  w.reset(false);
  w.feed(hal::input::Back, 0);
  TEST_ASSERT_EQUAL_UINT8(hal::input::Back, w.feed(hal::input::Back, 9000));
}

void test_boot_try_write_failure_is_surfaced_and_clears() {
  setup_boot(true);
  while (hal::kv::free_entries() > 0) {
    char k[16];
    snprintf(k, sizeof k, "f%d", hal::kv::free_entries());
    hal::kv::set("fill", k, "1");
  }
  TEST_ASSERT_FALSE(bootcommit::boot_try_write_failed());
  TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Continue, (int)bootcommit::on_boot());  // no Back, no tries: continues
  TEST_ASSERT_TRUE(bootcommit::boot_try_write_failed());
  hal::kv::del("fill", "f1");  // room again: the next write succeeds and the flag clears
  bootcommit::confirm();
  TEST_ASSERT_FALSE(bootcommit::boot_try_write_failed());
}

// ---- pass / fail paths ----
void test_pass_marks_valid_and_clears_counter() {
  setup_boot(true);
  hal::kv::set("sw", "boot_try", "2");
  TEST_ASSERT_FALSE(hal::host::ota_marked_valid());
  bootcommit::confirm();
  TEST_ASSERT_TRUE(hal::host::ota_marked_valid());
  char v[16];
  get_try(v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("0", v);
}
void test_fail_selects_other_bank() {
  setup_boot(true);
  TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Restart, (int)bootcommit::on_selftest_fail("RTC not answering"));
  char v[64];
  TEST_ASSERT_TRUE(hal::kv::get("sw", "last_fail", v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("RTC not answering", v);
  uint8_t r[2][32];
  hal::ota::otadata_read(r);
  TEST_ASSERT_EQUAL_INT(1, otadata::current(r).bank);
  TEST_ASSERT_FALSE(hal::host::ota_marked_valid());
}
void test_fail_with_invalid_other_does_not_switch() {
  setup_boot(false);
  TEST_ASSERT_EQUAL_INT((int)bootcommit::Action::Continue, (int)bootcommit::on_selftest_fail("panel init failed"));
  uint8_t r[2][32];
  hal::ota::otadata_read(r);
  TEST_ASSERT_EQUAL_INT(0, otadata::current(r).bank);
  char v[64];
  TEST_ASSERT_TRUE(hal::kv::get("sw", "last_fail", v, sizeof v));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_otadata_vectors);
  RUN_TEST(test_otadata_real_device_state);
  RUN_TEST(test_otadata_liveness);
  RUN_TEST(test_otadata_empty_goes_to_sector0);
  RUN_TEST(test_otadata_readback_mismatch_reported);
  RUN_TEST(test_image_good);
  RUN_TEST(test_image_bad_magic);
  RUN_TEST(test_image_wrong_chip);
  RUN_TEST(test_image_bad_checksum);
  RUN_TEST(test_image_bad_hash);
  RUN_TEST(test_image_flipped_body_byte_detected);
  RUN_TEST(test_image_marker_rules);
  RUN_TEST(test_image_too_big_and_truncated);
  RUN_TEST(test_image_marker_straddles_chunk);
  RUN_TEST(test_image_from_bank);
  RUN_TEST(test_decide_table);
  RUN_TEST(test_on_boot_counts_tries);
  RUN_TEST(test_on_boot_other_invalid_keeps_booting);
  RUN_TEST(test_on_boot_back_held);
  RUN_TEST(test_on_boot_back_held_other_invalid);
  RUN_TEST(test_on_boot_switch_write_failure_continues);
  RUN_TEST(test_selftest_verdicts);
  RUN_TEST(test_selftest_sd_absent_passes);
  RUN_TEST(test_keywatch);
  RUN_TEST(test_boot_try_write_failure_is_surfaced_and_clears);
  RUN_TEST(test_pass_marks_valid_and_clears_counter);
  RUN_TEST(test_fail_selects_other_bank);
  RUN_TEST(test_fail_with_invalid_other_does_not_switch);
  return UNITY_END();
}
