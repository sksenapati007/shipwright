// test_lockscreen (Phase 8 task 8L): Settings > Lock screen, the seven lock pages (goldens), the footer, the sleep-time
// redraw, the timer-wake schedule, and the QUIET WAKE: a timer wake that refreshes a live page and sleeps again with no
// launcher UI, while the S5 self-test still completes (boot_try cleared, image confirmed), Back-at-boot still rolls back,
// Power cancels it, and the resume slot survives. Goldens: test/golden/lock_*.png (byte-compared; a mismatch writes
// <name>.actual.png; UPDATE_GOLDEN=1 rewrites).
#include <climits>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/lockscreen.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/host/wake_hooks.h"
#include "hal/kv.h"
#include "hal/wake.h"
#include "net/feeds.h"
#include "net/openmeteo.h"
#include "sys/alarm.h"
#include "sys/focuslog.h"
#include "sys/otadata.h"
#include "sys/perf.h"
#include "sys/quietwake.h"
#include "sys/radio.h"
#include "sys/reminders.h"
#include "sys/safemode.h"
#include "sys/secrets.h"
#include "sys/settings.h"
#include "sys/sleep.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

namespace H = hal::host;
namespace Q = sys::quietwake;
namespace sh = apps::shell;
namespace ls = apps::lockscreen;
using input::Key;
typedef std::vector<uint8_t> Bytes;

constexpr int64_t T0 = 1794571200;  // 2026-11-13 12:00:00 UTC, a Friday
static std::string g_sd, g_ota;

// ---------------------------------------------------------------- files and goldens
static void mkdirs_for(const std::string& full) {
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
}
static void write_file(const std::string& p, const Bytes& b) {
  mkdirs_for(p);
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return;
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void put(const std::string& rel, const std::string& data) { write_file(g_sd + rel, Bytes(data.begin(), data.end())); }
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
static std::string slurp(const std::string& rel) {
  Bytes b;
  if (!read_file(g_sd + rel, b)) return "";
  return std::string(b.begin(), b.end());
}
static bool exists(const std::string& rel) {
  struct stat st;
  return stat((g_sd + rel).c_str(), &st) == 0;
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

// ---------------------------------------------------------------- fixtures
struct Fx {
  std::string url, body;
  int status;
};
static std::vector<Fx> g_fx;
static void fx_add(const std::string& url, const std::string& body, int status = 200) {
  g_fx.push_back({url, body, status});
}
static void fx_flush() {
  std::string js = "{";
  for (size_t i = 0; i < g_fx.size(); i++) {
    char name[32];
    snprintf(name, sizeof name, "/fx/f%zu.bin", i);
    put(name, g_fx[i].body);
    char buf[64];
    snprintf(buf, sizeof buf, "\"status\":%d,\"file\":\"f%zu.bin\"", g_fx[i].status, i);
    js += (i ? "," : "") + std::string("\"") + g_fx[i].url + "\":{" + buf + "}";
  }
  js += "}";
  put("/fx/fixtures.json", js);
  TEST_ASSERT_TRUE(H::net_load_fixtures((g_sd + "/fx/fixtures.json").c_str()));
}

static const char* kRss =
    "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>Harbor Times</title>"
    "<item><title>Tall ships gather for the autumn regatta in the old harbour</title><link>https://news.example/a</link>"
    "<pubDate>Fri, 13 Nov 2026 11:30:00 GMT</pubDate></item>"
    "<item><title>Ferry timetable changes from Monday</title><link>https://news.example/b</link>"
    "<pubDate>Fri, 13 Nov 2026 09:00:00 GMT</pubDate></item>"
    "<item><title>Library extends its opening hours</title><link>https://news.example/c</link>"
    "<pubDate>Thu, 12 Nov 2026 18:00:00 GMT</pubDate></item></channel></rss>";

static const char* kIssues =
    "{\"total_count\":3,\"items\":["
    "{\"url\":\"https://api.github.com/repos/acme/ship/issues/42\",\"repository_url\":\"https://api.github.com/repos/acme/ship\","
    "\"number\":42,\"title\":\"Rudder jams in heavy weather\",\"state\":\"open\"},"
    "{\"repository_url\":\"https://api.github.com/repos/acme/harbor\",\"number\":7,"
    "\"title\":\"Add a \\\"quiet hours\\\" switch to the lock screen\"},"
    "{\"repository_url\":\"https://api.github.com/repos/acme/dock\",\"number\":101,\"title\":\"Catalogue refresh is slow\"}]}";

static void setup_news() {
  put("/data/feeds.json", "{\"v\":1,\"feeds\":[{\"name\":\"Harbor Times\",\"url\":\"https://news.example/feed.xml\"}]}");
  fx_add("https://news.example/feed.xml", kRss);
  fx_flush();
}
static void link_github() {
  TEST_ASSERT_EQUAL((int)sys::secrets::Result::Ok,
                    (int)sys::secrets::acct_put_bearer("acct.github", "GitHub", "api.github.com", "tok_secret_1", T0));
}
static void saved_wifi() {
  TEST_ASSERT_EQUAL((int)sys::secrets::Result::Ok, (int)sys::secrets::wifi_save("HomeNet", "password1"));
  hal::net::Ap ap{};
  snprintf(ap.ssid, sizeof ap.ssid, "HomeNet");
  ap.rssi = -50;
  H::net_set_aps({ap});
}
static void use_mode(Q::Mode m) {
  Q::set_mode(m);
  sys::settings::save();
}

// ---------------------------------------------------------------- S5 plumbing (as in test_alarm)
static Bytes build_image(int markers) {
  Bytes seg;
  for (int i = 0; i < 300; i++) seg.push_back((uint8_t)(i * 7 + 3));
  std::string tag = SHIPWRIGHT_BOARD_TAG;
  for (int m = 0; m < markers; m++) {
    seg.push_back('.');
    seg.insert(seg.end(), tag.begin(), tag.end());
    seg.push_back(0);
  }
  while (seg.size() % 4) seg.push_back(0);
  Bytes img(24, 0);
  img[0] = 0xE9;
  img[1] = 1;
  img[12] = 9;
  img[23] = 1;
  uint32_t load = 0x3C010020, len = (uint32_t)seg.size();
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(load >> (8 * i)));
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(len >> (8 * i)));
  img.insert(img.end(), seg.begin(), seg.end());
  uint8_t x = 0xEF;
  for (uint8_t b : seg) x ^= b;
  while ((img.size() & 15) != 15) img.push_back(0);
  img.push_back(x);
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, img.data(), img.size());
  uint8_t h[32];
  sha256_final(&c, h);
  img.insert(img.end(), h, h + 32);
  return img;
}
static void setup_banks() {
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/lockota_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_ota = d;
  H::ota_set_dir(g_ota.c_str());
  write_file(g_ota + "/app1.bin", build_image(1));
  write_file(g_ota + "/app0.bin", build_image(0));
  Bytes od(0x2000, 0xFF);
  uint8_t e[32];
  sys::otadata::make_entry(6, sys::otadata::New, e);
  memcpy(od.data() + 0x1000, e, 32);
  write_file(g_ota + "/otadata.bin", od);
  H::ota_set_running(1);
}
static int boot_try() {
  char v[16];
  return hal::kv::get("sw", "boot_try", v, sizeof v) ? atoi(v) : 0;
}

static jmp_buf g_jmp;
static bool g_slept = false, g_pending_at_sleep = true;
static int g_shows_at_sleep = 0;
static void on_deep_sleep() {
  g_slept = true;
  g_pending_at_sleep = sh::diag().self_test() == apps::SelfTest::Pending;
  longjmp(g_jmp, 1);
}
static bool run_until_sleep(int steps) {
  g_slept = false;
  H::power_set_deep_sleep_hook(on_deep_sleep);
  if (setjmp(g_jmp) == 0) {
    for (int i = 0; i < steps; i++) {
      sh::loop_once();
      hal::power::idle(10);
    }
  }
  H::power_set_deep_sleep_hook(nullptr);
  return g_slept;
}
static void arm_wake_now() { hal::kv::set("sw", "lk_next", std::to_string((long long)(T0 - 5)).c_str()); }
static int shows() {
  int n = 0;
  for (const auto& c : H::display_calls())
    if (c.kind == H::DisplayCall::Show || c.kind == H::DisplayCall::ShowWindow) n++;
  return n;
}

