// test_power (Phase 5.5b, task P1): perf::Boost nesting, light-sleep policy in host idle(), powerlog accounting and
// the hourly file, drop-per-hour estimate, ship pulse throttling, the Diagnostics Power page golden.
// Golden: test/golden/diag_power.png (byte-compared; mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites).
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/diagnostics.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/kv.h"
#include "hal/power.h"
#include "lua/api.h"
#include "lua/ship_screen.h"
#include "sys/fsutil.h"
#include "sys/perf.h"
#include "sys/powerlog.h"
#include "sys/radio.h"
#include "sys/sleep_gate.h"
#include "ui/dl.h"
#include "ui/screen.h"

namespace hal::host {  // defined in hal/host/power_host.cpp (declared here: hooks.h belongs to another task)
uint32_t power_light_sleep_total_ms();
int power_light_sleep_count();
}  // namespace hal::host

namespace H = hal::host;
namespace PL = sys::powerlog;
namespace sh = apps::shell;
namespace api = lua::api;
using input::Key;

static std::string g_tmp;

static void put(const std::string& rel, const std::string& data) {
  std::string full = g_tmp + rel;
  for (size_t i = 1; i < full.size(); i++)
    if (full[i] == '/') mkdir(full.substr(0, i).c_str(), 0755);
  FILE* f = fopen(full.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}
static std::string slurp(const char* rel) {
  std::string out;
  FILE* f = fopen((g_tmp + rel).c_str(), "rb");
  if (!f) return out;
  char b[1024];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  fclose(f);
  return out;
}
static int count_lines(const std::string& s) {
  int n = 0;
  for (char c : s) n += c == '\n';
  return n;
}

alignas(8) static uint8_t g_arena[ui::DisplayList::ARENA_BYTES];
static ui::DisplayList dl;
static std::vector<std::string> g_log;
static void sink(void*, const char* line, size_t n) { g_log.emplace_back(line, n); }

void setUp() {
  H::reset_all();
  sh::reset();
  lua::ship_screen::reset();
  api::close();
  sys::radio::reset();
  g_log.clear();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/power_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  H::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  TEST_ASSERT_TRUE(dl.bind(g_arena, sizeof g_arena));
  api::set_log_sink(sink, nullptr);
}
void tearDown() {
  lua::ship_screen::reset();
  api::close();
  H::fs_set_root(nullptr);
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---------------- perf::Boost ----------------
static int g_mhz_calls = 0, g_mhz_last = 0;
static void fake_set_mhz(int m) {
  g_mhz_calls++;
  g_mhz_last = m;
}

void test_boost_nests_and_restores() {
  TEST_ASSERT_EQUAL_INT(80, sys::perf::mhz());
  {
    sys::perf::Boost a;
    TEST_ASSERT_EQUAL_INT(240, sys::perf::mhz());
    {
      sys::perf::Boost b;
      TEST_ASSERT_EQUAL_INT(2, sys::perf::depth());
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(240, sys::perf::mhz(), "inner exit keeps the boost");
  }
  TEST_ASSERT_EQUAL_INT(80, sys::perf::mhz());
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
  TEST_ASSERT_EQUAL_UINT32(1, sys::perf::boosts_started());
  TEST_ASSERT_EQUAL_UINT32(2, sys::perf::total_started());
}

void test_backend_called_only_on_edges() {
  g_mhz_calls = 0;
  sys::perf::set_backend(fake_set_mhz);
  TEST_ASSERT_EQUAL_INT(1, g_mhz_calls);
  TEST_ASSERT_EQUAL_INT(80, g_mhz_last);
  {
    sys::perf::Boost a;
    sys::perf::Boost b;
    TEST_ASSERT_EQUAL_INT(2, g_mhz_calls);
    TEST_ASSERT_EQUAL_INT(240, g_mhz_last);
  }
  TEST_ASSERT_EQUAL_INT(3, g_mhz_calls);
  TEST_ASSERT_EQUAL_INT(80, g_mhz_last);
  sys::perf::reset();
}

void test_lua_pcall_runs_boosted() {
  api::set_tz(timeutil::Tz());
  put("/ships/t.lua", "function ship.render(ui) ui.heading('x') end\nfunction ship.press(k) end\n");
  TEST_ASSERT_TRUE(api::open("/ships/t.lua"));
  TEST_ASSERT_TRUE_MESSAGE(sys::perf::boosts_started() >= 1, "loading and running the chunk boosted");
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, sys::perf::depth(), "and released");
  const uint32_t before = sys::perf::boosts_started();
  api::press("ok", false);
  TEST_ASSERT_TRUE(sys::perf::boosts_started() > before);
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
}

// ---------------- light sleep policy ----------------
void test_policy_function() {
  TEST_ASSERT_TRUE(PL::light_sleep_allowed(false, false, false, false));
  TEST_ASSERT_FALSE(PL::light_sleep_allowed(true, false, false, false));
  TEST_ASSERT_FALSE(PL::light_sleep_allowed(false, true, false, false));
  TEST_ASSERT_FALSE(PL::light_sleep_allowed(false, false, true, false));
  TEST_ASSERT_FALSE(PL::light_sleep_allowed(false, false, false, true));
}

void test_idle_sleeps_only_when_allowed() {
  hal::power::idle(10);
  TEST_ASSERT_EQUAL_INT(1, H::power_light_sleep_count());
  TEST_ASSERT_EQUAL_UINT32(10, H::power_light_sleep_total_ms());
  H::power_set_usb_host(true);
  hal::power::idle(10);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, H::power_light_sleep_count(), "never with a USB host (S4, includes USB Drive)");
  H::power_set_usb_host(false);
  TEST_ASSERT_EQUAL(sys::radio::Status::Ok, sys::radio::wifi_acquire());
  hal::power::idle(10);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, H::power_light_sleep_count(), "never with Wi-Fi up (a transfer holds it)");
  sys::radio::wifi_release();
  hal::power::idle(10);  // lingering Wi-Fi is still up for 60 s
  TEST_ASSERT_EQUAL_INT(1, H::power_light_sleep_count());
  H::advance_ms(sys::radio::kIdleOffMs);
  sys::radio::tick();
  hal::power::idle(10);
  TEST_ASSERT_EQUAL_INT(2, H::power_light_sleep_count());
  TEST_ASSERT_EQUAL_UINT32(50, H::power_idle_total_ms());
}

