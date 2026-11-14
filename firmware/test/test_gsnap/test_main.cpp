// test_gsnap (Phase 8 task 8G): the Gmail and Drive snapshot files Harbor pushes (/data/gmail.json, /data/drive.json),
// their tolerant parsers, and the Gmail and Drive viewer screens (goldens: gmail_list, gmail_detail, gmail_empty,
// drive_list, drive_detail, drive_empty). The device never talks to Google: the tests assert no network call is made.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/drive.h"
#include "apps/gmail.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "net/gsnap.h"
#include "sys/settings.h"

namespace sh = apps::shell;
namespace G = net::gsnap;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const int64_t T0 = 1794560400;  // 2026-11-13 09:00 UTC
static std::string g_tmp;

// ---- helpers ----
static void mkdirs_for(const std::string& full) {
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
}
static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  mkdirs_for(full);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static bool get(const std::string& rel, std::string& out) {
  FILE* f = fopen((g_tmp + rel).c_str(), "rb");
  if (!f) return false;
  char b[4096];
  size_t n;
  out.clear();
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  fclose(f);
  return true;
}
static bool exists(const std::string& rel) {
  struct stat st;
  return stat((g_tmp + rel).c_str(), &st) == 0;
}


void setUp() {
  hal::host::reset_all();
  sys::settings::reset();
  apps::gmail::reset();
  apps::drive::reset();
  sh::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/gsnap_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  hal::host::clock_set_rtc_ok(true);
  hal::clock::set(T0);
}
void tearDown() {
  apps::gmail::reset();
  apps::drive::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
}

