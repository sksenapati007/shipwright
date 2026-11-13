// test_lock_art (Phase 4.5 L3): the committed lock-screen ship art parses through gfx::sbm, re-encodes byte-identically,
// draws, and matches the golden lock_art.png (byte-compared; mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites).
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "gfx/lock_art.h"
#include "gfx/png_out.h"
#include "gfx/sbm.h"
#include "gfx/target.h"

typedef std::vector<uint8_t> Bytes;

void setUp() {}
void tearDown() {}

static bool read_file(const std::string& p, Bytes& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[4096];
  size_t n;
  out.clear();
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
  fclose(f);
  return true;
}
static void write_file(const std::string& p, const Bytes& b) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}

void test_parses_with_expected_size() {
  gfx::Sbm s;
  TEST_ASSERT_TRUE(gfx::sbm_parse(gfx::LOCK_ART_SBM, gfx::LOCK_ART_SBM_LEN, &s));
  TEST_ASSERT_EQUAL_INT(400, s.w);
  TEST_ASSERT_EQUAL_INT(380, s.h);
  TEST_ASSERT_EQUAL_UINT32(gfx::sbm_size(400, 380), gfx::LOCK_ART_SBM_LEN);
  TEST_ASSERT_TRUE(s.w <= gfx::SBM_MAX_W && s.h <= gfx::SBM_MAX_H);
}

void test_round_trip() {
  gfx::Sbm s;
  TEST_ASSERT_TRUE(gfx::sbm_parse(gfx::LOCK_ART_SBM, gfx::LOCK_ART_SBM_LEN, &s));
  Bytes out(gfx::sbm_size(s.w, s.h));
  TEST_ASSERT_EQUAL_UINT32(out.size(), gfx::sbm_encode(s.rows, s.w, s.h, out.data(), out.size()));
  TEST_ASSERT_EQUAL_INT(0, memcmp(out.data(), gfx::LOCK_ART_SBM, out.size()));
}

void test_has_ink_and_paper() {
  gfx::Sbm s;
  TEST_ASSERT_TRUE(gfx::sbm_parse(gfx::LOCK_ART_SBM, gfx::LOCK_ART_SBM_LEN, &s));
  long black = 0, total = (long)s.w * s.h;
  for (int y = 0; y < s.h; y++)
    for (int x = 0; x < s.w; x++) black += !((s.rows[y * s.stride + (x >> 3)] >> (7 - (x & 7))) & 1);
  TEST_ASSERT_TRUE(black > total / 10);  // not blank
  TEST_ASSERT_TRUE(black < total / 2);   // mostly paper
}

void test_golden() {
  gfx::Sbm s;
  TEST_ASSERT_TRUE(gfx::sbm_parse(gfx::LOCK_ART_SBM, gfx::LOCK_ART_SBM_LEN, &s));
  static uint8_t fb[gfx::NATIVE_STRIDE * gfx::NATIVE_H];
  memset(fb, 0xFF, sizeof fb);
  gfx::Target t(fb, board::UiOrientation::Portrait);
  TEST_ASSERT_TRUE(gfx::sbm_draw_centered(t, s));
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(fb, logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  const size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = "test/golden/lock_art.png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_file(path, now);
    return;
  }
  Bytes want;
  if (!read_file(path, want)) {
    write_file("test/golden/lock_art.actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_file("test/golden/lock_art.actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see lock_art.actual.png");
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_parses_with_expected_size);
  RUN_TEST(test_round_trip);
  RUN_TEST(test_has_ink_and_paper);
  RUN_TEST(test_golden);
  return UNITY_END();
}
