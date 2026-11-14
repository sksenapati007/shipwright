// test_companion (Phase 8, task 8X): the unified inbox. Chat rows (unread or unanswered Pages threads), bell rows
// (reminders due within a day or overdue), calendar rows (today's events that have not ended), cloud rows (rain, snow,
// thunder, extreme heat or cold from the cached forecast), the "N notifications" status line, Ok opening the source
// app (a chat row opens its Messages thread), refresh, and the PSRAM table. Goldens: companion_inbox.png,
// companion_empty.png, companion_inbox.png, companion_busy.png.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/calendar.h"
#include "apps/companion.h"
#include "apps/messages.h"
#include "apps/reminders.h"
#include "apps/settings.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "net/ntfy.h"
#include "net/openmeteo.h"
#include "sys/calstore.h"
#include "sys/reminders.h"
#include "sys/perf.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "ui/chrome.h"
#include "ui/widgets.h"

namespace sh = apps::shell;
namespace ms = apps::messages;
namespace cp = apps::companion;
namespace om = net::openmeteo;
namespace nt = net::ntfy;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const int64_t T0 = 1794560400;      // 2026-11-13 09:00 UTC
static const int64_t NOW = T0 + 9 * 3600 + 20 * 60;  // 18:20 UTC
static const int64_t T612 = T0 + 9 * 3600 + 12 * 60;  // 18:12 UTC
static const char* kBase = "https://ntfy.sh";
static const char* kTopic = "abcDEF123xyz";
static std::string g_tmp;

// ---------------------------------------------------------------- helpers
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

struct Fx {
  std::string url, body;
  int status;
};
static std::vector<Fx> g_fx;
static void fx_add(const std::string& url, const std::string& body, int status = 200) {
  for (auto& f : g_fx)
    if (f.url == url) {
      f.body = body;
      f.status = status;
      return;
    }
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
  TEST_ASSERT_TRUE(hal::host::net_load_fixtures((g_tmp + "/fx/fixtures.json").c_str()));
}
static void join_wifi() {
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
}

static std::string jesc(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (c == '\n') o += "\\n";
    else o += c;
  }
  return o + "\"";
}
// One ntfy NDJSON line.
static std::string nline(const std::string& id, int64_t t, const std::string& message, const std::string& title = "") {
  std::string s = "{\"id\":\"" + id + "\",\"time\":" + std::to_string((long long)t) + ",\"event\":\"message\",\"topic\":\"" + kTopic + "\"";
  if (!title.empty()) s += ",\"title\":" + jesc(title);
  return s + ",\"message\":" + jesc(message) + "}\n";
}
static std::string poll_url(const std::string& since) { return std::string(kBase) + "/" + kTopic + "/json?poll=1&since=" + since; }
static std::string reply_url() { return std::string(kBase) + "/" + kTopic + "-r"; }


static std::vector<std::pair<std::string, std::string>> g_seen;  // reply POSTs: url, body
static void observer(const char* url, const char* body) { g_seen.push_back({url, body}); }

static void set_secret(const char* json) { TEST_ASSERT_TRUE(hal::kv::set(nt::kSecretNs, nt::kSecretKey, json)); }
static void configure() {
  char j[160];
  snprintf(j, sizeof j, "{\"base\":\"%s\",\"topic\":\"%s\"}", kBase, kTopic);
  set_secret(j);
}