// ---------------------------------------------------------------- setUp
void setUp() {
  sys::reminders::reset();
  sys::focuslog::todo_reset();
  sh::reset();
  H::reset_all();
  H::wake_reset();
  sys::radio::reset();
  sys::settings::reset();
  sys::perf::reset();
  sys::alarm::reset();
  Q::reset();
  g_fx.clear();
  g_ota.clear();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/lock_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_sd = d;
  H::fs_set_root(g_sd.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  H::clock_set_rtc_ok(true);
  hal::clock::set(T0);
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
}
void tearDown() {
  sys::reminders::reset();
  sys::focuslog::todo_reset();
  sh::reset();
  std::string cmd = "rm -rf '" + g_sd + "'";
  (void)!system(cmd.c_str());
  if (!g_ota.empty()) {
    cmd = "rm -rf '" + g_ota + "'";
    (void)!system(cmd.c_str());
  }
  H::fs_set_root(nullptr);
}

// ================================================================ pure logic
void test_modes_parse_cycle_and_unknown_is_ship() {
  TEST_ASSERT_EQUAL((int)Q::Mode::Ship, (int)Q::mode());  // default: the ship art
  Q::Mode m = Q::Mode::Ship;
  const char* want[Q::kModes] = {"ship", "clock", "todo", "reminders", "github", "weather", "news", "book"};
  for (int i = 0; i < Q::kModes; i++) {
    TEST_ASSERT_EQUAL_STRING(want[i], Q::mode_key(m));
    Q::set_mode(m);
    TEST_ASSERT_EQUAL((int)m, (int)Q::mode());
    m = Q::next_mode(m);
  }
  TEST_ASSERT_EQUAL((int)Q::Mode::Ship, (int)m);  // wrapped
  sys::settings::set_str("lock.mode", "hologram");
  TEST_ASSERT_EQUAL((int)Q::Mode::Ship, (int)Q::mode());
  TEST_ASSERT_TRUE(Q::is_live(Q::Mode::GitHub) && Q::is_live(Q::Mode::Weather) && Q::is_live(Q::Mode::News));
  TEST_ASSERT_FALSE(Q::is_live(Q::Mode::Ship) || Q::is_live(Q::Mode::Todo) || Q::is_live(Q::Mode::Reminders) ||
                    Q::is_live(Q::Mode::Book));
  TEST_ASSERT_FALSE_MESSAGE(Q::is_live(Q::Mode::Clock), "the clock never fetches");
  TEST_ASSERT_TRUE(Q::is_timed(Q::Mode::Clock) && Q::is_timed(Q::Mode::News) && !Q::is_timed(Q::Mode::Ship));
  TEST_ASSERT_EQUAL_STRING("Clock", Q::mode_label(Q::Mode::Clock));
  TEST_ASSERT_EQUAL_MESSAGE((int)Q::Mode::Clock, (int)Q::next_mode(Q::Mode::Ship), "Clock comes right after Ship art");
  TEST_ASSERT_EQUAL((int)Q::Mode::Todo, (int)Q::next_mode(Q::Mode::Clock));
}

void test_intervals_defaults_and_settings() {
  TEST_ASSERT_EQUAL(30, Q::interval_min(Q::Mode::GitHub));
  TEST_ASSERT_EQUAL(30, Q::interval_min(Q::Mode::News));
  TEST_ASSERT_EQUAL(60, Q::interval_min(Q::Mode::Weather));
  TEST_ASSERT_EQUAL(0, Q::interval_min(Q::Mode::Todo));
  TEST_ASSERT_EQUAL(0, Q::interval_min(Q::Mode::Ship));
  int v = Q::every_setting();
  TEST_ASSERT_EQUAL(Q::kEveryDefault, v);
  const int want[5] = {10, 30, 60, 0, Q::kEveryDefault};
  for (int i = 0; i < 5; i++) {
    v = Q::next_every(v);
    TEST_ASSERT_EQUAL(want[i], v);
    Q::set_every(v);
    TEST_ASSERT_EQUAL(v, Q::every_setting());
  }
  Q::set_every(10);
  TEST_ASSERT_EQUAL(10, Q::interval_min(Q::Mode::Weather));
  TEST_ASSERT_EQUAL(10, Q::interval_min(Q::Mode::News));
  Q::set_every(0);
  TEST_ASSERT_EQUAL_MESSAGE(0, Q::interval_min(Q::Mode::News), "on wake means no timed wake");
  Q::set_every(45);  // not one of the choices: ignored, back to the default
  TEST_ASSERT_EQUAL(Q::kEveryDefault, Q::every_setting());
}

void test_quiet_hours_window() {
  // default window 23:00-07:00, ON until the setting is written (N4)
  TEST_ASSERT_TRUE(Q::quiet_hours_enabled());
  TEST_ASSERT_EQUAL(23 * 60, Q::quiet_from_min());
  TEST_ASSERT_EQUAL(7 * 60, Q::quiet_to_min());
  TEST_ASSERT_TRUE(Q::in_quiet_hours(23));
  TEST_ASSERT_TRUE(Q::in_quiet_hours(0));
  TEST_ASSERT_TRUE(Q::in_quiet_hours(6));
  TEST_ASSERT_FALSE(Q::in_quiet_hours(7));
  TEST_ASSERT_FALSE(Q::in_quiet_hours(12));
  TEST_ASSERT_FALSE(Q::in_quiet_hours(21));
  TEST_ASSERT_FALSE_MESSAGE(Q::in_quiet_hours(22), "the old 22:00 start is gone");
  TEST_ASSERT_FALSE(Q::in_quiet_hours(-1));
  // minute precision and wrapping
  TEST_ASSERT_TRUE(Q::in_quiet_window(23 * 60));
  TEST_ASSERT_FALSE(Q::in_quiet_window(22 * 60 + 59));
  TEST_ASSERT_TRUE(Q::in_quiet_window(6 * 60 + 59));
  TEST_ASSERT_FALSE(Q::in_quiet_window(7 * 60));
  // edited times (Settings > Lock screen > Quiet hours writes lock.qfrom / lock.qto in minutes)
  sys::settings::set_int("lock.qfrom", 22 * 60 + 30);
  sys::settings::set_int("lock.qto", 6 * 60 + 15);
  TEST_ASSERT_EQUAL(22 * 60 + 30, Q::quiet_from_min());
  TEST_ASSERT_FALSE(Q::in_quiet_window(22 * 60 + 29));
  TEST_ASSERT_TRUE(Q::in_quiet_window(22 * 60 + 30));
  TEST_ASSERT_TRUE(Q::in_quiet_window(6 * 60 + 14));
  TEST_ASSERT_FALSE(Q::in_quiet_window(6 * 60 + 15));
  // a daytime window and an empty one
  TEST_ASSERT_TRUE(Q::in_quiet_window(13 * 60, 12 * 60, 14 * 60));
  TEST_ASSERT_FALSE(Q::in_quiet_window(14 * 60, 12 * 60, 14 * 60));
  TEST_ASSERT_FALSE(Q::in_quiet_window(3 * 60, 5 * 60, 5 * 60));
  // out-of-range stored values fall back to the defaults
  sys::settings::set_int("lock.qfrom", 5000);
  sys::settings::set_int("lock.qto", -3);
  TEST_ASSERT_EQUAL(23 * 60, Q::quiet_from_min());
  TEST_ASSERT_EQUAL(7 * 60, Q::quiet_to_min());
  // switching it off sticks, and so does switching it on again
  Q::set_quiet_hours(false);
  TEST_ASSERT_FALSE(Q::quiet_hours_enabled());
  Q::set_quiet_hours(true);
  TEST_ASSERT_TRUE(Q::quiet_hours_enabled());
}

static Q::SkipIn ok_in() {
  Q::SkipIn in{};
  in.batt_ok = true;
  in.pct = 80;
  in.charging = false;
  in.safe_mode = false;
  in.quiet_enabled = false;
  in.local_hour = 12;
  in.saved_wifi = 1;
  in.clock_ok = true;
  return in;
}
void test_skip_rules() {
  Q::SkipIn in = ok_in();
  TEST_ASSERT_EQUAL((int)Q::Skip::None, (int)Q::skip_reason(in));
  in.pct = 19;
  TEST_ASSERT_EQUAL((int)Q::Skip::LowBattery, (int)Q::skip_reason(in));
  in.pct = 20;
  TEST_ASSERT_EQUAL_MESSAGE((int)Q::Skip::None, (int)Q::skip_reason(in), "20 % is allowed: the rule is under 20");
  in.pct = 5;
  in.charging = true;
  TEST_ASSERT_EQUAL_MESSAGE((int)Q::Skip::None, (int)Q::skip_reason(in), "charging is fine");
  in = ok_in();
  in.batt_ok = false;
  in.pct = 0;
  TEST_ASSERT_EQUAL_MESSAGE((int)Q::Skip::None, (int)Q::skip_reason(in), "a silent gauge does not block");
  in = ok_in();
  in.safe_mode = true;
  TEST_ASSERT_EQUAL((int)Q::Skip::SafeMode, (int)Q::skip_reason(in));
  in = ok_in();
  in.local_hour = 23;
  TEST_ASSERT_EQUAL_MESSAGE((int)Q::Skip::None, (int)Q::skip_reason(in), "quiet hours off");
  in.quiet_enabled = true;
  TEST_ASSERT_EQUAL((int)Q::Skip::QuietHours, (int)Q::skip_reason(in));
  in.local_hour = 8;
  TEST_ASSERT_EQUAL((int)Q::Skip::None, (int)Q::skip_reason(in));
  in.local_hour = 22;
  TEST_ASSERT_EQUAL_MESSAGE((int)Q::Skip::None, (int)Q::skip_reason(in), "22:00 is before the default 23:00 start");
  in.local_min = 22 * 60 + 45;  // the minute wins over the hour when known
  in.quiet_from = 22 * 60 + 30;
  TEST_ASSERT_EQUAL((int)Q::Skip::QuietHours, (int)Q::skip_reason(in));
  in.local_min = 7 * 60;
  TEST_ASSERT_EQUAL((int)Q::Skip::None, (int)Q::skip_reason(in));
  in = ok_in();
  in.saved_wifi = 0;
  TEST_ASSERT_EQUAL((int)Q::Skip::NoWifi, (int)Q::skip_reason(in));
  in = ok_in();
  in.clock_ok = false;
  TEST_ASSERT_EQUAL((int)Q::Skip::NoClock, (int)Q::skip_reason(in));
  in = ok_in();
  in.pct = 10;
  in.safe_mode = true;
  TEST_ASSERT_EQUAL_MESSAGE((int)Q::Skip::LowBattery, (int)Q::skip_reason(in), "battery is checked first");
}

void test_footer_text() {
  char f[96];
  ls::footer_text(T0, T0 - 3 * 3600, false, f, sizeof f);
  TEST_ASSERT_EQUAL_STRING("updated 3 hours ago \xC2\xB7 87%", f);
  ls::footer_text(T0, T0 - 3 * 3600, true, f, sizeof f);
  TEST_ASSERT_EQUAL_STRING("updated 3 hours ago \xC2\xB7 offline", f);
  ls::footer_text(T0, T0, false, f, sizeof f);
  TEST_ASSERT_EQUAL_STRING("updated just now \xC2\xB7 87%", f);
  ls::footer_text(T0, 0, false, f, sizeof f);
  TEST_ASSERT_EQUAL_STRING("not updated yet \xC2\xB7 87%", f);
  H::power_set_battery({false, 0, 0, false});
  ls::footer_text(T0, T0 - 120, false, f, sizeof f);
  TEST_ASSERT_EQUAL_STRING("updated 2 min ago", f);
}

void test_github_parse_save_load_and_corrupt() {
  Q::GhItem it[Q::kGhMax];
  int n = 0;
  TEST_ASSERT_TRUE(Q::github_parse(kIssues, strlen(kIssues), it, Q::kGhMax, &n));
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_EQUAL_STRING("Rudder jams in heavy weather", it[0].title);
  TEST_ASSERT_EQUAL_STRING("acme/ship #42", it[0].meta);
  TEST_ASSERT_EQUAL_STRING("Add a \"quiet hours\" switch to the lock screen", it[1].title);
  TEST_ASSERT_EQUAL_STRING("acme/dock #101", it[2].meta);
  TEST_ASSERT_FALSE(Q::github_parse("{not json", 9, it, Q::kGhMax, &n));
  TEST_ASSERT_TRUE(Q::github_save(it, n, T0 - 60));
  Q::GhItem back[Q::kGhMax];
  int m = 0;
  int64_t fetched = 0;
  TEST_ASSERT_TRUE(Q::github_load(back, Q::kGhMax, &m, &fetched));
  TEST_ASSERT_EQUAL(3, m);
  TEST_ASSERT_EQUAL(T0 - 60, fetched);
  TEST_ASSERT_EQUAL_STRING(it[1].title, back[1].title);
  put("/cache/lock_github.txt", "garbage");
  TEST_ASSERT_FALSE(Q::github_load(back, Q::kGhMax, &m, &fetched));
}

// ================================================================ schedule
void test_arm_next_for_a_live_page_and_not_for_others() {
  use_mode(Q::Mode::News);
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  TEST_ASSERT_TRUE(H::wake_armed());
  TEST_ASSERT_EQUAL(T0 + 60, Q::next_wake());  // first wake: a minute after sleeping (nothing was ever attempted)
  TEST_ASSERT_EQUAL(60, (int)H::wake_armed_seconds());
  hal::kv::set("sw", "lk_try", std::to_string((long long)T0).c_str());
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  // 30 min minus the oscillator-drift allowance (delay/64 = 28 s), and the nominal time is recorded
  TEST_ASSERT_EQUAL(1800 - 28, (int)H::wake_armed_seconds());
  TEST_ASSERT_EQUAL(T0 + 1800, Q::next_wake());
  H::wake_reset();
  use_mode(Q::Mode::Weather);
  Q::set_every(0);  // on wake: no timed wake
  TEST_ASSERT_FALSE(Q::arm_next(T0));
  TEST_ASSERT_FALSE(H::wake_armed());
  TEST_ASSERT_EQUAL(0, Q::next_wake());
  use_mode(Q::Mode::Todo);
  TEST_ASSERT_FALSE(Q::arm_next(T0));
  use_mode(Q::Mode::Ship);
  TEST_ASSERT_FALSE(Q::arm_next(T0));
  TEST_ASSERT_FALSE(H::wake_armed());
}

void test_arm_next_follows_the_last_attempt_and_the_interval() {
  use_mode(Q::Mode::GitHub);
  hal::kv::set("sw", "lk_try", std::to_string((long long)(T0 - 600)).c_str());
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  TEST_ASSERT_EQUAL(T0 + 1200, Q::next_wake());  // 30 min after the attempt, 10 min already gone
  Q::set_every(10);
  hal::kv::set("sw", "lk_try", std::to_string((long long)(T0 - 3600)).c_str());
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  TEST_ASSERT_EQUAL_MESSAGE(T0 + Q::kMinDelayS, Q::next_wake(), "overdue: a minute after sleeping");
  hal::kv::set("sw", "lk_try", std::to_string((long long)(T0 + 99999)).c_str());  // the clock went backwards
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  TEST_ASSERT_EQUAL(T0 + 600, Q::next_wake());
}

static int g_hour_offset = 0;
static int hour_hook(int64_t utc) { return (int)(((utc + g_hour_offset * 3600) / 3600) % 24); }
void test_arm_next_skips_over_quiet_hours() {
  Q::Hooks h = {nullptr, hour_hook, nullptr};
  Q::set_hooks(h);
  g_hour_offset = 0;
  use_mode(Q::Mode::News);
  Q::set_quiet_hours(true);
  const int64_t night = T0 + 11 * 3600;  // 23:00, the default start
  hal::kv::set("sw", "lk_try", std::to_string((long long)(night - 1)).c_str());
  hal::clock::set(night);
  TEST_ASSERT_TRUE(Q::arm_next(night));
  const int64_t next = Q::next_wake();
  TEST_ASSERT_TRUE_MESSAGE(next >= night + 8 * 3600 - 15 * 60 && next <= night + 8 * 3600 + 15 * 60,
                           "the next wake is when quiet hours end (07:00)");
  TEST_ASSERT_FALSE(Q::in_quiet_hours(hour_hook(next)));
}

// Phase 8.5 (N4): the minute of the day from an hour-only hook, the first-frame footer of a skipped wake, and no timer wake
// below the battery threshold.
static int g_off_min = 0;  // local = UTC + g_off_min minutes
static int half_hour_hook(int64_t utc) { return (int)((((utc + (int64_t)g_off_min * 60) % 86400) + 86400) % 86400 / 3600); }
void test_local_minute_of_day_from_the_hour_hook() {
  Q::set_hooks({nullptr, half_hour_hook, nullptr});
  g_off_min = 5 * 60 + 30;  // India: UTC+5:30
  const int64_t midnight_utc = T0 - 12 * 3600;  // 00:00 UTC
  for (int minute : {0, 1, 29, 30, 31, 59, 60, 61, 600, 1439}) {
    const int64_t t = midnight_utc + (int64_t)minute * 60 + 17;  // 17 s into the minute
    const int local = (minute + g_off_min) % 1440;
    TEST_ASSERT_EQUAL_MESSAGE(local, Q::local_minute_of_day(t), std::to_string(minute).c_str());
  }
  Q::set_hooks({nullptr, nullptr, nullptr});
  TEST_ASSERT_EQUAL(-1, Q::local_minute_of_day(T0));
}

void test_quiet_window_edges_follow_the_minute_not_the_hour() {
  Q::set_hooks({nullptr, half_hour_hook, nullptr});
  g_off_min = 0;
  sys::settings::set_int("lock.qfrom", 22 * 60 + 30);
  sys::settings::set_int("lock.qto", 7 * 60);
  saved_wifi();
  hal::clock::set(T0);
  H::clock_set_rtc_ok(true);
  const int64_t d = T0 - 12 * 3600;  // 00:00 UTC
  TEST_ASSERT_EQUAL((int)Q::Skip::None, (int)Q::skip_now(d + 22 * 3600 + 29 * 60));
  TEST_ASSERT_EQUAL((int)Q::Skip::QuietHours, (int)Q::skip_now(d + 22 * 3600 + 30 * 60));
  TEST_ASSERT_EQUAL((int)Q::Skip::QuietHours, (int)Q::skip_now(d + 6 * 3600 + 59 * 60));
  TEST_ASSERT_EQUAL((int)Q::Skip::None, (int)Q::skip_now(d + 7 * 3600));
  // arm_next steps out of the window at the edited end time (07:00), not at an hour boundary guess
  use_mode(Q::Mode::News);
  const int64_t night = d + 23 * 3600;
  hal::kv::set("sw", "lk_try", std::to_string((long long)(night - 1)).c_str());
  TEST_ASSERT_TRUE(Q::arm_next(night));
  const int64_t next = Q::next_wake();
  TEST_ASSERT_TRUE(next >= d + 24 * 3600 + 7 * 3600 && next <= d + 24 * 3600 + 7 * 3600 + 15 * 60);
}

void test_footer_offline_at_wake_predicts_a_skip() {
  use_mode(Q::Mode::News);
  saved_wifi();
  hal::clock::set(T0);
  H::clock_set_rtc_ok(true);
  H::power_set_battery({true, 80, 3900, false});
  TEST_ASSERT_FALSE_MESSAGE(Q::footer_offline_at_wake(Q::Mode::News, T0), "nothing blocks the wake: footer as last time");
  Q::set_last_offline(true);
  TEST_ASSERT_TRUE_MESSAGE(Q::footer_offline_at_wake(Q::Mode::News, T0), "the last wake was offline");
  Q::set_last_offline(false);
  H::power_set_battery({true, 12, 3500, false});
  TEST_ASSERT_TRUE_MESSAGE(Q::footer_offline_at_wake(Q::Mode::News, T0), "low battery: the first frame already says offline");
  H::power_set_battery({true, 12, 4100, true});
  TEST_ASSERT_FALSE_MESSAGE(Q::footer_offline_at_wake(Q::Mode::News, T0), "charging is fine");
  H::power_set_battery({true, 80, 3900, false});
  TEST_ASSERT_FALSE(Q::footer_offline_at_wake(Q::Mode::Todo, T0));  // a local page has no offline footer
  Q::set_hooks({nullptr, half_hour_hook, nullptr});
  g_off_min = 0;
  TEST_ASSERT_TRUE_MESSAGE(Q::footer_offline_at_wake(Q::Mode::News, T0 + 11 * 3600), "quiet hours (23:00)");
  Q::set_quiet_hours(false);
  TEST_ASSERT_FALSE(Q::footer_offline_at_wake(Q::Mode::News, T0 + 11 * 3600));
  Q::set_quiet_hours(true);
  H::net_set_aps({});
  hal::kv::del("sw_sec", "wifi.0");
  TEST_ASSERT_TRUE_MESSAGE(Q::footer_offline_at_wake(Q::Mode::News, T0), "no saved Wi-Fi");
}

void test_no_timer_wake_below_the_battery_threshold_until_charging() {
  use_mode(Q::Mode::News);
  hal::clock::set(T0);
  H::clock_set_rtc_ok(true);
  H::power_set_battery({true, 19, 3500, false});
  TEST_ASSERT_TRUE(Q::battery_blocks_wakes());
  hal::kv::set("sw", "lk_next", "12345");
  TEST_ASSERT_FALSE(Q::arm_next(T0));
  TEST_ASSERT_FALSE(H::wake_armed());
  TEST_ASSERT_EQUAL_MESSAGE(0, Q::next_wake(), "a stale armed time is cleared too");
  H::power_set_battery({true, 19, 4100, true});  // plugged in
  TEST_ASSERT_FALSE(Q::battery_blocks_wakes());
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  TEST_ASSERT_TRUE(H::wake_armed());
  H::wake_reset();
  H::power_set_battery({true, 20, 3600, false});  // exactly the threshold is fine, as in the skip rule
  TEST_ASSERT_FALSE(Q::battery_blocks_wakes());
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  H::wake_reset();
  H::power_set_battery({false, 0, 0, false});  // a silent gauge never blocks
  TEST_ASSERT_FALSE(Q::battery_blocks_wakes());
  TEST_ASSERT_TRUE(Q::arm_next(T0));
}

void test_alarm_that_comes_sooner_keeps_its_timer() {
  use_mode(Q::Mode::News);
  sys::alarm::Alarm a;
  a.due = T0 + 300;
  snprintf(a.text, sizeof a.text, "Tea");
  sys::alarm::set(sys::alarm::Kind::Timer, a);
  hal::kv::set("sw", "lk_try", std::to_string((long long)T0).c_str());
  TEST_ASSERT_TRUE(sys::alarm::arm_for_sleep(T0));
  const uint32_t alarm_secs = H::wake_armed_seconds();
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  TEST_ASSERT_EQUAL_MESSAGE(alarm_secs, H::wake_armed_seconds(), "the alarm's earlier timer must stay armed");
  TEST_ASSERT_EQUAL(T0 + 1800, Q::next_wake());
  // an alarm later than the lock wake: the lock timer wins
  sys::alarm::clear(sys::alarm::Kind::Timer);
  a.due = T0 + 7200;
  sys::alarm::set(sys::alarm::Kind::Timer, a);
  sys::alarm::arm_for_sleep(T0);
  TEST_ASSERT_TRUE(Q::arm_next(T0));
  TEST_ASSERT_EQUAL(1800 - 28, (int)H::wake_armed_seconds());
}

void test_pending_rules() {
  use_mode(Q::Mode::News);
  hal::kv::set("sw", "lk_next", std::to_string((long long)(T0 - 5)).c_str());
  TEST_ASSERT_FALSE_MESSAGE(Q::pending(T0), "a power-key wake is never a quiet wake");
  H::wake_set_timer_wake(true);
  TEST_ASSERT_TRUE(Q::pending(T0));
  TEST_ASSERT_TRUE_MESSAGE(Q::pending(T0 - 100), "the oscillator may wake it a little early");
  TEST_ASSERT_FALSE_MESSAGE(Q::pending(T0 - 5 - Q::kSlackS - 1), "too early: another timer");
  hal::kv::del("sw", "lk_next");
  TEST_ASSERT_FALSE_MESSAGE(Q::pending(T0), "an alarm wake with no lock wake armed");
  hal::kv::set("sw", "lk_next", std::to_string((long long)(T0 - 5)).c_str());
  H::clock_set_rtc_ok(false);
  TEST_ASSERT_FALSE(Q::pending(T0));
  H::clock_set_rtc_ok(true);
  sys::alarm::Alarm a;
  a.due = T0 + 20;
  snprintf(a.text, sizeof a.text, "Tea");
  sys::alarm::set(sys::alarm::Kind::Timer, a);
  TEST_ASSERT_FALSE_MESSAGE(Q::pending(T0), "an alarm due now belongs to the normal UI");
}

// ================================================================ pages (goldens)
static void draw_page(Q::Mode m, bool offline = false) {
  use_mode(m);
  ls::draw({offline}, T0);
}

void test_page_todo() {
  sys::focuslog::todo_load();
  sys::focuslog::todo_add("Write the quarterly report");
  sys::focuslog::todo_add("Order sails for the dinghy");
  const uint32_t id = sys::focuslog::todo_add("Already finished item");
  sys::focuslog::todo_toggle(id);
  sys::focuslog::todo_add("Call the harbour master about the berth fee");
  sys::focuslog::append("Report", T0 - 3600, 25);
  sys::focuslog::append("Report", T0 - 1800, 20);
  draw_page(Q::Mode::Todo);
  check_golden("lock_todo");
}

void test_page_todo_empty() {
  draw_page(Q::Mode::Todo);
  check_golden("lock_todo_empty");
}

void test_page_reminders() {
  sys::reminders::add("Take the pills", T0 + 3600 * 6, sys::reminders::Repeat::Daily);
  sys::reminders::add("Dentist, bring the referral letter and the insurance card", T0 + 86400 + 3600, sys::reminders::Repeat::None);
  sys::reminders::add("Renew the boat licence", T0 + 86400 * 5, sys::reminders::Repeat::None);
  sys::reminders::add("Old news from last month", T0 - 86400 * 30, sys::reminders::Repeat::None);
  draw_page(Q::Mode::Reminders);
  check_golden("lock_reminders");
}

void test_page_github_and_offline_footer() {
  Q::GhItem it[Q::kGhMax];
  int n = 0;
  TEST_ASSERT_TRUE(Q::github_parse(kIssues, strlen(kIssues), it, Q::kGhMax, &n));
  TEST_ASSERT_TRUE(Q::github_save(it, n, T0 - 3 * 3600));
  draw_page(Q::Mode::GitHub);
  check_golden("lock_github");
  draw_page(Q::Mode::GitHub, true);  // "updated 3 hours ago . offline"
  check_golden("lock_github_offline");
}

void test_page_github_not_updated_yet() {
  draw_page(Q::Mode::GitHub);
  check_golden("lock_github_empty");
}

void test_page_weather() {
  net::openmeteo::Weather w;
  snprintf(w.place.name, sizeof w.place.name, "Lisbon");
  w.fetched = T0 - 1800;
  w.us = false;
  w.t = 17.4;
  w.now_code = 2;
  w.n = 5;
  const char* days[5] = {"2026-11-13", "2026-11-14", "2026-11-15", "2026-11-16", "2026-11-17"};
  const int codes[5] = {2, 61, 3, 0, 95}, hi[5] = {18, 16, 15, 19, 17}, lo[5] = {11, 12, 10, 9, 13};
  for (int i = 0; i < 5; i++) {
    snprintf(w.days[i].d, sizeof w.days[i].d, "%s", days[i]);
    w.days[i].code = codes[i];
    w.days[i].hi = hi[i];
    w.days[i].lo = lo[i];
  }
  TEST_ASSERT_TRUE(net::openmeteo::save_weather(w));
  draw_page(Q::Mode::Weather);
  check_golden("lock_weather");
}

void test_page_news() {
  using net::feeds::Headline;
  Headline h[3];
  const char* t[3] = {"Tall ships gather for the autumn regatta in the old harbour", "Ferry timetable changes from Monday",
                      "Library extends its opening hours"};
  const int64_t at[3] = {T0 - 1800, T0 - 3 * 3600, T0 - 86400 - 3600};
  for (int i = 0; i < 3; i++) {
    snprintf(h[i].title, sizeof h[i].title, "%s", t[i]);
    snprintf(h[i].source, sizeof h[i].source, "Harbor Times");
    snprintf(h[i].link, sizeof h[i].link, "https://news.example/%d", i);
    h[i].time = at[i];
  }
  TEST_ASSERT_TRUE(net::feeds::save_news(h, 3, T0 - 900));
  draw_page(Q::Mode::News);
  check_golden("lock_news");
}

static void put_book(bool with_cover) {
  if (with_cover) {
    Bytes b;
    TEST_ASSERT_TRUE(read_file("test/test_reader/cover_book.epub", b));
    write_file(g_sd + "/books/cover_book.epub", b);
  }
  put("/data/books/0badf00d/state.json",
      "{\"v\":1,\"path\":\"/books/cover_book.epub\",\"title\":\"The Long Voyage of the Slow Ship\",\"author\":\"A. Mariner\","
      "\"spine\":1,\"char\":10,\"pct\":42,\"updated\":" + std::to_string((long long)(T0 - 7200)) + ",\"marks\":[]}");
  put("/data/books/0ldb00k1/state.json",
      "{\"v\":1,\"path\":\"/books/old.epub\",\"title\":\"Older\",\"author\":\"X\",\"pct\":90,\"updated\":" +
          std::to_string((long long)(T0 - 999999)) + ",\"marks\":[]}");
}

void test_page_book_with_cover() {
  put_book(true);
  use_mode(Q::Mode::Book);
  ls::prepare_for_sleep();
  TEST_ASSERT_TRUE_MESSAGE(exists("/cache/books/0badf00d/cover.sbm"), "the cover must be cached where Now Reading looks");
  ls::draw({false}, T0);
  check_golden("lock_book");
  // cached: a second preparation does not need the book (delete it, the cache still draws)
  unlink((g_sd + "/books/cover_book.epub").c_str());
  ls::prepare_for_sleep();
  ls::draw({false}, T0);
  check_golden("lock_book");
  // the same cache serves Now Reading: nothing is rebuilt and the lock page keeps no cover files of its own
  TEST_ASSERT_TRUE(exists("/cache/books/0badf00d/toc.txt"));
  TEST_ASSERT_FALSE(exists("/cache/lock_cover_0badf00d.sbm"));
}

void test_page_book_without_cover_or_book() {
  put_book(false);  // the epub is missing: no cover, title and progress only
  use_mode(Q::Mode::Book);
  ls::prepare_for_sleep();
  TEST_ASSERT_FALSE(exists("/cache/books/0badf00d/cover.sbm"));
  ls::draw({false}, T0);
  check_golden("lock_book_nocover");
  std::string cmd = "rm -rf '" + g_sd + "/data/books'";
  (void)!system(cmd.c_str());
  ls::draw({false}, T0);
  check_golden("lock_book_none");
}

// ================================================================ Settings > Lock screen
void test_settings_page_changes_mode_interval_and_quiet_hours() {
  sh::boot();
  sh::push(&sh::settings_screen);
  sh::loop_once();
  // Settings list: the Lock screen row is the last one
  sh::stack().key(Key::Prev, false);  // the list wraps: Prev from the first row is the last row (Wi-Fi stays on)
  sh::stack().key(Key::Prev, false);  // then Update (Phase 9)
  sh::stack().key(Key::Prev, false);  // the row before it: Lock screen
  sh::stack().key(Key::Ok, false);
  sh::loop_once();
  check_golden("lock_settings");
  for (int i = 0; i < 2; i++) sh::stack().key(Key::Ok, false);  // Ship art -> Clock -> Todo list
  TEST_ASSERT_EQUAL((int)Q::Mode::Todo, (int)Q::mode());
  sh::stack().key(Key::Next, false);
  sh::stack().key(Key::Ok, false);  // not a live page: the interval row ignores Ok
  TEST_ASSERT_EQUAL(Q::kEveryDefault, Q::every_setting());
  sh::stack().key(Key::Prev, false);
  for (int i = 0; i < 2; i++) sh::stack().key(Key::Ok, false);  // Todo -> Reminders -> GitHub
  TEST_ASSERT_EQUAL((int)Q::Mode::GitHub, (int)Q::mode());
  sh::stack().key(Key::Next, false);
  sh::stack().key(Key::Ok, false);  // default -> 10 min
  TEST_ASSERT_EQUAL(10, Q::every_setting());
  sh::loop_once();
  check_golden("lock_settings_live");
  sh::stack().key(Key::Next, false);
  sh::stack().key(Key::Ok, false);
  TEST_ASSERT_TRUE(Q::quiet_hours_enabled());
  // persisted
  const std::string j = slurp("/data/settings.json");
  TEST_ASSERT_TRUE(j.find("\"lock.mode\"") != std::string::npos);
  TEST_ASSERT_TRUE(j.find("\"github\"") != std::string::npos);
  TEST_ASSERT_TRUE(j.find("\"lock.every\"") != std::string::npos);
}


// ================================================================ the Clock page (task L1)
static int clk_hook(int64_t utc) { return (int)(((utc % 86400) + 86400) % 86400 / 3600); }  // local = UTC
static void clock_mode(int every = Q::kEveryDefault) {
  use_mode(Q::Mode::Clock);
  Q::set_every(every);
  sys::settings::save();
  Q::set_hooks({nullptr, clk_hook, nullptr});
}

void test_clock_interval_choices() {
  TEST_ASSERT_EQUAL(15, Q::interval_min(Q::Mode::Clock));  // default: every 15 min (every wake is a Clean flash)
  int v = Q::kEveryDefault;
  const int want[4] = {1, 5, 0, Q::kEveryDefault};
  for (int i = 0; i < 4; i++) {
    v = Q::next_every(Q::Mode::Clock, v);
    TEST_ASSERT_EQUAL(want[i], v);
    Q::set_every(v);
    TEST_ASSERT_EQUAL(v, Q::every_setting());
  }
  TEST_ASSERT_EQUAL(1, Q::next_every(Q::Mode::Clock, 15));  // an explicit 15 steps on like the default
  TEST_ASSERT_EQUAL(5, Q::next_every(Q::Mode::Clock, 1));
  TEST_ASSERT_EQUAL_MESSAGE(10, Q::next_every(Q::Mode::News, Q::kEveryDefault), "live pages keep their own cycle");
  Q::set_every(5);
  TEST_ASSERT_EQUAL(5, Q::interval_min(Q::Mode::Clock));
  Q::set_every(1);
  TEST_ASSERT_EQUAL(1, Q::interval_min(Q::Mode::Clock));
  Q::set_every(15);
  TEST_ASSERT_EQUAL(15, Q::interval_min(Q::Mode::Clock));
  Q::set_every(0);
  TEST_ASSERT_EQUAL(0, Q::interval_min(Q::Mode::Clock));
  Q::set_every(30);  // a live page's value: the clock reads it as the default
  TEST_ASSERT_EQUAL(15, Q::interval_min(Q::Mode::Clock));
  char t[32];
  Q::every_text(Q::Mode::Clock, Q::kEveryDefault, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("Default, 15 min", t);
  Q::every_text(Q::Mode::Clock, 1, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("1 min", t);
  Q::every_text(Q::Mode::Clock, 0, t, sizeof t);
  TEST_ASSERT_EQUAL_STRING("On wake", t);
}

void test_clock_only_intervals_do_not_leak_into_live_pages() {
  const Q::Mode live[3] = {Q::Mode::Weather, Q::Mode::News, Q::Mode::GitHub};
  const int def[3] = {60, 30, 30};
  const int leaks[3] = {1, 5, 15};
  char t[32];
  for (int l = 0; l < 3; l++) {
    Q::set_every(leaks[l]);
    for (int i = 0; i < 3; i++) {
      TEST_ASSERT_EQUAL(def[i], Q::interval_min(live[i]));
      Q::every_text(live[i], Q::every_setting(), t, sizeof t);
      TEST_ASSERT_TRUE_MESSAGE(strncmp(t, "Default, ", 9) == 0, t);
    }
  }
  Q::set_every(10);
  TEST_ASSERT_EQUAL(10, Q::interval_min(Q::Mode::News));
  Q::set_every(0);
  TEST_ASSERT_EQUAL(0, Q::interval_min(Q::Mode::Weather));
}

void test_clock_next_wake_is_the_next_minute_boundary() {
  clock_mode(1);
  TEST_ASSERT_EQUAL(T0 + 60, Q::clock_next_due(T0));             // 12:00:00 -> 12:01:00
  TEST_ASSERT_EQUAL(T0 + 60, Q::clock_next_due(T0 + 49));        // 12:00:49 -> 12:01:00 (11 s away)
  TEST_ASSERT_EQUAL_MESSAGE(T0 + 120, Q::clock_next_due(T0 + 55), "closer than 10 s: the boundary after");
  TEST_ASSERT_EQUAL(T0 + 120, Q::clock_next_due(T0 + 60));       // just woke for 12:01:00: next is 12:02:00
  TEST_ASSERT_EQUAL(T0 + 120, Q::clock_next_due(T0 + 64));       // 4 s of work later: still 12:02:00
  Q::set_every(5);
  TEST_ASSERT_EQUAL(T0 + 300, Q::clock_next_due(T0));
  TEST_ASSERT_EQUAL(T0 + 600, Q::clock_next_due(T0 + 300 + 4));  // woke at 12:05, next 12:10
  TEST_ASSERT_EQUAL(T0 + 300, Q::clock_next_due(T0 + 150));
  Q::set_every(15);
  TEST_ASSERT_EQUAL(T0 + 900, Q::clock_next_due(T0));
  TEST_ASSERT_EQUAL(T0 + 900, Q::clock_next_due(T0 + 899 - 10));
  TEST_ASSERT_EQUAL(T0 + 1800, Q::clock_next_due(T0 + 900 + 3));
  Q::set_every(0);
  TEST_ASSERT_EQUAL_MESSAGE(0, Q::clock_next_due(T0), "on wake: no timed wake");
}

void test_clock_arm_next_arms_the_boundary_without_drift_early_wake() {
  clock_mode(1);
  TEST_ASSERT_TRUE(Q::arm_next(T0 + 3));
  TEST_ASSERT_EQUAL(T0 + 60, Q::next_wake());
  TEST_ASSERT_EQUAL_MESSAGE(57, (int)H::wake_armed_seconds(), "a minute wake is not armed early");
  H::wake_reset();
  Q::set_every(15);
  TEST_ASSERT_TRUE(Q::arm_next(T0 + 3));
  TEST_ASSERT_EQUAL(T0 + 900, Q::next_wake());
  const int armed = (int)H::wake_armed_seconds();
  TEST_ASSERT_TRUE_MESSAGE(armed < 897 && armed >= 897 - Q::kClockEarlyMaxS, "at most kClockEarlyMaxS early");
  H::wake_reset();
  Q::set_every(0);
  TEST_ASSERT_FALSE(Q::arm_next(T0));
  TEST_ASSERT_FALSE(H::wake_armed());
  clock_mode();
  H::power_set_battery({true, 15, 3600, false});
  TEST_ASSERT_FALSE_MESSAGE(Q::arm_next(T0), "below 20 percent no timer wake is armed");
}

void test_clock_quiet_hours_drop_to_fifteen_minutes() {
  clock_mode(1);
  Q::set_quiet_hours(true);  // 23:00 to 07:00 by default
  const int64_t night = T0 + 11 * 3600 + 3 * 60 + 4;  // 23:03:04
  TEST_ASSERT_TRUE(Q::clock_quiet_fallback(night));
  TEST_ASSERT_EQUAL(15, Q::clock_interval_at(night));
  TEST_ASSERT_EQUAL_MESSAGE(T0 + 11 * 3600 + 15 * 60, Q::clock_next_due(night), "23:03 -> 23:15, not 23:04");
  TEST_ASSERT_FALSE_MESSAGE(Q::clock_quiet_fallback(T0), "12:00 is outside the window");
  TEST_ASSERT_EQUAL(1, Q::clock_interval_at(T0));
  // the boundary after the last daytime minute is inside the window
  const int64_t late = T0 + 11 * 3600 - 20;  // 22:59:40
  TEST_ASSERT_EQUAL_MESSAGE(T0 + 11 * 3600, Q::clock_next_due(late), "23:00 is a 15 minute boundary");
  const int64_t early = T0 + 19 * 3600 - 20 * 60 + 1;  // 06:40:01 next day, still quiet
  TEST_ASSERT_EQUAL(T0 + 19 * 3600 - 15 * 60, Q::clock_next_due(early));  // 06:45
  Q::set_every(5);
  TEST_ASSERT_TRUE(Q::clock_quiet_fallback(night));
  TEST_ASSERT_EQUAL(T0 + 11 * 3600 + 15 * 60, Q::clock_next_due(night));
  Q::set_every(15);
  TEST_ASSERT_FALSE_MESSAGE(Q::clock_quiet_fallback(night), "15 min or longer: nothing changes in quiet hours");
  TEST_ASSERT_EQUAL(15, Q::clock_interval_at(night));
  TEST_ASSERT_EQUAL(T0 + 11 * 3600 + 15 * 60, Q::clock_next_due(night));
  Q::set_every(1);
  Q::set_quiet_hours(false);
  TEST_ASSERT_FALSE(Q::clock_quiet_fallback(night));
  TEST_ASSERT_EQUAL(night - 4 + 60, Q::clock_next_due(night));  // every minute all night when quiet hours are off
}

void test_clock_shown_time_and_hourly_clean() {
  clock_mode();
  hal::kv::set("sw", "lk_next", std::to_string((long long)(T0 + 900)).c_str());
  TEST_ASSERT_EQUAL_MESSAGE(T0 + 886, Q::clock_shown_time(T0 + 886), "not a timer wake: the real time");
  H::wake_set_timer_wake(true);
  TEST_ASSERT_EQUAL_MESSAGE(T0 + 900, Q::clock_shown_time(T0 + 886), "woke 14 s early: show the armed minute");
  TEST_ASSERT_EQUAL(T0 + 700, Q::clock_shown_time(T0 + 700));       // 200 s early is not this wake
  TEST_ASSERT_EQUAL(T0 + 902, Q::clock_shown_time(T0 + 902));       // late: the real time
  // hourly Clean: due once per local hour
  TEST_ASSERT_TRUE_MESSAGE(Q::clock_clean_due(T0 + 60), "never cleaned: due");
  Q::clock_mark_clean(T0 + 60);
  TEST_ASSERT_FALSE(Q::clock_clean_due(T0 + 61));
  TEST_ASSERT_FALSE(Q::clock_clean_due(T0 + 59 * 60));
  TEST_ASSERT_TRUE_MESSAGE(Q::clock_clean_due(T0 + 3600), "13:00 is the hour change");
  Q::clock_mark_clean(T0 + 3600 + 1);
  TEST_ASSERT_FALSE(Q::clock_clean_due(T0 + 3600 + 14 * 60));
  TEST_ASSERT_TRUE(Q::clock_clean_due(T0 + 2 * 3600 + 1));
}

static void clock_page(bool h24, int64_t at = T0 + 7 * 60) {
  clock_mode();
  sys::settings::set_bool("clock.24h", h24);
  ls::draw({false}, at);
}
void test_page_clock_12h() {
  clock_page(false, T0 + 7 * 60);  // 12:07 PM, Friday 13 November 2026
  check_golden("lock_clock_12h");
}
void test_page_clock_24h() {
  clock_page(true, T0 + 7 * 3600 + 5 * 60);  // 19:05
  check_golden("lock_clock_24h");
}
void test_page_clock_quiet_hours_footer() {
  clock_mode(1);
  Q::set_quiet_hours(true);
  sys::settings::set_bool("clock.24h", true);
  ls::draw({false}, T0 + 11 * 3600 + 20 * 60);  // 23:20, interval 1 min: the footer says every 15 min
  check_golden("lock_clock_quiet");
}
void test_page_clock_unset() {
  clock_mode();
  ls::draw({false}, 0);
  check_golden("lock_clock_unset");
}

void test_clock_wake_never_starts_wifi_and_is_one_quiet_refresh() {
  setup_banks();
  saved_wifi();  // a saved network exists: a live page would join it
  clock_mode(1);
  sleepmgr::resume_save(sh::kReader, 77);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_EQUAL(1, shows());  // the clock frame, never the launcher
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_TRUE_MESSAGE(H::net_calls().empty(), "a clock wake makes no network call");
  TEST_ASSERT_FALSE_MESSAGE(sys::radio::wifi_up(), "Wi-Fi was never started");
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  TEST_ASSERT_FALSE_MESSAGE(g_pending_at_sleep, "slept after the self-test passed (S5)");
  TEST_ASSERT_EQUAL(0, boot_try());
  TEST_ASSERT_TRUE(H::ota_marked_valid());
  TEST_ASSERT_EQUAL_MESSAGE(1, shows(), "one panel refresh in the whole wake");
  TEST_ASSERT_TRUE(H::wake_armed());
  const int64_t nxt = Q::next_wake();
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)(nxt % 60), "the next wake is a minute boundary");
  TEST_ASSERT_TRUE_MESSAGE(nxt > (int64_t)hal::clock::now() && nxt <= (int64_t)hal::clock::now() + 60, "within a minute");
  uint32_t id = 0;
  int32_t arg = 0;
  TEST_ASSERT_TRUE(sleepmgr::resume_load(&id, &arg));
  TEST_ASSERT_EQUAL(77, arg);
  const std::string pl = slurp("/data/power.jsonl");
  TEST_ASSERT_TRUE(pl.find("\"mode\":\"clock\"") != std::string::npos);
  TEST_ASSERT_TRUE(pl.find("\"off\":0") != std::string::npos);
}

void test_clock_wake_without_saved_wifi_or_in_quiet_hours_still_updates() {
  setup_banks();  // no saved network at all
  clock_mode();
  Q::set_quiet_hours(true);
  hal::clock::set(T0 + 11 * 3600 + 14 * 60 + 56);  // 23:14:56, quiet hours; the wake armed for 23:15:00 came 4 s early
  hal::kv::set("sw", "lk_next", std::to_string((long long)(T0 + 11 * 3600 + 15 * 60)).c_str());
  H::wake_set_timer_wake(true);
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_EQUAL(1, shows());
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_TRUE(H::net_calls().empty());
  TEST_ASSERT_TRUE(H::wake_armed());
  const int64_t now = (int64_t)hal::clock::now();
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)(Q::next_wake() % 900), "quiet hours: the next wake is on a 15 minute boundary");
  TEST_ASSERT_TRUE(Q::next_wake() > now);
}