// ---------------- powerlog ----------------
void test_time_accounting() {
  PL::reset();
  PL::poll();  // starts the clock
  H::advance_ms(1000);
  PL::poll();
  hal::power::idle(500);  // light sleep
  hal::power::idle(500);
  H::power_set_usb_host(true);
  hal::power::idle(250);  // delay: active
  const PL::Totals& t = PL::totals();
  TEST_ASSERT_EQUAL_UINT32(1250, t.active_ms);
  TEST_ASSERT_EQUAL_UINT32(1000, t.light_ms);
  TEST_ASSERT_EQUAL_UINT32(0, t.deep_ms);
}

void test_radio_on_time_and_refresh_counts() {
  PL::reset();
  PL::poll();
  TEST_ASSERT_EQUAL(sys::radio::Status::Ok, sys::radio::wifi_acquire());
  H::advance_ms(2000);
  PL::poll();
  TEST_ASSERT_EQUAL_UINT32(2000, PL::totals().wifi_ms);
  TEST_ASSERT_EQUAL_UINT32(0, PL::totals().ble_ms);
  PL::note_refresh(0);
  PL::note_refresh(3);
  PL::note_refresh(3);
  PL::note_refresh(9);  // ignored
  TEST_ASSERT_EQUAL_UINT32(1, PL::totals().refresh[0]);
  TEST_ASSERT_EQUAL_UINT32(2, PL::totals().refresh[3]);
}

