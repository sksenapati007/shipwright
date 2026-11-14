// test_messages (Phase 8, task 8X): the Messages app, chat threads over Pages. Thread grouping, bubbles (received outlined,
// sent filled), "Today at 6:12 PM" headers, the "MESSAGES  updated N min ago" status line, typed replies over the relay
// (online, offline queue), quick replies for pages with choices, scrolling, refresh and open-thread from the Companion.
// Goldens: messages_threads.png, messages_thread.png, messages_thread_sent.png, messages_quick.png, messages_busy.png.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/messages.h"
#include "apps/settings.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "net/ntfy.h"
#include "sys/perf.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "ui/chrome.h"
#include "ui/widgets.h"

namespace sh = apps::shell;
namespace ms = apps::messages;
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
  ms::reset();  // frees nothing itself; nt::reset() drops the PSRAM block before the host HAL forgets it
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
  ms::reset();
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


static void press(Key k) { sh::messages_screen.key(k, false); }
static void settle() {  // draw the busy frame, then let the job run
  sh::messages_screen.draw();
  sh::messages_screen.tick();
}
static void open_screen() {
  sh::push(&sh::home_screen);
  sh::push(&sh::messages_screen);
  sh::messages_screen.draw();
}

// Keyboard driving (as in test_pages).
template <typename P>
static std::vector<Key> path_to(P pred) {
  ui::Keyboard probe;
  probe.open("x", "", 95, true);
  for (int row = 0; row < 8; row++) {
    ui::Keyboard r = probe;
    for (int col = 0; col < 16; col++) {
      if (pred(r)) {
        std::vector<Key> keys;
        for (int i = 0; i < row; i++) keys.push_back(Key::Next);
        for (int i = 0; i < col; i++) keys.push_back(Key::Right);
        return keys;
      }
      r.key(Key::Right);
    }
    probe.key(Key::Next);
  }
  TEST_FAIL_MESSAGE("key not found on the keyboard");
  return {};
}
static void type(const char* text) {
  for (const char* c = text; *c; c++) {
    const std::vector<Key> keys = path_to([&](ui::Keyboard& kb) {
      ui::Keyboard t = kb;
      t.key(Key::Ok);
      return strlen(t.text()) == 1 && t.text()[0] == *c;
    });
    for (Key key : keys) press(key);
    press(Key::Ok);
    for (size_t i = 0; i < keys.size(); i++) press(keys[i] == Key::Next ? Key::Prev : Key::Left);
  }
}
static void submit() {
  const std::vector<Key> keys = path_to([](ui::Keyboard& kb) {
    ui::Keyboard t = kb;
    return t.key(Key::Ok) == ui::Keyboard::Result::Submit;
  });
  for (Key key : keys) press(key);
  press(Key::Ok);
}
static void ingest(const std::string& nd) { nt::ingest(nd.data(), nd.size()); }

// Status line text, captured through the chrome recording hook.
static std::string g_status;
static void hook(const ui::chrome::rec::Event& e) {
  if (e.kind == ui::chrome::rec::Kind::Text && e.box.y >= 726 && e.box.y < 760) g_status = e.text;
}
static std::string status_text() {
  g_status.clear();
  ui::chrome::rec::set_hook(hook);
  sh::messages_screen.draw();
  ui::chrome::rec::set_hook(nullptr);
  return g_status;
}

static const char* kRefactor = "{\"v\":1,\"title\":\"Refactor agent\",\"body\":\"Done with the parser. Should I also rename the helper modules?\",\"choices\":[\"yes\",\"no\"],\"text\":true}";

// Two threads: "Refactor agent" (one answered page, then a new question with choices) and "Backup bot" (plain, unread).
static void seed() {
  ingest(nline("a1", T612 - 3600, "Starting the parser refactor, back soon.", "Refactor agent"));
  ingest(nline("b1", T612 - 1800, "Nightly backup finished, 12 GB.", "Backup bot"));
  ingest(nline("a2", T612, kRefactor));
  TEST_ASSERT_EQUAL(3, nt::count());
}