void test_clock_mode_in_the_settings_page() {
  sh::boot();
  sh::push(&sh::settings_screen);
  sh::loop_once();
  sh::stack().key(Key::Prev, false);
  sh::stack().key(Key::Prev, false);
  sh::stack().key(Key::Prev, false);
  sh::stack().key(Key::Ok, false);  // the Lock screen page
  sh::loop_once();
  sh::stack().key(Key::Ok, false);  // Ship art -> Clock
  TEST_ASSERT_EQUAL((int)Q::Mode::Clock, (int)Q::mode());
  sh::stack().key(Key::Next, false);
  sh::stack().key(Key::Ok, false);  // Default -> 1 min
  TEST_ASSERT_EQUAL(1, Q::every_setting());
  sh::stack().key(Key::Ok, false);  // -> 5 min
  TEST_ASSERT_EQUAL(5, Q::every_setting());
  sh::stack().key(Key::Ok, false);  // -> on wake
  TEST_ASSERT_EQUAL(0, Q::every_setting());
  sh::stack().key(Key::Ok, false);  // -> default
  TEST_ASSERT_EQUAL(Q::kEveryDefault, Q::every_setting());
  sh::loop_once();
  check_golden("lock_settings_clock");
}

// ================================================================ the sleep sequence
void test_ship_art_stays_the_default_sleep_screen() {
  sh::boot();
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_sleep(900));
  check_golden("lock_ship");  // the original sleep screen, byte for byte what the shell drew before this task
  TEST_ASSERT_FALSE_MESSAGE(H::wake_armed(), "ship art needs no timed wake");
}

