// test_usage (Phase 10, task H1): the launch-score table behind Home's "Frequent" section. Decay (14-day half-life,
// whole days, integer rounding), the 32-entry cap, the threshold, tie-break, the unset clock, the JSON file (round trip,
// corruption tolerated) and the one-write-per-launch card path.
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>

#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "sys/fsutil.h"
#include "sys/usage.h"

namespace U = sys::usage;
static std::string g_tmp;

void setUp() {
  hal::host::reset_all();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/usage_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::clock::set(1794571200);  // 2026-11-12, day 20769
}
void tearDown() {
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
}
static void mount_card() {
  mkdir((g_tmp + "/sd").c_str(), 0755);
  hal::host::fs_set_root((g_tmp + "/sd").c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}

static const uint32_t D = 20000;  // an arbitrary day

void test_decay_half_life_and_rounding() {
  TEST_ASSERT_EQUAL_UINT32(1000, U::decay(1000, 0));
  TEST_ASSERT_EQUAL_UINT32(500, U::decay(1000, 14));   // exactly one half-life
  TEST_ASSERT_EQUAL_UINT32(250, U::decay(1000, 28));
  TEST_ASSERT_EQUAL_UINT32(125, U::decay(1000, 42));
  TEST_ASSERT_EQUAL_UINT32(951, U::decay(1000, 1));    // 2^(-1/14), floored
  TEST_ASSERT_EQUAL_UINT32(707, U::decay(1000, 7));    // 2^(-1/2)
  TEST_ASSERT_EQUAL_UINT32(353, U::decay(1000, 21));   // 2^(-3/2)
  TEST_ASSERT_EQUAL_UINT32(0, U::decay(1000, 14 * 40));
  TEST_ASSERT_EQUAL_UINT32(0, U::decay(0, 5));
  uint32_t prev = 5000;  // never grows with the days
  for (uint32_t d = 1; d < 200; d++) {
    const uint32_t v = U::decay(5000, d);
    TEST_ASSERT_TRUE(v <= prev);
    prev = v;
  }
}

void test_bump_adds_one_launch_and_decays_lazily() {
  U::Table t;
  TEST_ASSERT_TRUE(U::bump(t, "Clock", D));
  TEST_ASSERT_TRUE(U::bump(t, "Clock", D));
  TEST_ASSERT_TRUE(U::bump(t, "Clock", D));
  TEST_ASSERT_EQUAL(1, t.n);
  TEST_ASSERT_EQUAL_UINT32(3000, t.e[0].score);
  TEST_ASSERT_EQUAL_UINT32(1500, U::effective(t.e[0], D + 14));  // read decays, the table is untouched
  TEST_ASSERT_EQUAL_UINT32(3000, t.e[0].score);
  TEST_ASSERT_TRUE(U::bump(t, "Clock", D + 14));  // update decays, then adds
  TEST_ASSERT_EQUAL_UINT32(2500, t.e[0].score);
  TEST_ASSERT_EQUAL_UINT32(D + 14, t.e[0].day);
  TEST_ASSERT_FALSE(U::bump(t, "", D));
  std::string longid(64, 'x');
  TEST_ASSERT_FALSE(U::bump(t, longid.c_str(), D));
  TEST_ASSERT_EQUAL(1, t.n);
}

void test_cap_drops_the_lowest() {
  U::Table t;
  char id[16];
  for (int i = 0; i < U::kMaxEntries; i++) {
    snprintf(id, sizeof id, "app%02d", i);
    for (int k = 0; k <= i % 5; k++) U::bump(t, id, D);  // scores 1..5 launches
  }
  TEST_ASSERT_EQUAL(U::kMaxEntries, t.n);
  U::bump(t, "app03", D);  // an already-listed id never adds an entry
  TEST_ASSERT_EQUAL(U::kMaxEntries, t.n);
  U::bump(t, "newcomer", D);
  TEST_ASSERT_EQUAL(U::kMaxEntries, t.n);
  bool has_new = false;
  int ones = 0;
  for (int i = 0; i < t.n; i++) {
    has_new |= !strcmp(t.e[i].id, "newcomer");
    ones += !strcmp(t.e[i].id, "app00") || !strcmp(t.e[i].id, "app05") || !strcmp(t.e[i].id, "app10");
  }
  TEST_ASSERT_TRUE(has_new);
  // app00 had one launch and the oldest seq among the lowest: it is the one dropped.
  for (int i = 0; i < t.n; i++) TEST_ASSERT_TRUE(strcmp(t.e[i].id, "app00") != 0);
  TEST_ASSERT_EQUAL(2, ones);
}

void test_threshold_fresh_install_and_ordering() {
  U::Table t;
  U::Ranked r[U::kMaxEntries];
  TEST_ASSERT_EQUAL(0, U::rank(t, D, r, U::kMaxEntries));  // fresh install
  U::bump(t, "Clock", D);
  TEST_ASSERT_EQUAL(0, U::rank(t, D, r, U::kMaxEntries));  // one launch is below the threshold
  U::bump(t, "Clock", D);
  TEST_ASSERT_EQUAL(1, U::rank(t, D, r, U::kMaxEntries));  // two launches qualify
  TEST_ASSERT_EQUAL(0, U::rank(t, D + 14, r, U::kMaxEntries));  // 2000 -> 1000 after a half-life
  TEST_ASSERT_EQUAL(1, U::rank(t, D + 5, r, U::kMaxEntries));   // still frequent a few days later
  // Score first, then the tie-break: equal scores, most recent launch first.
  U::bump(t, "Timer", D);
  U::bump(t, "Timer", D);
  U::bump(t, "Files", D);
  U::bump(t, "Files", D);
  U::bump(t, "Files", D);
  const int n = U::rank(t, D, r, U::kMaxEntries);
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL_STRING("Files", r[0].id);
  TEST_ASSERT_EQUAL_STRING("Timer", r[1].id);  // tie with Clock at 2000, launched later
  TEST_ASSERT_EQUAL_STRING("Clock", r[2].id);
  TEST_ASSERT_EQUAL_UINT32(3000, r[0].score);
  TEST_ASSERT_EQUAL(2, U::rank(t, D, r, 2));  // cap on the output
  // Old habits fade: a recent pair beats an old triple.
  U::bump(t, "Notes", D + 30);
  U::bump(t, "Notes", D + 30);
  const int m = U::rank(t, D + 30, r, U::kMaxEntries);
  TEST_ASSERT_EQUAL_STRING("Notes", r[0].id);
  TEST_ASSERT_EQUAL(1, m);  // the 30-day-old items fell under the threshold
}

void test_unset_clock_means_no_decay() {
  U::Table t;
  U::bump(t, "Clock", 0);
  U::bump(t, "Clock", 0);
  TEST_ASSERT_EQUAL_UINT32(2000, U::effective(t.e[0], 0));
  TEST_ASSERT_EQUAL_UINT32(2000, U::effective(t.e[0], 30000));  // entry has no day: never decays
  U::bump(t, "Clock", 30000);  // the clock got set: stamped, no sudden wipe
  TEST_ASSERT_EQUAL_UINT32(3000, t.e[0].score);
  TEST_ASSERT_EQUAL_UINT32(3000, U::effective(t.e[0], 29000));  // clock went backwards: no decay, no underflow
}

void test_json_round_trip_and_corruption() {
  U::Table t;
  U::bump(t, "Clock", D);
  U::bump(t, "Clock", D);
  U::bump(t, "my \"game\".lua", D + 1);
  U::bump(t, "back\\slash.lua", D + 2);
  const std::string j = U::serialize(t);
  U::Table u;
  TEST_ASSERT_TRUE(U::parse(j.data(), j.size(), u));
  TEST_ASSERT_EQUAL(t.n, u.n);
  TEST_ASSERT_EQUAL_UINT32(t.seq, u.seq);
  for (int i = 0; i < t.n; i++) {
    TEST_ASSERT_EQUAL_STRING(t.e[i].id, u.e[i].id);
    TEST_ASSERT_EQUAL_UINT32(t.e[i].score, u.e[i].score);
    TEST_ASSERT_EQUAL_UINT32(t.e[i].day, u.e[i].day);
    TEST_ASSERT_EQUAL_UINT32(t.e[i].seq, u.e[i].seq);
  }
  const char* bad[] = {"", "{", "not json", "{\"v\":2,\"q\":0,\"e\":[]}", "{\"v\":1,\"q\":0,\"e\":[[\"a\",1,2]]}",
                       "{\"v\":1,\"q\":1,\"e\":[[\"a\",1,2,3]]}",         // seq above the counter
                       "{\"v\":1,\"q\":9,\"e\":[[\"a\",-1,2,3]]}", "{\"v\":1,\"q\":9,\"e\":[[\"a\",1,2,3],[\"a\",1,2,3]]}",
                       "{\"v\":1,\"q\":9,\"e\":[[\"\",1,2,3]]}", "{\"v\":1,\"q\":9,\"e\":[[\"a\",99999999999,2,3]]}",
                       "{\"v\":1,\"q\":9,\"e\":[[\"a\",1,2,3]]} junk", "{\"v\":1,\"q\":9,\"e\":[[\"a\\u0041\",1,2,3]]}",
                       "{\"v\":1,\"q\":9,\"e\":[[\"a\",2000000,2,3]]}"};  // score over the cap
  for (const char* b : bad) {
    U::Table x;
    x.n = 3;
    TEST_ASSERT_FALSE_MESSAGE(U::parse(b, strlen(b), x), b);
    TEST_ASSERT_EQUAL_MESSAGE(0, x.n, b);  // never half-loaded
  }
  const char* empty = "{\"v\":1,\"q\":0,\"e\":[]}";
  TEST_ASSERT_TRUE(U::parse(empty, strlen(empty), u));
  TEST_ASSERT_EQUAL(0, u.n);
}

void test_card_file_persists_and_bad_json_reads_empty() {
  TEST_ASSERT_FALSE(U::record_launch("Clock"));  // no card: nothing written, nothing thrown
  mount_card();
  TEST_ASSERT_TRUE(U::record_launch("Clock"));
  TEST_ASSERT_TRUE(U::record_launch("Clock"));
  TEST_ASSERT_TRUE(U::record_launch("Timer"));
  TEST_ASSERT_TRUE(hal::fs::exists(U::PATH));
  U::Ranked r[U::kMaxEntries];
  TEST_ASSERT_EQUAL(1, U::load_ranked(r, U::kMaxEntries));  // "reboot": a fresh read of the card file
  TEST_ASSERT_EQUAL_STRING("Clock", r[0].id);
  // Corrupt file: empty, and the next launch starts a clean table.
  const char* junk = "{{{ not json";
  TEST_ASSERT_TRUE(sys::fsutil::write_atomic(U::PATH, junk, strlen(junk)));
  TEST_ASSERT_EQUAL(0, U::load_ranked(r, U::kMaxEntries));
  TEST_ASSERT_TRUE(U::record_launch("Files"));
  U::Table t;
  TEST_ASSERT_TRUE(U::load(t));
  TEST_ASSERT_EQUAL(1, t.n);
  TEST_ASSERT_EQUAL_STRING("Files", t.e[0].id);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_decay_half_life_and_rounding);
  RUN_TEST(test_bump_adds_one_launch_and_decays_lazily);
  RUN_TEST(test_cap_drops_the_lowest);
  RUN_TEST(test_threshold_fresh_install_and_ordering);
  RUN_TEST(test_unset_clock_means_no_decay);
  RUN_TEST(test_json_round_trip_and_corruption);
  RUN_TEST(test_card_file_persists_and_bad_json_reads_empty);
  return UNITY_END();
}