void setUp() {
  sh::reset();
  cp::reset();
  ms::reset();
  sys::reminders::reset();
  sys::calstore::unload();
  hal::host::reset_all();
  sys::radio::reset();
  sys::settings::reset();
  sys::perf::reset();
  sh::reset();
  g_fx.clear();
  g_seen.clear();
  nt::set_reply_observer(observer);
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/messages_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  hal::host::clock_set_rtc_ok(true);
  hal::clock::set(NOW);
  configure();
}
void tearDown() {
  sh::reset();
  cp::reset();
  ms::reset();
  sys::reminders::reset();
  sys::calstore::unload();
  nt::set_reply_observer(nullptr);
  ui::chrome::rec::set_hook(nullptr);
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


static void press(Key k) { sh::companion_screen.key(k, false); }
static void settle() {
  sh::companion_screen.draw();
  sh::companion_screen.tick();
}
static void open_screen() {
  sh::push(&sh::home_screen);
  sh::push(&sh::companion_screen);
  sh::companion_screen.draw();
}
static void ingest(const std::string& nd) { nt::ingest(nd.data(), nd.size()); }

static std::string g_status;
static void hook(const ui::chrome::rec::Event& e) {
  if (e.kind == ui::chrome::rec::Kind::Text && e.box.y >= 726 && e.box.y < 760) g_status = e.text;
}
static std::string status_text() {
  g_status.clear();
  ui::chrome::rec::set_hook(hook);
  sh::companion_screen.draw();
  ui::chrome::rec::set_hook(nullptr);
  return g_status;
}

static const char* kRefactor = "{\"v\":1,\"title\":\"Refactor agent\",\"body\":\"Done with the parser. Rename the helpers too?\",\"choices\":[\"yes\",\"no\"],\"text\":true}";
static const int64_t MIDNIGHT = T0 - 9 * 3600;  // 2026-11-13 00:00 UTC

static void seed_chats() {
  ingest(nline("a1", T612 - 3600, "Starting the refactor.", "Refactor agent"));
  ingest(nline("b1", T612 - 1800, "Nightly backup finished, 12 GB.", "Backup bot"));
  ingest(nline("c1", T612 - 900, "All green.", "CI helper"));
  ingest(nline("a2", T612, kRefactor));
  nt::reply("c1", -1, "thanks");   // read and answered: not an item
}
static void seed_reminders() {
  TEST_ASSERT_TRUE(sys::reminders::add("Call Anna", NOW - 30 * 60, sys::reminders::Repeat::None) != 0);
  TEST_ASSERT_TRUE(sys::reminders::add("Take the pills", NOW + 10 * 60, sys::reminders::Repeat::None) != 0);
  TEST_ASSERT_TRUE(sys::reminders::add("Next week thing", NOW + 3 * 86400, sys::reminders::Repeat::None) != 0);
  const uint32_t d = sys::reminders::add("Already done", NOW - 600, sys::reminders::Repeat::None);
  TEST_ASSERT_TRUE(sys::reminders::mark_done(d, NOW, timeutil::Tz()));
}
static std::string ev(int64_t s, int64_t e, bool all, const char* t) {
  char b[200];
  snprintf(b, sizeof b, "{\"s\":%lld,\"e\":%lld,\"all\":%s,\"t\":\"%s\"}\n", (long long)s, (long long)e, all ? "true" : "false", t);
  return b;
}
static void seed_events() {
  std::string f = "{\"v\":1,\"synced\":" + std::to_string((long long)NOW) + ",\"source\":\"ics\"}\n";
  f += ev(MIDNIGHT, MIDNIGHT + 86400, true, "Public holiday");
  f += ev(T0, T0 + 1800, false, "Standup");                    // over
  f += ev(NOW - 20 * 60, NOW + 100 * 60, false, "Late movie");  // now
  f += ev(NOW + 70 * 60, NOW + 160 * 60, false, "Dinner with Sam");
  f += ev(MIDNIGHT + 86400 + 3600, MIDNIGHT + 86400 + 7200, false, "Tomorrow thing");  // not today
  put("/data/calendar.jsonl", f);
}
static om::Weather weather(int64_t fetched) {
  om::Weather w;
  snprintf(w.place.name, sizeof w.place.name, "Lisbon");
  w.fetched = fetched;
  w.us = false;
  w.t = 14;
  w.n = 3;
  snprintf(w.days[0].d, sizeof w.days[0].d, "2026-11-13");
  w.days[0].code = 63; w.days[0].hi = 18; w.days[0].lo = 9; w.days[0].pop = 80; w.days[0].wind = 12;
  snprintf(w.days[1].d, sizeof w.days[1].d, "2026-11-14");
  w.days[1].code = 0; w.days[1].hi = 38; w.days[1].lo = 20; w.days[1].pop = 0; w.days[1].wind = 8;
  snprintf(w.days[2].d, sizeof w.days[2].d, "2026-11-15");
  w.days[2].code = 0; w.days[2].hi = 40; w.days[2].lo = -12; w.days[2].pop = 90; w.days[2].wind = 8;  // too far ahead
  return w;
}
static void seed_weather(int64_t fetched = NOW - 600) { TEST_ASSERT_TRUE(om::save_weather(weather(fetched))); }
static void seed_all() {
  seed_chats();
  seed_reminders();
  seed_events();
  seed_weather();
}

// ---------------------------------------------------------------- gathering
void test_empty_inbox() {
  open_screen();
  TEST_ASSERT_EQUAL(0, cp::count());
  TEST_ASSERT_EQUAL_STRING("0 notifications", status_text().c_str());
  check_golden("companion_empty");
}

void test_unified_inbox_rows_and_order() {
  seed_all();
  open_screen();
  TEST_ASSERT_EQUAL(9, cp::count());
  // chats first, newest thread first; only unread or unanswered ones
  TEST_ASSERT_TRUE(cp::kind_at(0) == cp::Kind::Chat);
  TEST_ASSERT_EQUAL_STRING("Refactor agent", cp::title_at(0));
  TEST_ASSERT_TRUE(cp::kind_at(1) == cp::Kind::Chat);
  TEST_ASSERT_EQUAL_STRING("Backup bot", cp::title_at(1));
  // reminders by effective time: the overdue one first; the done one and next week's are left out
  TEST_ASSERT_TRUE(cp::kind_at(2) == cp::Kind::Reminder);
  TEST_ASSERT_EQUAL_STRING("Call Anna", cp::title_at(2));
  TEST_ASSERT_EQUAL_STRING("Overdue \xC2\xB7 Today at 5:50 PM", cp::sub_at(2));
  TEST_ASSERT_EQUAL_STRING("Take the pills", cp::title_at(3));
  TEST_ASSERT_EQUAL_STRING("Today at 6:30 PM", cp::sub_at(3));
  // today's events that are not over: all-day first, then by start
  TEST_ASSERT_TRUE(cp::kind_at(4) == cp::Kind::Event);
  TEST_ASSERT_EQUAL_STRING("Public holiday", cp::title_at(4));
  TEST_ASSERT_EQUAL_STRING("All day", cp::sub_at(4));
  TEST_ASSERT_EQUAL_STRING("Late movie", cp::title_at(5));
  TEST_ASSERT_EQUAL_STRING("Happening now", cp::sub_at(5));
  TEST_ASSERT_EQUAL_STRING("Dinner with Sam", cp::title_at(6));
  TEST_ASSERT_EQUAL_STRING("Today at 7:30 PM", cp::sub_at(6));
  // weather alerts for today and tomorrow only
  TEST_ASSERT_TRUE(cp::kind_at(7) == cp::Kind::Weather);
  TEST_ASSERT_EQUAL_STRING("Rain today", cp::title_at(7));
  TEST_ASSERT_EQUAL_STRING("Rain, 80% chance", cp::sub_at(7));
  TEST_ASSERT_EQUAL_STRING("Extreme heat tomorrow", cp::title_at(8));
  TEST_ASSERT_EQUAL_STRING("High 38\xC2\xB0" "C", cp::sub_at(8));
  TEST_ASSERT_EQUAL_STRING("9 notifications", status_text().c_str());
}

void test_inbox_golden() {
  seed_all();
  open_screen();
  press(Key::Next);
  press(Key::Next);
  press(Key::Next);
  sh::companion_screen.draw();
  check_golden("companion_inbox");
}

void test_one_notification_wording() {
  seed_weather();
  open_screen();
  TEST_ASSERT_EQUAL(2, cp::count());
  hal::host::fs_set_root(nullptr);  // card gone: nothing to read
  sh::companion_screen.enter();
  TEST_ASSERT_EQUAL(0, cp::count());
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  TEST_ASSERT_TRUE(om::save_weather([] { om::Weather w = weather(NOW - 600); w.n = 1; w.days[0].pop = 10; w.days[0].code = 0; w.days[0].hi = 36; return w; }()));
  sh::companion_screen.enter();
  TEST_ASSERT_EQUAL(1, cp::count());
  TEST_ASSERT_EQUAL_STRING("1 notification", status_text().c_str());
  TEST_ASSERT_EQUAL_STRING("Extreme heat today", cp::title_at(0));
}

void test_weather_thresholds_units_and_staleness() {
  om::Weather w = weather(NOW - 600);
  w.n = 2;
  w.days[0].code = 61; w.days[0].pop = 49; w.days[0].hi = 34; w.days[0].lo = -9;   // just under every threshold
  w.days[1].code = 0;  w.days[1].pop = 70; w.days[1].hi = 20; w.days[1].lo = -10;  // pop 70 alone, and lo -10
  TEST_ASSERT_TRUE(om::save_weather(w));
  open_screen();
  TEST_ASSERT_EQUAL(2, cp::count());
  TEST_ASSERT_EQUAL_STRING("Rain tomorrow", cp::title_at(0));
  TEST_ASSERT_EQUAL_STRING("Clear sky, 70% chance", cp::sub_at(0));
  TEST_ASSERT_EQUAL_STRING("Extreme cold tomorrow", cp::title_at(1));
  TEST_ASSERT_EQUAL_STRING("Low 14\xC2\xB0" "F", [] { sys::settings::set_str("weather.units", "us"); sh::companion_screen.enter(); return cp::sub_at(1); }());
  // storms and snow have their own wording
  w.days[0].code = 96; w.days[0].pop = 60;
  w.days[1].code = 73; w.days[1].pop = 60;
  TEST_ASSERT_TRUE(om::save_weather(w));
  sh::companion_screen.enter();
  TEST_ASSERT_EQUAL_STRING("Thunderstorms today", cp::title_at(0));
  TEST_ASSERT_EQUAL_STRING("Snow tomorrow", cp::title_at(1));
  // a forecast older than 12 h is not trusted
  w.fetched = NOW - 13 * 3600;
  TEST_ASSERT_TRUE(om::save_weather(w));
  sh::companion_screen.enter();
  TEST_ASSERT_EQUAL(0, cp::count());
}

void test_no_clock_skips_time_based_rows() {
  seed_all();
  hal::host::clock_set_rtc_ok(false);
  open_screen();
  TEST_ASSERT_EQUAL(2, cp::count());  // only the chats
}

void test_unread_flag_and_leaving_a_thread_read() {
  seed_chats();
  open_screen();
  TEST_ASSERT_EQUAL(2, cp::count());
  press(Key::Ok);  // Refactor agent
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::messages_screen);
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Thread);
  TEST_ASSERT_TRUE(nt::find("a2")->read);
  sh::pop();  // back to the Companion: still listed, it is unanswered, but no longer new
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::companion_screen);
  TEST_ASSERT_EQUAL(2, cp::count());
  sh::messages_screen.draw();
}