void test_sleep_with_a_live_page_draws_it_and_arms_the_wake() {
  setup_banks();
  put("/data/news.json", "");
  using net::feeds::Headline;
  Headline h[1];
  snprintf(h[0].title, sizeof h[0].title, "Ferry timetable changes from Monday");
  snprintf(h[0].source, sizeof h[0].source, "Harbor Times");
  snprintf(h[0].link, sizeof h[0].link, "https://news.example/b");
  h[0].time = T0 - 3600;
  TEST_ASSERT_TRUE(net::feeds::save_news(h, 1, T0 - 7200));
  use_mode(Q::Mode::News);
  hal::kv::set("sw", "lk_off", "1");
  sh::boot();
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_TRUE(run_until_sleep(900));
  check_golden("lock_news_sleep");  // 2 hours ago, offline (the last wake could not fetch)
  TEST_ASSERT_TRUE(H::wake_armed());
  TEST_ASSERT_TRUE(Q::next_wake() > T0);
}

// ================================================================ the quiet wake

void test_quiet_wake_fetches_news_and_sleeps_again_without_the_launcher() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  sleepmgr::resume_save(sh::kReader, 1234);  // the user slept in a book
  arm_wake_now();
  H::wake_set_timer_wake(true);
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_EQUAL_MESSAGE(1, boot_try(), "this boot counts until the self-test passes");
  TEST_ASSERT_TRUE_MESSAGE(H::net_calls().empty(), "S5: no network work while the boot is unconfirmed");
  TEST_ASSERT_EQUAL_MESSAGE(1, shows(), "first frame: the cached lock screen, never the launcher");
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_TRUE_MESSAGE(exists("/data/news.json"), "the feeds must have been fetched during the wake");
  check_golden("lock_news_wake");
  TEST_ASSERT_FALSE_MESSAGE(g_pending_at_sleep, "slept before the self-test finished (S5)");
  TEST_ASSERT_EQUAL_MESSAGE(0, boot_try(), "the quiet wake must clear boot_try");
  TEST_ASSERT_TRUE_MESSAGE(H::ota_marked_valid(), "the image is confirmed by a quiet wake too");
  TEST_ASSERT_EQUAL_MESSAGE(2, shows(), "one more refresh only because there was news");
  TEST_ASSERT_TRUE(H::wake_armed());
  // 30 min after the attempt (made a few seconds into the wake), less the drift allowance
  TEST_ASSERT_TRUE(H::wake_armed_seconds() > 1700 && H::wake_armed_seconds() <= 1800 - 27);
  uint32_t id = 0;
  int32_t arg = 0;
  TEST_ASSERT_TRUE_MESSAGE(sleepmgr::resume_load(&id, &arg), "the resume slot must survive a quiet wake");
  TEST_ASSERT_EQUAL(sh::kReader, (int)id);
  TEST_ASSERT_EQUAL(1234, arg);
  TEST_ASSERT_FALSE_MESSAGE(sys::radio::wifi_up() && sys::radio::wifi_refs() > 0, "the radio is released");
  const std::string pl = slurp("/data/power.jsonl");
  TEST_ASSERT_TRUE_MESSAGE(pl.find("\"wake\":\"lock\"") != std::string::npos, "the wake is recorded in the power log");
  TEST_ASSERT_TRUE(pl.find("\"mode\":\"news\"") != std::string::npos);
  TEST_ASSERT_TRUE(pl.find("\"ok\":1") != std::string::npos);
}