// ---------------------------------------------------------------- stamp
void test_stamp_formats() {
  timeutil::Tz tz;  // UTC
  char b[48];
  ms::format_stamp(NOW, T612, tz, false, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("Today at 6:12 PM", b);
  ms::format_stamp(NOW, T612, tz, true, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("Today at 18:12", b);
  ms::format_stamp(NOW, T612 - 86400, tz, false, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("Yesterday at 6:12 PM", b);
  ms::format_stamp(NOW, T612 - 3 * 86400, tz, false, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("Nov 10 at 6:12 PM", b);
  ms::format_stamp(NOW, T612 - 400 * 86400, tz, false, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("Oct 9 2025 at 6:12 PM", b);
  ms::format_stamp(NOW, T0 + 30 * 60, tz, false, b, sizeof b);  // 09:30
  TEST_ASSERT_EQUAL_STRING("Today at 9:30 AM", b);
  ms::format_stamp(NOW, T0 + 3 * 3600, tz, false, b, sizeof b);  // 12:00
  TEST_ASSERT_EQUAL_STRING("Today at 12:00 PM", b);
  ms::format_stamp(0, T612, tz, false, b, sizeof b);  // clock not set: no relative day
  TEST_ASSERT_EQUAL_STRING("Nov 13 at 6:12 PM", b);
  ms::format_stamp(NOW, 0, tz, false, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("", b);
}

void test_stamp_follows_the_timezone() {
  timeutil::Tz tz = timeutil::with_manual_offset(timeutil::Tz(), 360);  // UTC+6: 18:12 UTC is 00:12 the next day, and so is now
  char b[48];
  ms::format_stamp(NOW, T612, tz, false, b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("Today at 12:12 AM", b);
  ms::format_stamp(NOW, T612 - 7 * 3600, tz, false, b, sizeof b);  // 11:12 UTC is 17:12 local the day before
  TEST_ASSERT_EQUAL_STRING("Yesterday at 5:12 PM", b);
}

// ---------------------------------------------------------------- threads
void test_threads_group_by_title() {
  seed();
  open_screen();
  TEST_ASSERT_EQUAL(2, ms::thread_count());
  TEST_ASSERT_EQUAL_STRING("Refactor agent", ms::thread_title(0));  // the thread with the newest page first
  TEST_ASSERT_EQUAL_STRING("Backup bot", ms::thread_title(1));
  TEST_ASSERT_EQUAL(2, ms::thread_unread(0));
  TEST_ASSERT_EQUAL(1, ms::thread_unread(1));
}

void test_threads_golden() {
  seed();
  nt::reply("a1", -1, "ok go ahead");  // offline: queued
  open_screen();
  sh::messages_screen.draw();
  check_golden("messages_threads");
}

void test_threads_status_line_and_empty_states() {
  open_screen();
  TEST_ASSERT_EQUAL_STRING("MESSAGES  not updated yet", status_text().c_str());
  TEST_ASSERT_EQUAL(0, ms::thread_count());
  press(Key::Ok);  // nothing to open
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Threads);
}

// ---------------------------------------------------------------- the thread
void test_open_thread_marks_read_and_shows_bubbles() {
  seed();
  nt::reply("a1", 0);  // answered "OK", offline
  open_screen();
  press(Key::Ok);
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Thread);
  sh::messages_screen.draw();
  TEST_ASSERT_TRUE(nt::find("a1")->read);
  TEST_ASSERT_TRUE(nt::find("a2")->read);
  TEST_ASSERT_FALSE(nt::find("b1")->read);  // another thread
  TEST_ASSERT_EQUAL(0, ms::thread_unread(0));
  check_golden("messages_thread");
  press(Key::Back);
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Threads);
}

void test_long_thread_scrolls_and_clamps() {
  for (int i = 0; i < 6; i++) {
    char id[8];
    snprintf(id, sizeof id, "L%d", i);
    ingest(nline(id, T612 - 600 + i * 60, "A rather long update that wraps over a few lines on the little screen, number " + std::to_string(i), "Long run"));
  }
  open_screen();
  press(Key::Ok);
  sh::messages_screen.draw();
  const int bottom = ms::scroll();
  TEST_ASSERT_TRUE(bottom > 0);  // opens on the newest bubble
  press(Key::Prev);
  TEST_ASSERT_EQUAL(bottom - 150, ms::scroll());
  for (int i = 0; i < 20; i++) press(Key::Prev);
  TEST_ASSERT_EQUAL(0, ms::scroll());
  for (int i = 0; i < 40; i++) press(Key::Next);
  TEST_ASSERT_EQUAL(bottom, ms::scroll());
  sh::messages_screen.draw();  // draws without trouble at both ends
}

void test_refresh_and_status_line() {
  join_wifi();
  fx_add(poll_url("all"), nline("m1", T612, "hello", "Agent one"));
  fx_flush();
  open_screen();
  press(Key::Left);  // refresh
  TEST_ASSERT_TRUE(ms::busy());
  settle();
  TEST_ASSERT_EQUAL_INT64(NOW, ms::last_updated());
  TEST_ASSERT_EQUAL_STRING("1 new message", ms::message());
  TEST_ASSERT_EQUAL(1, ms::thread_count());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  press(Key::Prev);  // any key clears the note
  hal::clock::set(NOW + 5 * 60);
  TEST_ASSERT_EQUAL_STRING("MESSAGES  updated 5 min ago", status_text().c_str());
}

void test_refresh_errors_are_said() {
  open_screen();
  press(Key::Left);  // no Wi-Fi, no remembered network
  settle();
  TEST_ASSERT_EQUAL_STRING("Not connected to Wi-Fi", ms::message());
  TEST_ASSERT_EQUAL_INT64(0, ms::last_updated());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  hal::kv::del(nt::kSecretNs, nt::kSecretKey);
  press(Key::Left);
  settle();
  TEST_ASSERT_EQUAL_STRING(nt::message(nt::Err::NotConfigured), ms::message());
}

// ---------------------------------------------------------------- replies
void test_typed_reply_online() {
  ingest(nline("p1", T612, "Build finished. Anything else?", "CI helper"));
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  open_screen();
  press(Key::Ok);  // open the thread
  press(Key::Ok);  // reply: plain page, straight to the keyboard
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Reply);
  type("go42");
  submit();
  TEST_ASSERT_TRUE(ms::busy());
  settle();
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Thread);
  TEST_ASSERT_EQUAL_STRING("Sent", ms::message());
  TEST_ASSERT_EQUAL(1, (int)g_seen.size());
  TEST_ASSERT_EQUAL_STRING(reply_url().c_str(), g_seen[0].first.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"p1\",\"text\":\"go42\"}", g_seen[0].second.c_str());
  TEST_ASSERT_TRUE(nt::find("p1")->answered);
  TEST_ASSERT_FALSE(nt::find("p1")->pending);
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  sh::messages_screen.draw();
  check_golden("messages_thread_sent");
}

void test_reply_offline_is_queued_then_delivered_by_refresh() {
  ingest(nline("p1", T612, "Build finished. Anything else?", "CI helper"));
  open_screen();
  press(Key::Ok);
  press(Key::Ok);
  type("later");
  submit();
  settle();
  TEST_ASSERT_EQUAL_STRING("Saved. Will send when online", ms::message());
  TEST_ASSERT_TRUE(nt::find("p1")->pending);
  TEST_ASSERT_EQUAL(0, (int)g_seen.size());
  TEST_ASSERT_EQUAL(1, nt::pending_count());
  // later, online: refresh delivers the queue first
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_add(poll_url("p1"), "");
  fx_flush();
  press(Key::Left);
  settle();
  TEST_ASSERT_EQUAL(1, (int)g_seen.size());
  TEST_ASSERT_EQUAL(0, nt::pending_count());
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"p1\",\"text\":\"later\"}", g_seen[0].second.c_str());
}

void test_reply_when_already_answered_waits_for_the_agent() {
  ingest(nline("p1", T612, "Build finished.", "CI helper"));
  nt::reply("p1", -1, "thanks");
  open_screen();
  press(Key::Ok);
  press(Key::Ok);
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Thread);
  TEST_ASSERT_EQUAL_STRING("Waiting for the agent to write", ms::message());
  // a new page from the agent opens the next reply
  ingest(nline("p2", T612 + 30, "One more thing, what next?", "CI helper"));
  press(Key::Back);
  press(Key::Ok);
  press(Key::Ok);
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Reply);
}