void test_hourly_line_written_and_cap_trimmed() {
  PL::reset();
  PL::poll();
  PL::note_refresh(2);
  for (int i = 0; i < 60; i++) {
    H::advance_ms(60 * 1000);
    PL::poll();
  }
  std::string f = slurp("/data/power.jsonl");
  TEST_ASSERT_EQUAL_INT(1, count_lines(f));
  TEST_ASSERT_NOT_NULL(strstr(f.c_str(), "\"act\":3600"));
  TEST_ASSERT_NOT_NULL(strstr(f.c_str(), "\"ref\":[0,0,1,0]"));
  TEST_ASSERT_NOT_NULL(strstr(f.c_str(), "\"pct\":80"));
  // The next hour starts empty.
  for (int i = 0; i < 60; i++) {
    H::advance_ms(60 * 1000);
    PL::poll();
  }
  f = slurp("/data/power.jsonl");
  TEST_ASSERT_EQUAL_INT(2, count_lines(f));
  TEST_ASSERT_NOT_NULL(strstr(f.c_str(), "\"ref\":[0,0,0,0]"));
  // Cap: fill the file to the limit, then one more hour trims it to kKeepLines.
  std::string big;
  const std::string line = "{\"t\":0,\"act\":3600,\"ls\":0,\"ds\":0,\"ref\":[0,0,0,0],\"wifi\":0,\"ble\":0,\"pct\":50,\"chg\":0}\n";
  while (big.size() <= PL::kMaxBytes) big += line;
  put("/data/power.jsonl", big);
  for (int i = 0; i < 60; i++) {
    H::advance_ms(60 * 1000);
    PL::poll();
  }
  f = slurp("/data/power.jsonl");
  TEST_ASSERT_EQUAL_INT((int)PL::kKeepLines, count_lines(f));
  TEST_ASSERT_TRUE(f.size() < PL::kMaxBytes);
}

void test_no_card_does_not_crash_and_resets_the_hour() {
  hal::fs::unmount();
  PL::reset();
  PL::poll();
  H::advance_ms(PL::kHourMs);
  PL::poll();
  TEST_ASSERT_EQUAL_UINT32(PL::kHourMs, PL::totals().active_ms);
}

void test_drop_per_hour_estimate() {
  PL::reset();
  TEST_ASSERT_EQUAL_INT(-1, PL::drop_per_hour_x10());
  H::power_set_battery({true, 80, 3900, false});
  PL::poll();
  TEST_ASSERT_EQUAL_INT_MESSAGE(-1, PL::drop_per_hour_x10(), "one sample is not enough");
  H::advance_ms(10 * 60 * 1000);
  H::power_set_battery({true, 79, 3890, false});
  PL::poll();
  TEST_ASSERT_EQUAL_INT_MESSAGE(-1, PL::drop_per_hour_x10(), "span under 20 minutes");
  H::advance_ms(50 * 60 * 1000);
  H::power_set_battery({true, 78, 3880, false});
  for (int i = 0; i < 12; i++) {  // poll every 5 min boundary
    PL::poll();
  }
  H::power_set_battery({true, 77, 3870, false});
  H::advance_ms(PL::kSampleMs);
  PL::poll();
  // 80 -> 77 over 65 minutes = 2.77 %/h = 27 tenths
  const int d = PL::drop_per_hour_x10();
  TEST_ASSERT_TRUE_MESSAGE(d >= 26 && d <= 28, "about 2.7 %/h");
}

void test_drop_estimate_ignores_charging_history() {
  PL::reset();
  H::power_set_battery({true, 30, 3600, true});
  PL::poll();
  H::advance_ms(30 * 60 * 1000);
  H::power_set_battery({true, 60, 3900, true});
  PL::poll();
  H::advance_ms(PL::kSampleMs);
  H::power_set_battery({true, 60, 3900, false});
  PL::poll();
  H::advance_ms(30 * 60 * 1000);
  H::power_set_battery({true, 59, 3890, false});
  PL::poll();
  H::advance_ms(PL::kSampleMs);
  PL::poll();
  const int d = PL::drop_per_hour_x10();
  TEST_ASSERT_TRUE_MESSAGE(d >= 0 && d <= 20, "charge history (30 to 60) is not part of the run");
}

void test_deep_sleep_gap_counts_at_next_boot() {
  hal::clock::set(1700000000);
  PL::reset();
  PL::poll();
  H::advance_ms(5000);
  PL::before_deep_sleep();
  // wake 8 hours later: new boot, clock moved on, powerlog state forgotten
  PL::reset();
  hal::clock::set(1700000000 + 8 * 3600);
  PL::poll();
  TEST_ASSERT_EQUAL_UINT32(8u * 3600 * 1000 - 5000, PL::totals().deep_ms);
  TEST_ASSERT_TRUE_MESSAGE(PL::sample_count() >= 2, "pre-sleep sample seeded for the drop estimate");
  // the marker is consumed: another boot does not count it twice
  PL::reset();
  PL::poll();
  TEST_ASSERT_EQUAL_UINT32(0, PL::totals().deep_ms);
}