void test_quiet_wake_with_a_usb_host_stays_awake() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  H::power_set_usb_host(true);
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(900), "a USB host is present: the quiet wake must not deep-sleep");
  TEST_ASSERT_TRUE(H::ota_marked_valid());
  TEST_ASSERT_TRUE_MESSAGE(sh::stack().top() == &sh::home_screen, "the launcher takes over");
}

void test_quiet_wake_github_sends_the_token_to_the_listed_host_only() {
  setup_banks();
  link_github();
  saved_wifi();
  fx_add(Q::kGithubUrl, kIssues);
  fx_flush();
  use_mode(Q::Mode::GitHub);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_TRUE_MESSAGE(H::net_calls().empty(), "no fetch before the boot is confirmed");
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_TRUE(hal::fs::mount());  // the sleep sequence unmounted the card
  bool auth = false;
  int calls = 0;
  for (const auto& c : H::net_calls()) {
    if (c.url != Q::kGithubUrl) continue;
    calls++;
    for (const auto& hd : c.hdrs)
      if (hd == "Authorization: Bearer tok_secret_1") auth = true;
  }
  TEST_ASSERT_EQUAL(1, calls);
  TEST_ASSERT_TRUE(auth);
  Q::GhItem it[Q::kGhMax];
  int n = 0;
  int64_t fetched = 0;
  TEST_ASSERT_TRUE(Q::github_load(it, Q::kGhMax, &n, &fetched));
  TEST_ASSERT_EQUAL(3, n);
  TEST_ASSERT_TRUE_MESSAGE(fetched >= T0 && fetched < T0 + 60, "fetched just after the confirm");
  check_golden("lock_github_wake");
  TEST_ASSERT_FALSE(Q::last_offline());
  // the token is not on the card anywhere
  const std::string c = slurp("/cache/lock_github.txt");
  TEST_ASSERT_TRUE(c.find("tok_secret_1") == std::string::npos);
}