void test_quick_reply_with_choices() {
  seed();
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  open_screen();
  press(Key::Ok);  // Refactor agent
  press(Key::Ok);  // newest page has choices: quick replies
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Quick);
  sh::messages_screen.draw();
  check_golden("messages_quick");
  press(Key::Next);  // "no"
  press(Key::Ok);
  TEST_ASSERT_TRUE(ms::busy());
  sh::messages_screen.draw();
  check_golden("messages_busy");
  sh::messages_screen.tick();
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Thread);
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"a2\",\"choice\":\"no\",\"i\":1}", g_seen[0].second.c_str());
  TEST_ASSERT_TRUE(nt::find("a2")->answered);
}

void test_quick_reply_typed_row() {
  seed();
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  open_screen();
  press(Key::Ok);
  press(Key::Ok);
  press(Key::Prev);  // wraps to "Type a reply..."
  press(Key::Ok);
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Reply);
  type("yes42");
  submit();
  settle();
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"a2\",\"text\":\"yes42\"}", g_seen[0].second.c_str());
  press(Key::Back);
}

void test_reply_keyboard_cancel_and_empty_refused() {
  ingest(nline("p1", T612, "Build finished. Anything else?", "CI helper"));
  open_screen();
  press(Key::Ok);
  press(Key::Ok);
  submit();
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Reply);
  TEST_ASSERT_FALSE(ms::busy());
  TEST_ASSERT_EQUAL_STRING("Type something first", ms::message());
  press(Key::Back);  // cancel
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Thread);
  TEST_ASSERT_FALSE(nt::find("p1")->answered);
}