// ---- goldens ----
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
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  const size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_file(path, now);
    return;
  }
  Bytes want;
  if (!read_file(path, want)) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != now) {
    write_file(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

static void k(Key key, bool held = false) { sh::stack().top()->key(key, held); }
static void draw() { sh::stack().top()->draw(); }

static std::string esc_item(const char* from, const char* subj, const char* snip, long long date) {
  char b[1024];
  snprintf(b, sizeof b, "{\"from\":\"%s\",\"subject\":\"%s\",\"snippet\":\"%s\",\"date\":%lld}", from, subj, snip, date);
  return b;
}

static void seed_mail(int n) {
  static const char* kS[] = {"Your invoice for November", "Lunch on Friday?", "Security alert: new sign-in on a Mac",
                             "Weekly digest: 12 new stories", "Re: draft of the quarterly plan, a long subject line that cannot fit on one row at all"};
  static const char* kF[] = {"Billing Team", "Sam Rivera", "Accounts Notifications", "The Gazette", "Priya Natarajan"};
  std::string j = "{\"v\":1,\"fetched\":" + std::to_string((long long)(T0 - 420)) + ",\"items\":[";
  for (int i = 0; i < n; i++) {
    if (i) j += ",";
    j += esc_item(kF[i % 5], kS[i % 5], "Hi there, this is the first part of the message so you can decide whether to open it on a bigger screen.", (long long)(T0 - 600 - i * 7000));
  }
  j += "]}";
  put("/data/gmail.json", j);
}
static void seed_drive(int n) {
  static const char* kN[] = {"Budget 2027", "Trip itinerary.pdf", "Meeting notes", "Photos from the lake", "Thesis draft v3 final final with a very long file name indeed"};
  static const char* kT[] = {"Sheet", "PDF", "Doc", "Folder", "Doc"};
  static const long long kZ[] = {0, 482113, 0, 0, 3250000};
  std::string j = "{\"v\":1,\"fetched\":" + std::to_string((long long)(T0 - 90)) + ",\"items\":[";
  for (int i = 0; i < n; i++) {
    if (i) j += ",";
    char b[512];
    snprintf(b, sizeof b, "{\"name\":\"%s\",\"type\":\"%s\",\"modified\":%lld,\"size\":%lld}", kN[i % 5], kT[i % 5], (long long)(T0 - 3000 - i * 40000), kZ[i % 5]);
    j += b;
  }
  j += "]}";
  put("/data/drive.json", j);
}

// ---------------------------------------------------------------- parsers
void test_mail_parse_escapes_caps_and_drops() {
  const std::string long_subject(300, 'x');
  std::string j = "{\"v\":1,\"fetched\":1000,\"extra\":{\"a\":[1,2,{\"b\":null}]},\"items\":["
                  "{\"from\":\"A \\u00e9 \\ud83d\\ude00\",\"subject\":\"Line1\\nLine2\\t\\\"q\\\" \\u0001end\",\"snippet\":\"s\",\"date\":1700000000,\"unknown\":[1]},"
                  "{\"from\":\"nosubject\",\"subject\":\"\",\"date\":5},"
                  "{\"subject\":\"" + long_subject + "\",\"date\":null},"
                  "{\"subject\":\"lone surrogate \\ud800 ok\",\"date\":-4}]}";
  G::Mail m[10];
  int n = 0;
  int64_t fetched = 0;
  TEST_ASSERT_TRUE(G::parse_mail(j.data(), j.size(), m, 10, &n, &fetched));
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL_INT64(1000, fetched);
  TEST_ASSERT_EQUAL_STRING("A \xC3\xA9 \xF0\x9F\x98\x80", m[0].from);
  TEST_ASSERT_EQUAL_STRING("Line1 Line2 \"q\"  end", m[0].subject);
  TEST_ASSERT_EQUAL_INT64(1700000000, m[0].date);
  TEST_ASSERT_EQUAL((int)sizeof m[1].subject - 1, (int)strlen(m[1].subject));  // cut, not rejected
  TEST_ASSERT_EQUAL_INT64(0, m[1].date);
  TEST_ASSERT_EQUAL_STRING("", m[1].from);
  TEST_ASSERT_EQUAL_STRING("lone surrogate \xEF\xBF\xBD ok", m[2].subject);
  TEST_ASSERT_EQUAL_INT64(0, m[2].date);  // negative dates are unknown
}

void test_mail_cut_keeps_utf8_whole() {
  std::string subj;
  for (int i = 0; i < 80; i++) subj += "\xC3\xA9";  // 160 bytes of e-acute, cap is 112
  std::string j = "{\"items\":[{\"subject\":\"" + subj + "\"}]}";
  G::Mail m[1];
  int n = 0;
  TEST_ASSERT_TRUE(G::parse_mail(j.data(), j.size(), m, 1, &n, nullptr));
  TEST_ASSERT_EQUAL(1, n);
  const size_t len = strlen(m[0].subject);
  TEST_ASSERT_TRUE(len <= 111);
  TEST_ASSERT_EQUAL(0, (int)(len % 2));  // never half a character
}

void test_parse_rejects_garbage_and_honours_cap() {
  G::Mail m[2];
  int n = -1;
  TEST_ASSERT_FALSE(G::parse_mail("", 0, m, 2, &n, nullptr));
  TEST_ASSERT_FALSE(G::parse_mail("[1,2]", 5, m, 2, &n, nullptr));
  const char* nojs = "{\"v\":1}";
  TEST_ASSERT_FALSE(G::parse_mail(nojs, strlen(nojs), m, 2, &n, nullptr));  // no items array
  const char* trunc = "{\"items\":[{\"subject\":\"a\"},{\"subj";
  TEST_ASSERT_FALSE(G::parse_mail(trunc, strlen(trunc), m, 2, &n, nullptr));
  const char* trail = "{\"items\":[]} junk";
  TEST_ASSERT_FALSE(G::parse_mail(trail, strlen(trail), m, 2, &n, nullptr));
  const char* empty = "{\"items\":[]}";
  TEST_ASSERT_TRUE(G::parse_mail(empty, strlen(empty), m, 2, &n, nullptr));
  TEST_ASSERT_EQUAL(0, n);
  std::string j = "{\"items\":[" + esc_item("a", "one", "", 1) + "," + esc_item("a", "two", "", 2) + "," + esc_item("a", "three", "", 3) + "]}";
  TEST_ASSERT_TRUE(G::parse_mail(j.data(), j.size(), m, 2, &n, nullptr));
  TEST_ASSERT_EQUAL(2, n);
  TEST_ASSERT_EQUAL_STRING("two", m[1].subject);
}

void test_drive_parse() {
  const char* j = "{\"v\":1,\"fetched\":77,\"items\":[{\"name\":\"Budget\",\"type\":\"Sheet\",\"modified\":1700000000,\"size\":null},"
                  "{\"name\":\"\",\"type\":\"Doc\"},{\"name\":\"Big.zip\",\"type\":\"ZIP\",\"modified\":\"nope\",\"size\":2.5e6}]}";
  G::File f[5];
  int n = 0;
  int64_t fetched = 0;
  TEST_ASSERT_TRUE(G::parse_drive(j, strlen(j), f, 5, &n, &fetched));
  TEST_ASSERT_EQUAL(2, n);
  TEST_ASSERT_EQUAL_INT64(77, fetched);
  TEST_ASSERT_EQUAL_STRING("Budget", f[0].name);
  TEST_ASSERT_EQUAL_INT64(0, f[0].size);
  TEST_ASSERT_EQUAL_INT64(1700000000, f[0].modified);
  TEST_ASSERT_EQUAL_INT64(2500000, f[1].size);
  TEST_ASSERT_EQUAL_INT64(0, f[1].modified);
}

void test_load_files_missing_corrupt_and_oversize() {
  G::Mail m[G::kMaxMail];
  int n = 0;
  TEST_ASSERT_FALSE(G::load_mail(m, G::kMaxMail, &n, nullptr));  // missing
  put("/data/gmail.json", "{not json");
  TEST_ASSERT_FALSE(G::load_mail(m, G::kMaxMail, &n, nullptr));
  put("/data/gmail.json", std::string(G::kMaxDoc + 10, ' '));
  TEST_ASSERT_FALSE(G::load_mail(m, G::kMaxMail, &n, nullptr));
  seed_mail(40);
  TEST_ASSERT_TRUE(G::load_mail(m, G::kMaxMail, &n, nullptr));
  TEST_ASSERT_EQUAL(G::kMaxMail, n);  // capped at 30
}

// ---------------------------------------------------------------- Gmail screen
static void open_gmail() {
  sh::push(&sh::home_screen);
  sh::push(&apps::gmail::gmail_screen);
}

void test_gmail_list_detail_and_nav() {
  seed_mail(5);
  open_gmail();
  TEST_ASSERT_EQUAL(5, apps::gmail::count());
  TEST_ASSERT_EQUAL(0, apps::gmail::selected());
  draw();
  check_golden("gmail_list");
  k(Key::Next);
  TEST_ASSERT_EQUAL(1, apps::gmail::selected());
  k(Key::Prev);
  k(Key::Prev);
  TEST_ASSERT_EQUAL(4, apps::gmail::selected());  // wraps
  k(Key::Ok);
  TEST_ASSERT_TRUE(apps::gmail::in_detail());
  draw();
  check_golden("gmail_detail");
  k(Key::Next);  // neighbouring message
  TEST_ASSERT_EQUAL(0, apps::gmail::selected());
  TEST_ASSERT_TRUE(apps::gmail::in_detail());
  k(Key::Back);  // detail -> list
  TEST_ASSERT_FALSE(apps::gmail::in_detail());
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::gmail::gmail_screen);
  k(Key::Back);  // list -> home
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());  // never touches the network
}