void test_quiet_wake_without_a_linked_account_is_offline() {
  setup_banks();
  saved_wifi();
  fx_add(Q::kGithubUrl, kIssues);
  fx_flush();
  use_mode(Q::Mode::GitHub);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_TRUE(H::net_calls().empty() || H::net_calls().back().url != Q::kGithubUrl);
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_TRUE(Q::last_offline());
}

void test_quiet_wake_skip_low_battery_redraws_the_offline_footer_without_a_fetch() {
  setup_banks();
  setup_news();
  saved_wifi();
  using net::feeds::Headline;
  Headline h[2];
  snprintf(h[0].title, sizeof h[0].title, "Tall ships gather for the autumn regatta in the old harbour");
  snprintf(h[0].source, sizeof h[0].source, "Harbor Times");
  h[0].time = T0 - 4 * 3600;
  snprintf(h[1].title, sizeof h[1].title, "Ferry timetable changes from Monday");
  snprintf(h[1].source, sizeof h[1].source, "Harbor Times");
  h[1].time = T0 - 5 * 3600;
  TEST_ASSERT_TRUE(net::feeds::save_news(h, 2, T0 - 3 * 3600));
  use_mode(Q::Mode::News);
  H::power_set_battery({true, 12, 3600, false});
  H::net_set_aps({});
  const size_t calls0 = H::net_calls().size();
  arm_wake_now();
  H::wake_set_timer_wake(true);
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_EQUAL(1, shows());  // the cached page first
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_EQUAL_MESSAGE(calls0, H::net_calls().size(), "no network at 12 % battery");
  TEST_ASSERT_EQUAL_MESSAGE(1, shows(), "the first frame already says offline: one refresh");
  check_golden("lock_news_offline");  // "updated 3 hours ago . offline"
  TEST_ASSERT_FALSE_MESSAGE(H::wake_armed(), "below 20 % no further timer wake is armed (N4)");
  const std::string pl = slurp("/data/power.jsonl");
  TEST_ASSERT_TRUE(pl.find("\"skip\":\"low battery\"") != std::string::npos);
}