// ---------------------------------------------------------------- opening sources
void test_ok_opens_the_source_app() {
  seed_all();
  const struct { int row; const ui::Screen* screen; } kCases[] = {
      {2, &sh::reminders_screen}, {4, &apps::calendar::calendar_screen}, {7, &sh::weather_screen}, {0, &sh::messages_screen}};
  for (const auto& c : kCases) {
    open_screen();
    while (cp::selected() != c.row) press(Key::Next);  // the selection is kept between visits
    TEST_ASSERT_EQUAL(c.row, cp::selected());
    press(Key::Ok);
    TEST_ASSERT_TRUE(sh::stack().top() == c.screen);
    sh::pop();
    TEST_ASSERT_TRUE(sh::stack().top() == &sh::companion_screen);
    sh::pop();
  }
}

void test_chat_row_opens_its_own_thread() {
  seed_chats();
  open_screen();
  press(Key::Next);  // Backup bot
  press(Key::Ok);
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Thread);
  TEST_ASSERT_TRUE(nt::find("b1")->read);
  TEST_ASSERT_FALSE(nt::find("a2")->read);
}

void test_selection_wraps_and_keys() {
  seed_chats();
  open_screen();
  press(Key::Prev);
  TEST_ASSERT_EQUAL(1, cp::selected());
  press(Key::Right);
  TEST_ASSERT_EQUAL(0, cp::selected());
  press(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

// ---------------------------------------------------------------- refresh and RAM
void test_refresh_syncs_pages_and_rebuilds() {
  join_wifi();
  fx_add(poll_url("all"), nline("m1", T612, "hello", "Agent one"));
  fx_flush();
  open_screen();
  TEST_ASSERT_EQUAL(0, cp::count());
  press(Key::Left);
  TEST_ASSERT_TRUE(cp::busy());
  press(Key::Back);  // ignored while busy
  TEST_ASSERT_TRUE(cp::busy());
  sh::companion_screen.draw();
  check_golden("companion_busy");
  sh::companion_screen.tick();
  TEST_ASSERT_FALSE(cp::busy());
  TEST_ASSERT_EQUAL_STRING("1 new message", cp::message());
  TEST_ASSERT_EQUAL(1, cp::count());
  TEST_ASSERT_EQUAL_STRING("Agent one", cp::title_at(0));
  TEST_ASSERT_EQUAL_INT64(NOW, ms::last_updated());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
}

void test_refresh_offline_says_so() {
  open_screen();
  press(Key::Left);
  settle();
  TEST_ASSERT_EQUAL_STRING("Not connected to Wi-Fi", cp::message());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
}

void test_table_lives_in_psram_and_is_freed_on_leave() {
  seed_all();
  const uint32_t before = hal::power::psram_free();
  open_screen();
  const uint32_t during = hal::power::psram_free();
  TEST_ASSERT_TRUE(during < before);
  TEST_ASSERT_EQUAL(9, cp::count());
  press(Key::Back);
  TEST_ASSERT_EQUAL(0, cp::count());           // the table is gone
  TEST_ASSERT_EQUAL_STRING("", cp::title_at(0));
  TEST_ASSERT_TRUE(hal::power::psram_free() > during);
  TEST_ASSERT_FALSE(sys::calstore::loaded());  // the Companion unloads the calendar index it loaded
}

void test_calendar_index_left_alone_when_already_loaded() {
  seed_events();
  TEST_ASSERT_TRUE(sys::calstore::load(timeutil::Tz()) == sys::calstore::State::Ok);
  open_screen();
  TEST_ASSERT_TRUE(sys::calstore::loaded());  // somebody else's index is not ours to free
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_empty_inbox);
  RUN_TEST(test_unified_inbox_rows_and_order);
  RUN_TEST(test_inbox_golden);
  RUN_TEST(test_one_notification_wording);
  RUN_TEST(test_weather_thresholds_units_and_staleness);
  RUN_TEST(test_no_clock_skips_time_based_rows);
  RUN_TEST(test_unread_flag_and_leaving_a_thread_read);
  RUN_TEST(test_ok_opens_the_source_app);
  RUN_TEST(test_chat_row_opens_its_own_thread);
  RUN_TEST(test_selection_wraps_and_keys);
  RUN_TEST(test_refresh_syncs_pages_and_rebuilds);
  RUN_TEST(test_refresh_offline_says_so);
  RUN_TEST(test_table_lives_in_psram_and_is_freed_on_leave);
  RUN_TEST(test_calendar_index_left_alone_when_already_loaded);
  return UNITY_END();
}