// ---------------------------------------------------------------- Companion hook
void test_open_thread_from_the_companion() {
  seed();
  ms::open_thread("Backup bot");
  open_screen();
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Thread);
  TEST_ASSERT_TRUE(nt::find("b1")->read);
  press(Key::Back);
  TEST_ASSERT_EQUAL(1, ms::selected());
  // an unknown key opens the list
  press(Key::Back);
  ms::open_thread("Nobody");
  sh::push(&sh::messages_screen);
  TEST_ASSERT_TRUE(ms::phase() == ms::Phase::Threads);
}

void test_back_leaves_and_busy_swallows_keys() {
  seed();
  open_screen();
  press(Key::Left);
  TEST_ASSERT_TRUE(ms::busy());
  press(Key::Back);  // ignored while busy
  TEST_ASSERT_TRUE(ms::busy());
  settle();
  press(Key::Back);
  TEST_ASSERT_TRUE(sh::stack().top() == &sh::home_screen);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_stamp_formats);
  RUN_TEST(test_stamp_follows_the_timezone);
  RUN_TEST(test_threads_group_by_title);
  RUN_TEST(test_threads_golden);
  RUN_TEST(test_threads_status_line_and_empty_states);
  RUN_TEST(test_open_thread_marks_read_and_shows_bubbles);
  RUN_TEST(test_long_thread_scrolls_and_clamps);
  RUN_TEST(test_refresh_and_status_line);
  RUN_TEST(test_refresh_errors_are_said);
  RUN_TEST(test_typed_reply_online);
  RUN_TEST(test_reply_offline_is_queued_then_delivered_by_refresh);
  RUN_TEST(test_reply_when_already_answered_waits_for_the_agent);
  RUN_TEST(test_quick_reply_with_choices);
  RUN_TEST(test_quick_reply_typed_row);
  RUN_TEST(test_reply_keyboard_cancel_and_empty_refused);
  RUN_TEST(test_open_thread_from_the_companion);
  RUN_TEST(test_back_leaves_and_busy_swallows_keys);
  return UNITY_END();
}