void test_quiet_wake_skip_no_saved_wifi_and_quiet_hours_and_safe_mode() {
  use_mode(Q::Mode::News);
  setup_news();
  Q::Hooks h = {nullptr, hour_hook, nullptr};
  Q::set_hooks(h);
  g_hour_offset = 0;
  Q::Result r = Q::refresh(Q::Mode::News, T0);
  TEST_ASSERT_EQUAL((int)Q::Skip::NoWifi, (int)r.skip);
  TEST_ASSERT_TRUE(r.offline && !r.fetched);
  TEST_ASSERT_TRUE(Q::last_offline());
  saved_wifi();
  Q::set_quiet_hours(true);
  r = Q::refresh(Q::Mode::News, T0 + 11 * 3600);  // 23:00
  TEST_ASSERT_EQUAL((int)Q::Skip::QuietHours, (int)r.skip);
  Q::set_quiet_hours(false);
  const size_t calls0 = H::net_calls().size();
  sys::safemode::set_active(true);
  r = Q::refresh(Q::Mode::News, T0);
  TEST_ASSERT_EQUAL((int)Q::Skip::SafeMode, (int)r.skip);
  TEST_ASSERT_EQUAL(calls0, H::net_calls().size());
  sys::safemode::set_active(false);
  r = Q::refresh(Q::Mode::Todo, T0);  // a local page never fetches
  TEST_ASSERT_FALSE(r.live || r.offline || r.fetched);
}

void test_quiet_wake_failed_fetch_keeps_the_cache_and_says_offline() {
  setup_banks();
  saved_wifi();
  put("/data/feeds.json", "{\"v\":1,\"feeds\":[{\"name\":\"Harbor Times\",\"url\":\"https://news.example/feed.xml\"}]}");
  fx_add("https://news.example/feed.xml", "oops", 500);
  fx_flush();
  using net::feeds::Headline;
  Headline h[1];
  snprintf(h[0].title, sizeof h[0].title, "Cached headline");
  snprintf(h[0].source, sizeof h[0].source, "Harbor Times");
  snprintf(h[0].link, sizeof h[0].link, "https://news.example/cached");
  TEST_ASSERT_TRUE(net::feeds::save_news(h, 1, T0 - 7200));
  use_mode(Q::Mode::News);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_TRUE(Q::last_offline());
  TEST_ASSERT_TRUE(hal::fs::mount());  // the sleep sequence unmounted the card
  net::feeds::Headline back[2];
  int n = 0;
  int64_t f = 0;
  TEST_ASSERT_TRUE(net::feeds::load_news(back, 2, &n, &f));
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_EQUAL(T0 - 7200, f);
}