void test_gmail_empty_and_no_card() {
  open_gmail();
  TEST_ASSERT_EQUAL(0, apps::gmail::count());
  draw();
  check_golden("gmail_empty");
  k(Key::Ok);  // nothing to open
  k(Key::Next);
  TEST_ASSERT_FALSE(apps::gmail::in_detail());
  TEST_ASSERT_TRUE(sh::stack().top() == &apps::gmail::gmail_screen);
}

void test_gmail_psram_freed_on_leave() {
  seed_mail(5);
  sh::push(&sh::home_screen);  // Home keeps its own blocks
  const uint32_t before = hal::power::psram_free();
  sh::push(&apps::gmail::gmail_screen);
  TEST_ASSERT_EQUAL(5, apps::gmail::count());  // (Home frees its blocks while covered, so compare after leaving)
  k(Key::Back);
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
}

void test_gmail_reload_on_reenter_shows_new_snapshot() {
  seed_mail(2);
  open_gmail();
  TEST_ASSERT_EQUAL(2, apps::gmail::count());
  k(Key::Back);
  seed_mail(4);  // Harbor pushed again
  sh::push(&apps::gmail::gmail_screen);
  TEST_ASSERT_EQUAL(4, apps::gmail::count());
}

// ---------------------------------------------------------------- Drive screen
static void open_drive() {
  sh::push(&sh::home_screen);
  sh::push(&apps::drive::drive_screen);
}

void test_drive_list_detail_and_nav() {
  seed_drive(5);
  open_drive();
  TEST_ASSERT_EQUAL(5, apps::drive::count());
  draw();
  check_golden("drive_list");
  k(Key::Next);
  k(Key::Ok);
  TEST_ASSERT_TRUE(apps::drive::in_detail());
  TEST_ASSERT_EQUAL_STRING("Trip itinerary.pdf", apps::drive::name(apps::drive::selected()));
  draw();
  check_golden("drive_detail");
  k(Key::Back);
  TEST_ASSERT_FALSE(apps::drive::in_detail());
  k(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_drive_empty_and_psram() {
  seed_drive(3);
  sh::push(&sh::home_screen);
  const uint32_t before = hal::power::psram_free();
  sh::push(&apps::drive::drive_screen);
  TEST_ASSERT_EQUAL(3, apps::drive::count());
  k(Key::Back);
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
  unlink((g_tmp + "/data/drive.json").c_str());
  sh::reset();
  open_drive();
  TEST_ASSERT_EQUAL(0, apps::drive::count());
  draw();
  check_golden("drive_empty");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_mail_parse_escapes_caps_and_drops);
  RUN_TEST(test_mail_cut_keeps_utf8_whole);
  RUN_TEST(test_parse_rejects_garbage_and_honours_cap);
  RUN_TEST(test_drive_parse);
  RUN_TEST(test_load_files_missing_corrupt_and_oversize);
  RUN_TEST(test_gmail_list_detail_and_nav);
  RUN_TEST(test_gmail_empty_and_no_card);
  RUN_TEST(test_gmail_psram_freed_on_leave);
  RUN_TEST(test_gmail_reload_on_reenter_shows_new_snapshot);
  RUN_TEST(test_drive_list_detail_and_nav);
  RUN_TEST(test_drive_empty_and_psram);
  return UNITY_END();
}