// ---------------- ship pulse throttle ----------------
static const ui::Screen kRoot = {nullptr, nullptr, nullptr, nullptr, nullptr};
static void start_pulse_ship() {
  put("/ships/t.lua", R"(
function ship.render(ui) ui.heading("Hi") end
function ship.launch() ship.every(500) end
function ship.pulse() ship.log("pulse") end)");
  sh::stack().push(&kRoot);
  lua::ship_screen::set_ship("/ships/t.lua");
  sh::push(&lua::ship_screen::screen);
}
static void frame() {
  sh::stack().draw();
  uint32_t busy = 0;
  hal::display::show(hal::display::Mode::Fast, &busy);
}

void test_pulse_normal_rate_while_keys_are_recent() {
  start_pulse_ship();
  frame();
  for (int i = 0; i < 4; i++) {
    H::advance_ms(500);
    sh::stack().tick();
  }
  TEST_ASSERT_EQUAL_INT(4, (int)g_log.size());
}

void test_pulse_throttled_after_a_quiet_minute_and_restored_by_a_key() {
  start_pulse_ship();
  frame();
  H::advance_ms(60000);  // quiet threshold reached
  sh::stack().tick();    // one pulse arrives (last pulse was 60 s ago)
  const size_t base = g_log.size();
  TEST_ASSERT_EQUAL_INT(1, (int)base);
  // 10 s of ticking every 500 ms: at most 2 more pulses (one per 5 s), not 20
  for (int i = 0; i < 20; i++) {
    H::advance_ms(500);
    sh::stack().tick();
  }
  const size_t slow = g_log.size() - base;
  TEST_ASSERT_TRUE_MESSAGE(slow >= 1 && slow <= 2, "about one pulse per 5 s");
  // a key press restores the normal rate
  sh::stack().key(Key::Left, false);
  const size_t after_key = g_log.size();
  for (int i = 0; i < 4; i++) {
    H::advance_ms(500);
    sh::stack().tick();
  }
  TEST_ASSERT_EQUAL_INT(4, (int)(g_log.size() - after_key));
}

// ---------------- Diagnostics Power page ----------------
typedef std::vector<uint8_t> Bytes;
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes now(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  const size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, now.data(), now.size());
  TEST_ASSERT_TRUE(n > 0);
  now.resize(n);
  const std::string path = std::string("test/golden/") + name + ".png";
  auto write_bytes = [](const std::string& p, const Bytes& b) {
    FILE* f = fopen(p.c_str(), "wb");
    if (!f) return;
    fwrite(b.data(), 1, b.size(), f);
    fclose(f);
  };
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_bytes(path, now);
    return;
  }
  Bytes want;
  FILE* f = fopen(path.c_str(), "rb");
  if (f) {
    uint8_t buf[4096];
    size_t k;
    while ((k = fread(buf, 1, sizeof buf, f)) > 0) want.insert(want.end(), buf, buf + k);
    fclose(f);
  }
  if (want.empty() || want != now) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing or mismatch (UPDATE_GOLDEN=1 rewrites); see <name>.actual.png");
  }
}

void test_diagnostics_power_page_golden() {
  hal::clock::set(1700000000);
  PL::reset();
  H::power_set_battery({true, 72, 3850, false});
  PL::poll();
  H::advance_ms(40 * 60 * 1000);
  hal::power::idle(20 * 60 * 1000);
  H::power_set_battery({true, 71, 3840, false});
  H::advance_ms(PL::kSampleMs);
  PL::poll();
  PL::note_refresh(0);
  for (int i = 0; i < 7; i++) PL::note_refresh(2);
  for (int i = 0; i < 120; i++) PL::note_refresh(3);
  apps::Diagnostics d;
  auto shot = [] { return Bytes(hal::display::fb(), hal::display::fb() + 48000); };
  d.on_event({Key::Right, false});
  d.draw();
  const Bytes after_short = shot();
  d.on_event({Key::Right, false});
  d.draw();
  TEST_ASSERT_TRUE_MESSAGE(after_short == shot(), "short Right presses stay on the system page (key tester)");
  d.on_event({Key::Right, true});
  d.draw();
  const Bytes power = shot();
  TEST_ASSERT_TRUE(power != after_short);
  check_golden("diag_power");
  d.on_event({Key::Left, true});
  d.draw();
  TEST_ASSERT_TRUE_MESSAGE(shot() != power, "hold Left returns to the system page");
}