// Network activity (wifi_on or an http request) records boot_try at the moment it starts, inside the loop step.
static int g_bt_at_net = -1;
static void on_net_activity() {
  if (g_bt_at_net == -1) g_bt_at_net = boot_try();
  longjmp(g_jmp, 1);  // the reset: power is gone mid-fetch (run_until_sleep returns false, g_slept stays false)
}
// Runs the loop until the first net activity, abandons the boot there and returns boot_try as it was at that moment
// (-1: no net activity happened).
static int boot_try_at_first_net_call(int steps) {
  g_bt_at_net = -1;
  H::net_set_activity_hook(on_net_activity);
  run_until_sleep(steps);
  H::net_set_activity_hook(nullptr);
  return g_bt_at_net;
}

void test_quiet_wake_confirms_before_the_first_net_call_and_a_reset_mid_fetch_costs_nothing() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  for (int round = 0; round < 4; round++) {  // more than the 3-failed-boots limit
    if (round > 0) {  // the reset: RAM state is gone, NVS and the card are kept
      sh::reset();
      sys::radio::reset();
    }
    arm_wake_now();
    H::wake_set_timer_wake(true);
    const size_t n0 = H::net_calls().size();
    TEST_ASSERT_EQUAL_MESSAGE((int)apps::Flow::Run, (int)sh::boot(), "never rolled back by earlier quiet wakes");
    TEST_ASSERT_EQUAL_MESSAGE(n0, H::net_calls().size(), "no net call during boot");
    TEST_ASSERT_EQUAL_MESSAGE(0, boot_try_at_first_net_call(900), "confirmed (boot_try 0) BEFORE the first net call");
    // the reset: abandon the boot here, mid-fetch, and boot again
  }
  TEST_ASSERT_EQUAL(0, boot_try());
  TEST_ASSERT_TRUE(H::ota_marked_valid());
}

void test_back_held_at_boot_still_rolls_back_on_a_quiet_wake() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  H::input_push(hal::input::Back, 400);
  TEST_ASSERT_EQUAL((int)apps::Flow::Restart, (int)sh::boot());
  TEST_ASSERT_TRUE_MESSAGE(H::net_calls().empty(), "the rollback happens before any fetch");
}

void test_three_unconfirmed_boots_still_roll_back_on_a_quiet_wake() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  hal::kv::set("sw", "boot_try", "3");
  arm_wake_now();
  H::wake_set_timer_wake(true);
  TEST_ASSERT_EQUAL((int)apps::Flow::Restart, (int)sh::boot());
}

void test_power_during_the_wake_cancels_it_and_starts_the_normal_ui() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  H::input_push(hal::input::Power, 100000);  // held from the first poll on
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_TRUE_MESSAGE(H::net_calls().empty(), "cancelled before the fetch");
  sh::loop_once();  // the first pass sees Power held: the quiet wake is cancelled here
  TEST_ASSERT_TRUE_MESSAGE(H::net_calls().empty(), "cancelled before the fetch");
  // the frame on the panel is Home, not the lock screen
  H::input_clear();
  H::input_push(0, 100000);
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(900), "the press that cancelled the wake must not also sleep the device");
  TEST_ASSERT_EQUAL_MESSAGE(0, boot_try(), "the normal self-test confirmed the boot");
  TEST_ASSERT_TRUE(H::ota_marked_valid());
  check_golden("lock_cancelled_home");
}

void test_power_pressed_after_the_frame_cancels_before_the_self_test_ends() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_EQUAL(1, shows());
  H::input_push(0, 20);
  H::input_push(hal::input::Power, 15);
  H::input_push(0, 100000);
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(900), "Power cancels the quiet wake: the device stays awake");
  TEST_ASSERT_TRUE_MESSAGE(shows() >= 2, "Home is drawn after the cancel");
  TEST_ASSERT_EQUAL(0, boot_try());
}

void test_an_alarm_due_during_the_wake_hands_over_to_the_normal_ui() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  sys::alarm::Alarm a;
  a.due = hal::clock::now() + 2;
  snprintf(a.text, sizeof a.text, "Tea");
  sys::alarm::set(sys::alarm::Kind::Timer, a);
  H::advance_ms(6000);
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(700), "an alarm that came due must not be slept through");
}

void test_an_alarm_wake_is_not_a_quiet_wake() {
  setup_banks();
  setup_news();
  saved_wifi();
  use_mode(Q::Mode::News);
  arm_wake_now();
  sys::alarm::Alarm a;
  a.due = T0 + 30;
  snprintf(a.text, sizeof a.text, "Tea");
  a.dur_s = 30;
  sys::alarm::set(sys::alarm::Kind::Timer, a);
  H::wake_set_timer_wake(true);
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_TRUE_MESSAGE(H::net_calls().empty(), "no fetch: the normal UI owns this wake");
  TEST_ASSERT_FALSE_MESSAGE(run_until_sleep(900), "a normal boot does not sleep by itself");
}

void test_mode_changed_to_ship_before_the_wake_shows_the_sleep_screen() {
  setup_banks();
  use_mode(Q::Mode::Ship);
  arm_wake_now();
  H::wake_set_timer_wake(true);
  H::display_clear_calls();
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  TEST_ASSERT_EQUAL(1, shows());
  TEST_ASSERT_TRUE(run_until_sleep(900));
  TEST_ASSERT_FALSE_MESSAGE(H::wake_armed(), "ship art has no timed wake: the stale one is not re-armed");
  TEST_ASSERT_EQUAL(0, Q::next_wake());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_modes_parse_cycle_and_unknown_is_ship);
  RUN_TEST(test_intervals_defaults_and_settings);
  RUN_TEST(test_quiet_hours_window);
  RUN_TEST(test_skip_rules);
  RUN_TEST(test_footer_text);
  RUN_TEST(test_github_parse_save_load_and_corrupt);
  RUN_TEST(test_arm_next_for_a_live_page_and_not_for_others);
  RUN_TEST(test_arm_next_follows_the_last_attempt_and_the_interval);
  RUN_TEST(test_arm_next_skips_over_quiet_hours);
  RUN_TEST(test_local_minute_of_day_from_the_hour_hook);
  RUN_TEST(test_quiet_window_edges_follow_the_minute_not_the_hour);
  RUN_TEST(test_footer_offline_at_wake_predicts_a_skip);
  RUN_TEST(test_no_timer_wake_below_the_battery_threshold_until_charging);
  RUN_TEST(test_alarm_that_comes_sooner_keeps_its_timer);
  RUN_TEST(test_pending_rules);
  RUN_TEST(test_page_todo);
  RUN_TEST(test_page_todo_empty);
  RUN_TEST(test_page_reminders);
  RUN_TEST(test_page_github_and_offline_footer);
  RUN_TEST(test_page_github_not_updated_yet);
  RUN_TEST(test_page_weather);
  RUN_TEST(test_page_news);
  RUN_TEST(test_page_book_with_cover);
  RUN_TEST(test_page_book_without_cover_or_book);
  RUN_TEST(test_clock_interval_choices);
  RUN_TEST(test_clock_only_intervals_do_not_leak_into_live_pages);
  RUN_TEST(test_clock_next_wake_is_the_next_minute_boundary);
  RUN_TEST(test_clock_arm_next_arms_the_boundary_without_drift_early_wake);
  RUN_TEST(test_clock_quiet_hours_drop_to_fifteen_minutes);
  RUN_TEST(test_clock_shown_time_and_hourly_clean);
  RUN_TEST(test_page_clock_12h);
  RUN_TEST(test_page_clock_24h);
  RUN_TEST(test_page_clock_quiet_hours_footer);
  RUN_TEST(test_page_clock_unset);
  RUN_TEST(test_clock_mode_in_the_settings_page);
  RUN_TEST(test_settings_page_changes_mode_interval_and_quiet_hours);
  RUN_TEST(test_ship_art_stays_the_default_sleep_screen);
  RUN_TEST(test_sleep_with_a_live_page_draws_it_and_arms_the_wake);
  RUN_TEST(test_quiet_wake_fetches_news_and_sleeps_again_without_the_launcher);
  RUN_TEST(test_clock_wake_never_starts_wifi_and_is_one_quiet_refresh);
  RUN_TEST(test_clock_wake_without_saved_wifi_or_in_quiet_hours_still_updates);
  RUN_TEST(test_quiet_wake_with_a_usb_host_stays_awake);
  RUN_TEST(test_quiet_wake_github_sends_the_token_to_the_listed_host_only);
  RUN_TEST(test_quiet_wake_without_a_linked_account_is_offline);
  RUN_TEST(test_quiet_wake_skip_low_battery_redraws_the_offline_footer_without_a_fetch);
  RUN_TEST(test_quiet_wake_skip_no_saved_wifi_and_quiet_hours_and_safe_mode);
  RUN_TEST(test_quiet_wake_failed_fetch_keeps_the_cache_and_says_offline);
  RUN_TEST(test_quiet_wake_confirms_before_the_first_net_call_and_a_reset_mid_fetch_costs_nothing);
  RUN_TEST(test_back_held_at_boot_still_rolls_back_on_a_quiet_wake);
  RUN_TEST(test_three_unconfirmed_boots_still_roll_back_on_a_quiet_wake);
  RUN_TEST(test_power_during_the_wake_cancels_it_and_starts_the_normal_ui);
  RUN_TEST(test_power_pressed_after_the_frame_cancels_before_the_self_test_ends);
  RUN_TEST(test_an_alarm_due_during_the_wake_hands_over_to_the_normal_ui);
  RUN_TEST(test_an_alarm_wake_is_not_a_quiet_wake);
  RUN_TEST(test_mode_changed_to_ship_before_the_wake_shows_the_sleep_screen);
  return UNITY_END();
}