static void test_sleep_gate_policy() {
  using namespace sys::sleepgate;
  Gate b;
  on_boot(b, 100);
  TEST_ASSERT_FALSE(may_sleep(b, 100, true));
  TEST_ASSERT_FALSE(may_sleep(b, 100 + kKeyHoldMs - 1, true));
  TEST_ASSERT_TRUE(may_sleep(b, 100 + kKeyHoldMs, true));
  Gate g;
  uint32_t now = 100;
  TEST_ASSERT_TRUE(may_sleep(g, now, true));
  // Budget exhausted: a detection window of at least 1 s opens.
  on_slept(g, kSleepBudgetMs);
  TEST_ASSERT_FALSE(may_sleep(g, now, true));
  TEST_ASSERT_TRUE(kDetectWindowMs >= 1000);
  TEST_ASSERT_FALSE(may_sleep(g, now + kDetectWindowMs - 1, true));
  TEST_ASSERT_TRUE(may_sleep(g, now + kDetectWindowMs, true));
  // Host / charger seen: hold off, and every sighting renews it.
  now += 5000;
  TEST_ASSERT_FALSE(may_sleep(g, now, false));
  TEST_ASSERT_FALSE(may_sleep(g, now + kHoldOffMs - 1, true));
  TEST_ASSERT_TRUE(may_sleep(g, now + kHoldOffMs, true));
  // Key wake or key down: stay awake kKeyHoldMs (>= 5 s) so recovery step 3 works; never shortens a longer hold.
  now += 10000;
  on_key(g, now);
  TEST_ASSERT_TRUE(kKeyHoldMs >= 5000);
  TEST_ASSERT_FALSE(may_sleep(g, now + kKeyHoldMs - 1, true));
  TEST_ASSERT_TRUE(may_sleep(g, now + kKeyHoldMs, true));
  now += 20000;
  on_key(g, now);
  may_sleep(g, now + 1, false);  // host hold-off (2 s) is shorter than the key hold
  TEST_ASSERT_FALSE(may_sleep(g, now + kKeyHoldMs - 1, true));
  // Wrap-safe near UINT32_MAX.
  Gate w;
  on_key(w, 0xFFFFFFF0u);
  TEST_ASSERT_FALSE(may_sleep(w, 0xFFFFFFF0u + 100u, true));
  TEST_ASSERT_TRUE(may_sleep(w, 0xFFFFFFF0u + kKeyHoldMs, true));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_boost_nests_and_restores);
  RUN_TEST(test_backend_called_only_on_edges);
  RUN_TEST(test_lua_pcall_runs_boosted);
  RUN_TEST(test_policy_function);
  RUN_TEST(test_idle_sleeps_only_when_allowed);
  RUN_TEST(test_sleep_gate_policy);
  RUN_TEST(test_time_accounting);
  RUN_TEST(test_radio_on_time_and_refresh_counts);
  RUN_TEST(test_hourly_line_written_and_cap_trimmed);
  RUN_TEST(test_no_card_does_not_crash_and_resets_the_hour);
  RUN_TEST(test_drop_per_hour_estimate);
  RUN_TEST(test_drop_estimate_ignores_charging_history);
  RUN_TEST(test_deep_sleep_gap_counts_at_next_boot);
  RUN_TEST(test_pulse_normal_rate_while_keys_are_recent);
  RUN_TEST(test_pulse_throttled_after_a_quiet_minute_and_restored_by_a_key);
  RUN_TEST(test_diagnostics_power_page_golden);
  return UNITY_END();
}
