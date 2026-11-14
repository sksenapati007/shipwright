// test_pages (Phase 8, task 8C): Pages over ntfy. NDJSON parsing (JSON pages with up to 4 choices, plain text gives one
// "OK"), the poll URL with the since mark, the inbox store (200 pages, persistence, PSRAM block), answering with a
// choice or free text (POST body, offline queue, delivery later), the Pages screens and the 15-minute auto-check.
// Goldens: pages_inbox.png, pages_detail.png, pages_detail_answered.png, pages_unset.png, pages_busy.png.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/pages.h"
#include "apps/reader.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/host/hooks.h"
#include "net/ntfy.h"
#include "sys/perf.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "ui/widgets.h"

namespace sh = apps::shell;
namespace pg = apps::pages;
namespace nt = net::ntfy;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const int64_t T0 = 1794560400;  // 2026-11-13 09:00 UTC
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

static const char* kDeploy =
    "{\"v\":1,\"title\":\"Deploy to prod?\",\"body\":\"Build 412 is green.\\nShip it now?\",\"choices\":[\"yes\",\"no\",\"later\"],\"text\":true}";

static std::vector<std::pair<std::string, std::string>> g_seen;  // reply POSTs: url, body
static void observer(const char* url, const char* body) { g_seen.push_back({url, body}); }

static void set_secret(const char* json) { TEST_ASSERT_TRUE(hal::kv::set(nt::kSecretNs, nt::kSecretKey, json)); }
static void configure() {
  char j[160];
  snprintf(j, sizeof j, "{\"base\":\"%s\",\"topic\":\"%s\"}", kBase, kTopic);
  set_secret(j);
}

void setUp() {
  pg::reset();  // frees the PSRAM block before the host HAL forgets it
  hal::host::reset_all();
  sys::radio::reset();
  sys::settings::reset();
  sys::perf::reset();
  sh::reset();
  g_fx.clear();
  g_seen.clear();
  nt::set_reply_observer(observer);
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/pages_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  hal::host::clock_set_rtc_ok(true);
  hal::clock::set(T0);
  configure();
}
void tearDown() {
  pg::reset();
  nt::set_reply_observer(nullptr);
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


static void press(Key k) { sh::pages_screen.key(k, false); }
static void hold_ok() { sh::pages_screen.key(Key::Ok, true); }
static void settle() {  // draw the busy frame, then let the job run
  sh::pages_screen.draw();
  sh::pages_screen.tick();
}
static void open_screen() {
  sh::push(&sh::home_screen);
  sh::push(&sh::pages_screen);
}

// Keyboard driving (as in test_timer_reminders): the key sequence that reaches a character on a fresh keyboard.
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
static std::vector<Key> submit_keys() {
  return path_to([](ui::Keyboard& kb) {
    ui::Keyboard t = kb;
    return t.key(Key::Ok) == ui::Keyboard::Result::Submit;
  });
}
static void submit() {
  for (Key key : submit_keys()) press(key);
  press(Key::Ok);
}
static void submit_empty_refused() {
  submit();
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Reply);
  TEST_ASSERT_FALSE(pg::busy());
  TEST_ASSERT_EQUAL_STRING("Type something first", pg::message());
}
static void ingest(const std::string& nd) { nt::ingest(nd.data(), nd.size()); }

// Three pages: an old plain one, a CI page (plain, unread), and the deploy JSON page (newest, unread).
static void seed() {
  ingest(nline("pAAA", T0 - 7200, "Backup finished, 12 GB", "Nightly backup"));
  ingest(nline("pBBB", T0 - 600, "Tests are red on main. Revert?", "CI"));
  ingest(nline("pCCC", T0 - 60, kDeploy));
  TEST_ASSERT_EQUAL(3, nt::count());
}

// ---------------------------------------------------------------- parsing
void test_parse_json_page() {
  nt::Page p;
  const std::string l = nline("abc123", T0, "{\"v\":1,\"title\":\"Deploy?\",\"body\":\"Ship v2\\nnow\",\"choices\":[\"yes\",\"no\",\"later\",\"never\",\"extra\"],\"text\":true}");
  TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size() - 1, p));
  TEST_ASSERT_EQUAL_STRING("abc123", p.id);
  TEST_ASSERT_EQUAL_INT64(T0, p.time);
  TEST_ASSERT_EQUAL_STRING("Deploy?", p.title);
  TEST_ASSERT_EQUAL_STRING("Ship v2\nnow", p.body);
  TEST_ASSERT_EQUAL(4, p.n_choices);  // the fifth is dropped
  TEST_ASSERT_EQUAL_STRING("yes", p.choice[0]);
  TEST_ASSERT_EQUAL_STRING("never", p.choice[3]);
  TEST_ASSERT_TRUE(p.free_text);
  TEST_ASSERT_FALSE(p.answered);
  TEST_ASSERT_FALSE(p.read);
}

void test_parse_plain_text_gives_ok() {
  nt::Page p;
  std::string l = nline("id1", T0, "Build finished", "CI");
  TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size() - 1, p));
  TEST_ASSERT_EQUAL_STRING("CI", p.title);
  TEST_ASSERT_EQUAL_STRING("Build finished", p.body);
  TEST_ASSERT_EQUAL(1, p.n_choices);
  TEST_ASSERT_EQUAL_STRING("OK", p.choice[0]);
  TEST_ASSERT_FALSE(p.free_text);
  l = nline("id2", T0, "no title here");
  TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size() - 1, p));
  TEST_ASSERT_EQUAL_STRING("Page", p.title);
  // JSON that is not a v1 page is just text
  l = nline("id3", T0, "{\"hello\":1}");
  TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size() - 1, p));
  TEST_ASSERT_EQUAL_STRING("{\"hello\":1}", p.body);
  TEST_ASSERT_EQUAL(1, p.n_choices);
  // a v1 page whose choices are empty or missing still gets OK; the ntfy title fills in
  l = nline("id4", T0, "{\"v\":1,\"body\":\"x\",\"choices\":[\"\",\"  \"]}", "From ntfy");
  TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size() - 1, p));
  TEST_ASSERT_EQUAL_STRING("From ntfy", p.title);
  TEST_ASSERT_EQUAL(1, p.n_choices);
  TEST_ASSERT_EQUAL_STRING("OK", p.choice[0]);
}

void test_parse_rejects_non_messages_and_bad_ids() {
  nt::Page p;
  const char* open = "{\"id\":\"x1\",\"time\":1,\"event\":\"open\",\"topic\":\"t\"}";
  const char* keep = "{\"id\":\"x2\",\"time\":1,\"event\":\"keepalive\",\"topic\":\"t\"}";
  TEST_ASSERT_FALSE(nt::parse_line(open, strlen(open), p));
  TEST_ASSERT_FALSE(nt::parse_line(keep, strlen(keep), p));
  TEST_ASSERT_FALSE(nt::parse_line("not json", 8, p));
  TEST_ASSERT_FALSE(nt::parse_line("", 0, p));
  const char* noevent = "{\"id\":\"x3\",\"message\":\"hi\"}";
  TEST_ASSERT_FALSE(nt::parse_line(noevent, strlen(noevent), p));
  // ids end up in URLs and the file: only [A-Za-z0-9_-], under 24 characters
  const char* bad[] = {"a b", "a/b", "a?since=all", "", "0123456789012345678901234"};
  for (const char* id : bad) {
    const std::string l = nline(id, 1, "x");
    TEST_ASSERT_FALSE_MESSAGE(nt::parse_line(l.data(), l.size() - 1, p), id);
  }
}

void test_parse_nested_keys_and_unicode() {
  nt::Page p;
  // a "title" inside a nested object must not be taken for the top-level one
  const std::string m = "{\"v\":1,\"extra\":{\"title\":\"nope\",\"choices\":[\"bad\"]},\"title\":\"real\",\"body\":\"caf\\u00e9 \\ud83d\\ude00 \\\"q\\\"\"}";
  std::string l = "{\"id\":\"u1\",\"time\":5,\"event\":\"message\",\"message\":" + jesc(m) + "}";
  TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size(), p));
  TEST_ASSERT_EQUAL_STRING("real", p.title);
  TEST_ASSERT_EQUAL_STRING("caf\xC3\xA9 \xF0\x9F\x98\x80 \"q\"", p.body);
  TEST_ASSERT_EQUAL(1, p.n_choices);
  // ntfy itself escapes: é in the message string
  l = "{\"id\":\"u2\",\"time\":5,\"event\":\"message\",\"message\":\"caf\\u00e9\"}";
  TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size(), p));
  TEST_ASSERT_EQUAL_STRING("caf\xC3\xA9", p.body);
}

void test_long_text_is_cut_on_a_character() {
  nt::Page p;
  std::string big;
  for (int i = 0; i < 400; i++) big += "\xC3\xA9";  // 800 bytes
  const std::string l = nline("big", T0, big, big);
  TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size() - 1, p));
  TEST_ASSERT_TRUE(strlen(p.body) < nt::kBodyCap);
  TEST_ASSERT_TRUE(strlen(p.title) < nt::kTitleCap);
  TEST_ASSERT_EQUAL(0, strlen(p.body) % 2);  // no half characters
  TEST_ASSERT_EQUAL(0, strlen(p.title) % 2);
}

// ---------------------------------------------------------------- config
void test_config() {
  nt::Config c;
  TEST_ASSERT_TRUE(nt::config(c));
  TEST_ASSERT_EQUAL_STRING(kBase, c.base);
  TEST_ASSERT_EQUAL_STRING(kTopic, c.topic);
  set_secret("{\"topic\":\"onlytopic\"}");  // base defaults to ntfy.sh
  TEST_ASSERT_TRUE(nt::config(c));
  TEST_ASSERT_EQUAL_STRING("https://ntfy.sh", c.base);
  set_secret("{\"base\":\"https://ntfy.example.org/\",\"topic\":\"t1\"}");  // trailing slash dropped
  TEST_ASSERT_TRUE(nt::config(c));
  TEST_ASSERT_EQUAL_STRING("https://ntfy.example.org", c.base);
  set_secret("{\"base\":\"http://192.168.1.5:8080\",\"topic\":\"t1\"}");
  TEST_ASSERT_TRUE(nt::config(c));
  set_secret("{\"base\":\"ftp://x\",\"topic\":\"t1\"}");
  TEST_ASSERT_FALSE(nt::config(c));
  set_secret("{\"base\":\"https://ntfy.sh\",\"topic\":\"a/b\"}");
  TEST_ASSERT_FALSE(nt::config(c));
  set_secret("{\"topic\":\"\"}");
  TEST_ASSERT_FALSE(nt::config(c));
  set_secret("garbage");
  TEST_ASSERT_FALSE(nt::config(c));
  TEST_ASSERT_TRUE(hal::kv::del(nt::kSecretNs, nt::kSecretKey));
  TEST_ASSERT_FALSE(nt::configured());
  TEST_ASSERT_TRUE(nt::topic_ok("Abc_-9"));
  TEST_ASSERT_FALSE(nt::topic_ok("has space"));
  TEST_ASSERT_FALSE(nt::topic_ok(""));
  TEST_ASSERT_FALSE(nt::topic_ok("0123456789012345678901234567890123456789012345678901234567890123x"));
}

// ---------------------------------------------------------------- poll and store
void test_poll_ndjson_since_and_order() {
  join_wifi();
  const std::string nd = std::string("{\"id\":\"o1\",\"time\":1,\"event\":\"open\",\"topic\":\"t\"}\n") +
                         nline("m001", T0 - 300, "first", "A") + nline("m002", T0 - 100, kDeploy);
  fx_add(poll_url("all"), nd);
  fx_flush();
  int added = -1, st = 0;
  TEST_ASSERT_TRUE(nt::poll(&added, &st) == nt::Err::Ok);
  TEST_ASSERT_EQUAL(2, added);
  TEST_ASSERT_EQUAL(200, st);
  TEST_ASSERT_EQUAL(2, nt::count());
  TEST_ASSERT_EQUAL_STRING("m002", nt::at(0)->id);  // newest first
  TEST_ASSERT_EQUAL_STRING("m001", nt::at(1)->id);
  TEST_ASSERT_EQUAL_STRING("m002", nt::since());
  TEST_ASSERT_EQUAL(2, nt::unread());
  TEST_ASSERT_EQUAL(1, (int)hal::host::net_calls().size());
  TEST_ASSERT_EQUAL_STRING("GET", hal::host::net_calls()[0].method.c_str());
  TEST_ASSERT_EQUAL_STRING(poll_url("all").c_str(), hal::host::net_calls()[0].url.c_str());

  // the next poll asks since the last id, and a repeat of a known message adds nothing
  fx_add(poll_url("m002"), nline("m002", T0 - 100, kDeploy) + nline("m003", T0, "third"));
  fx_flush();
  TEST_ASSERT_TRUE(nt::poll(&added) == nt::Err::Ok);
  TEST_ASSERT_EQUAL(1, added);
  TEST_ASSERT_EQUAL(3, nt::count());
  TEST_ASSERT_EQUAL_STRING("m003", nt::since());
  TEST_ASSERT_EQUAL_STRING(poll_url("m002").c_str(), hal::host::net_calls().back().url.c_str());
  // an empty answer is fine
  fx_add(poll_url("m003"), "");
  fx_flush();
  TEST_ASSERT_TRUE(nt::poll(&added) == nt::Err::Ok);
  TEST_ASSERT_EQUAL(0, added);
}

void test_poll_errors() {
  int added = 5;
  TEST_ASSERT_TRUE(nt::poll(&added) == nt::Err::Offline);  // no fixture: the host says offline
  TEST_ASSERT_EQUAL(0, added);
  fx_add(poll_url("all"), "boom", 500);
  fx_flush();
  TEST_ASSERT_TRUE(nt::poll(&added) == nt::Err::Http);
  TEST_ASSERT_TRUE(hal::kv::del(nt::kSecretNs, nt::kSecretKey));
  TEST_ASSERT_TRUE(nt::poll(&added) == nt::Err::NotConfigured);
  TEST_ASSERT_TRUE(nt::sync(&added) == nt::Err::NotConfigured);
  hal::host::fs_set_root(nullptr);  // no card
  configure();
  TEST_ASSERT_TRUE(nt::poll(&added) == nt::Err::Io);
}

void test_ingest_ignores_partial_last_line() {
  const std::string a = nline("m001", T0, "one");
  const std::string b = nline("m002", T0, "two");
  const std::string cut = a + b.substr(0, b.size() - 10);  // the second line is cut
  TEST_ASSERT_EQUAL(1, nt::ingest(cut.data(), cut.size()));
  TEST_ASSERT_EQUAL_STRING("m001", nt::since());
  TEST_ASSERT_EQUAL(1, nt::count());
}

void test_poll_parses_under_a_boost() {
  join_wifi();
  fx_add(poll_url("all"), nline("m001", T0, "one"));
  fx_flush();
  const uint32_t before = sys::perf::boosts_started();
  TEST_ASSERT_TRUE(nt::poll() == nt::Err::Ok);
  TEST_ASSERT_TRUE(sys::perf::boosts_started() > before);
  TEST_ASSERT_EQUAL(0, sys::perf::depth());
}

void test_inbox_trimmed_to_200() {
  std::string nd;
  for (int i = 0; i < 205; i++) {
    char id[16];
    snprintf(id, sizeof id, "m%03d", i);
    nd += nline(id, T0 + i, std::string("page ") + id);
  }
  TEST_ASSERT_EQUAL(205, nt::ingest(nd.data(), nd.size()));
  TEST_ASSERT_EQUAL(200, nt::count());
  TEST_ASSERT_EQUAL_STRING("m204", nt::at(0)->id);
  TEST_ASSERT_EQUAL_STRING("m005", nt::at(199)->id);
  TEST_ASSERT_NULL(nt::find("m004"));
  TEST_ASSERT_NULL(nt::at(200));
  TEST_ASSERT_EQUAL_STRING("m204", nt::since());
  // survives a reload
  nt::reset();
  TEST_ASSERT_EQUAL(200, nt::count());
  TEST_ASSERT_EQUAL_STRING("m204", nt::at(0)->id);
}

void test_trim_keeps_pages_with_unsent_answers() {
  join_wifi();  // not joined below: answers queue
  hal::net::wifi_off();
  std::string nd;
  for (int i = 0; i < 200; i++) {
    char id[16];
    snprintf(id, sizeof id, "m%03d", i);
    nd += nline(id, T0 + i, "x");
  }
  nt::ingest(nd.data(), nd.size());
  TEST_ASSERT_TRUE(nt::reply("m000", 0) == nt::Err::Offline);  // oldest page, answer waiting
  const std::string more = nline("m200", T0 + 200, "new");
  nt::ingest(more.data(), more.size());
  TEST_ASSERT_EQUAL(200, nt::count());
  TEST_ASSERT_NOT_NULL(nt::find("m000"));  // kept
  TEST_ASSERT_NULL(nt::find("m001"));      // the oldest without a queued answer went instead
}

void test_store_round_trip_and_flags() {
  seed();
  TEST_ASSERT_TRUE(nt::mark_read("pAAA"));
  hal::net::wifi_off();
  TEST_ASSERT_TRUE(nt::reply("pCCC", 1) == nt::Err::Offline);
  nt::reset();
  TEST_ASSERT_EQUAL(3, nt::count());
  TEST_ASSERT_EQUAL_STRING("pCCC", nt::at(0)->id);
  const nt::Page* d = nt::find("pCCC");
  TEST_ASSERT_EQUAL_STRING("Deploy to prod?", d->title);
  TEST_ASSERT_EQUAL_STRING("Build 412 is green.\nShip it now?", d->body);
  TEST_ASSERT_EQUAL(3, d->n_choices);
  TEST_ASSERT_TRUE(d->free_text);
  TEST_ASSERT_TRUE(d->answered);
  TEST_ASSERT_TRUE(d->pending);
  TEST_ASSERT_EQUAL(1, d->ans_i);
  TEST_ASSERT_EQUAL_STRING("no", d->answer);
  TEST_ASSERT_TRUE(d->read);
  TEST_ASSERT_TRUE(nt::find("pAAA")->read);
  TEST_ASSERT_FALSE(nt::find("pBBB")->read);
  TEST_ASSERT_EQUAL(1, nt::unread());
  TEST_ASSERT_EQUAL(1, nt::pending_count());
  TEST_ASSERT_EQUAL_STRING("pCCC", nt::since());
  // remove and clear
  TEST_ASSERT_TRUE(nt::remove("pBBB"));
  TEST_ASSERT_FALSE(nt::remove("pBBB"));
  TEST_ASSERT_EQUAL(2, nt::count());
  TEST_ASSERT_TRUE(nt::clear());
  TEST_ASSERT_EQUAL(0, nt::count());
  nt::reset();
  TEST_ASSERT_EQUAL(0, nt::count());
  TEST_ASSERT_EQUAL_STRING("pCCC", nt::since());  // old pages do not come back
}

void test_inbox_file_format_and_corruption() {
  seed();
  std::string raw;
  TEST_ASSERT_TRUE(get("/data/pages/inbox.jsonl", raw));
  const char* head = "{\"v\":1,\"since\":\"pCCC\"}\n{\"id\":\"pAAA\"";
  TEST_ASSERT_EQUAL(0, strncmp(raw.c_str(), head, strlen(head)));
  nt::reset();
  put("/data/pages/inbox.jsonl", "{\"v\":1,\"since\":\"zz9\"}\ngarbage\n{\"id\":\"ok1\",\"t\":5,\"ti\":\"T\",\"b\":\"B\",\"c\":[\"yes\"],\"f\":1,\"r\":0,\"a\":0,\"p\":1,\"ai\":-1,\"at\":\"\"}\n{\"id\":\"bad id\"}\n");
  TEST_ASSERT_EQUAL(1, nt::count());  // garbage and the bad id are skipped
  TEST_ASSERT_EQUAL_STRING("zz9", nt::since());
  TEST_ASSERT_TRUE(nt::find("ok1")->free_text);
  TEST_ASSERT_FALSE(nt::find("ok1")->pending);  // pending without answered is nonsense
}

void test_page_table_lives_in_psram() {
  const uint32_t before = hal::power::psram_free();
  TEST_ASSERT_TRUE(nt::load());
  TEST_ASSERT_TRUE(hal::power::psram_free() < before);
  TEST_ASSERT_TRUE(before - hal::power::psram_free() >= sizeof(nt::Page) * nt::kMaxPages);
  nt::reset();
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
  // no PSRAM: load fails cleanly
  hal::host::power_set_psram_total(1024);
  TEST_ASSERT_FALSE(nt::load());
  TEST_ASSERT_EQUAL(0, nt::count());
}

// ---------------------------------------------------------------- answering
void test_reply_choice_posts_json() {
  seed();
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  TEST_ASSERT_TRUE(nt::reply("pCCC", 0) == nt::Err::Ok);
  TEST_ASSERT_EQUAL(1, (int)g_seen.size());
  TEST_ASSERT_EQUAL_STRING(reply_url().c_str(), g_seen[0].first.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"pCCC\",\"choice\":\"yes\",\"i\":0}", g_seen[0].second.c_str());
  TEST_ASSERT_EQUAL_STRING("POST", hal::host::net_calls().back().method.c_str());
  TEST_ASSERT_EQUAL_STRING(reply_url().c_str(), hal::host::net_calls().back().url.c_str());
  const nt::Page* p = nt::find("pCCC");
  TEST_ASSERT_TRUE(p->answered);
  TEST_ASSERT_FALSE(p->pending);
  TEST_ASSERT_TRUE(p->read);
  TEST_ASSERT_EQUAL(0, p->ans_i);
  TEST_ASSERT_EQUAL_STRING("yes", p->answer);
  TEST_ASSERT_EQUAL(0, nt::pending_count());
  // answered once only
  TEST_ASSERT_TRUE(nt::reply("pCCC", 1) == nt::Err::Already);
  TEST_ASSERT_EQUAL(1, (int)g_seen.size());
  // the file agrees
  nt::reset();
  TEST_ASSERT_TRUE(nt::find("pCCC")->answered);
  TEST_ASSERT_FALSE(nt::find("pCCC")->pending);
}

void test_plain_page_answer_is_ok() {
  seed();
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  TEST_ASSERT_TRUE(nt::reply("pAAA", 0) == nt::Err::Ok);
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"pAAA\",\"choice\":\"OK\",\"i\":0}", g_seen[0].second.c_str());
}

void test_reply_offline_is_queued_then_sent() {
  seed();
  TEST_ASSERT_FALSE(hal::net::joined());
  TEST_ASSERT_TRUE(nt::reply("pCCC", 2) == nt::Err::Offline);
  TEST_ASSERT_EQUAL(0, (int)g_seen.size());  // nothing went out
  TEST_ASSERT_TRUE(nt::find("pCCC")->answered);
  TEST_ASSERT_TRUE(nt::find("pCCC")->pending);
  TEST_ASSERT_EQUAL(1, nt::pending_count());
  // a free-text answer for another page queues as well
  TEST_ASSERT_TRUE(nt::reply("pBBB", -1, "yes, revert it") == nt::Err::Offline);
  TEST_ASSERT_EQUAL(2, nt::pending_count());
  // the queue survives a restart
  nt::reset();
  TEST_ASSERT_EQUAL(2, nt::pending_count());
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  int sent = 0;
  TEST_ASSERT_TRUE(nt::send_pending(&sent) == nt::Err::Ok);
  TEST_ASSERT_EQUAL(2, sent);
  TEST_ASSERT_EQUAL(2, (int)g_seen.size());
  TEST_ASSERT_EQUAL(0, nt::pending_count());
  nt::reset();
  TEST_ASSERT_EQUAL(0, nt::pending_count());
  TEST_ASSERT_TRUE(nt::find("pCCC")->answered);
  // nothing left to send
  TEST_ASSERT_TRUE(nt::send_pending(&sent) == nt::Err::Ok);
  TEST_ASSERT_EQUAL(0, sent);
  TEST_ASSERT_EQUAL(2, (int)g_seen.size());
}

void test_reply_server_error_keeps_the_queue() {
  seed();
  join_wifi();
  fx_add(reply_url(), "no", 500);
  fx_flush();
  TEST_ASSERT_TRUE(nt::reply("pCCC", 0) == nt::Err::Http);
  TEST_ASSERT_TRUE(nt::find("pCCC")->answered);
  TEST_ASSERT_TRUE(nt::find("pCCC")->pending);
  int sent = 9;
  TEST_ASSERT_TRUE(nt::send_pending(&sent) == nt::Err::Http);
  TEST_ASSERT_EQUAL(0, sent);
  fx_add(reply_url(), "{}");
  fx_flush();
  TEST_ASSERT_TRUE(nt::send_pending(&sent) == nt::Err::Ok);
  TEST_ASSERT_EQUAL(1, sent);
}

void test_free_text_reply() {
  seed();
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  TEST_ASSERT_TRUE(nt::reply("pCCC", -1, "ship it \"now\"\\ok") == nt::Err::Ok);
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"pCCC\",\"text\":\"ship it \\\"now\\\"\\\\ok\"}", g_seen[0].second.c_str());
  const nt::Page* p = nt::find("pCCC");
  TEST_ASSERT_EQUAL(-1, p->ans_i);
  TEST_ASSERT_EQUAL_STRING("ship it \"now\"\\ok", p->answer);
  nt::reset();  // escapes survive the file
  TEST_ASSERT_EQUAL_STRING("ship it \"now\"\\ok", nt::find("pCCC")->answer);
}

void test_reply_validation() {
  seed();
  join_wifi();
  TEST_ASSERT_TRUE(nt::reply("nope", 0) == nt::Err::NotFound);
  TEST_ASSERT_TRUE(nt::reply("pCCC", 3) == nt::Err::Bad);   // only 3 choices (0..2)
  TEST_ASSERT_TRUE(nt::reply("pAAA", 1) == nt::Err::Bad);   // OK only
  TEST_ASSERT_TRUE(nt::reply("pCCC", -1, "") == nt::Err::Bad);
  TEST_ASSERT_TRUE(nt::reply("pCCC", -1, nullptr) == nt::Err::Bad);
  std::string big(nt::kAnswerCap, 'a');
  TEST_ASSERT_TRUE(nt::reply("pCCC", -1, big.c_str()) == nt::Err::Bad);
  TEST_ASSERT_FALSE(nt::find("pCCC")->answered);  // none of the refusals changed the page
  TEST_ASSERT_EQUAL(0, (int)g_seen.size());
  std::string ok(nt::kAnswerCap - 1, 'a');
  fx_add(reply_url(), "{}");
  fx_flush();
  TEST_ASSERT_TRUE(nt::reply("pCCC", -1, ok.c_str()) == nt::Err::Ok);
}

void test_reply_body_encoding() {
  char b[256];
  nt::reply_body("id9", 2, "Not now", b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"id9\",\"choice\":\"Not now\",\"i\":2}", b);
  nt::reply_body("id9", -1, "tab\there", b, sizeof b);
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"id9\",\"text\":\"tab\\there\"}", b);
}

void test_sync_delivers_then_polls() {
  seed();
  TEST_ASSERT_TRUE(nt::reply("pCCC", 0) == nt::Err::Offline);
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_add(poll_url("pCCC"), nline("pDDD", T0, "after"));
  fx_flush();
  int added = 0, sent = 0;
  TEST_ASSERT_TRUE(nt::sync(&added, &sent) == nt::Err::Ok);
  TEST_ASSERT_EQUAL(1, sent);
  TEST_ASSERT_EQUAL(1, added);
  TEST_ASSERT_EQUAL_STRING("POST", hal::host::net_calls()[0].method.c_str());  // answers first
  TEST_ASSERT_EQUAL_STRING("GET", hal::host::net_calls()[1].method.c_str());
}

// ---------------------------------------------------------------- screens
void test_inbox_golden() {
  seed();
  hal::net::wifi_off();
  TEST_ASSERT_TRUE(nt::reply("pAAA", 0) == nt::Err::Offline);  // answered, queued
  open_screen();
  press(Key::Next);
  press(Key::Next);  // newest page
  TEST_ASSERT_EQUAL(2, pg::selected());
  sh::pages_screen.draw();
  check_golden("pages_inbox");
}

void test_detail_golden_and_read_mark() {
  seed();
  open_screen();
  press(Key::Next);
  press(Key::Next);
  TEST_ASSERT_FALSE(nt::find("pCCC")->read);
  press(Key::Ok);
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Detail);
  TEST_ASSERT_TRUE(nt::find("pCCC")->read);
  sh::pages_screen.draw();
  check_golden("pages_detail");
  // Down past the three choices lands on the typed reply, then wraps
  press(Key::Next);
  press(Key::Next);
  press(Key::Next);
  TEST_ASSERT_EQUAL(3, pg::detail_choice());
  press(Key::Next);
  TEST_ASSERT_EQUAL(0, pg::detail_choice());
  press(Key::Back);
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::List);
}

void test_answer_from_the_screen_online() {
  seed();
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  open_screen();
  press(Key::Next);
  press(Key::Next);
  press(Key::Ok);       // detail of pCCC
  press(Key::Next);     // "no"
  press(Key::Ok);
  TEST_ASSERT_TRUE(pg::busy());
  sh::pages_screen.draw();
  check_golden("pages_busy");
  sh::pages_screen.tick();
  TEST_ASSERT_FALSE(pg::busy());
  TEST_ASSERT_EQUAL_STRING("Answer sent", pg::message());
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Detail);
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"pCCC\",\"choice\":\"no\",\"i\":1}", g_seen.back().second.c_str());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());  // the radio is released
  sh::pages_screen.draw();
  check_golden("pages_detail_answered");
  // answered pages offer no choices
  press(Key::Ok);
  TEST_ASSERT_EQUAL(1, (int)g_seen.size());
}

void test_answer_from_the_screen_offline() {
  seed();
  open_screen();
  press(Key::Next);
  press(Key::Next);
  press(Key::Ok);
  press(Key::Ok);  // "yes" with no Wi-Fi and no remembered network
  settle();
  TEST_ASSERT_EQUAL_STRING("Saved. Will send when online", pg::message());
  TEST_ASSERT_TRUE(nt::find("pCCC")->answered);
  TEST_ASSERT_TRUE(nt::find("pCCC")->pending);
  TEST_ASSERT_EQUAL(0, (int)g_seen.size());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
}

void test_free_text_from_the_screen() {
  seed();
  join_wifi();
  fx_add(reply_url(), "{}");
  fx_flush();
  open_screen();
  press(Key::Next);
  press(Key::Next);
  press(Key::Ok);
  press(Key::Prev);  // wraps to the typed reply row
  TEST_ASSERT_EQUAL(3, pg::detail_choice());
  press(Key::Ok);
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Reply);
  submit_empty_refused();
  press(Key::Back);  // cancel back to the page, then open the reply again (a fresh keyboard)
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Detail);
  press(Key::Ok);
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Reply);
  type("go42");
  submit();
  TEST_ASSERT_TRUE(pg::busy());
  settle();
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Detail);
  TEST_ASSERT_EQUAL_STRING("{\"v\":1,\"re\":\"pCCC\",\"text\":\"go42\"}", g_seen.back().second.c_str());
  TEST_ASSERT_EQUAL(-1, nt::find("pCCC")->ans_i);
}

void test_plain_page_has_no_typed_reply() {
  seed();
  open_screen();
  press(Key::Next);
  press(Key::Next);
  press(Key::Next);  // pBBB (plain)
  press(Key::Ok);
  press(Key::Next);  // only the OK row: wraps to itself
  TEST_ASSERT_EQUAL(0, pg::detail_choice());
  press(Key::Ok);
  TEST_ASSERT_TRUE(pg::busy());  // a choice, not the keyboard
}

void test_check_now_and_auto_toggle() {
  join_wifi();
  fx_add(poll_url("all"), nline("m001", T0 - 30, "hello", "A") + nline("m002", T0 - 20, "again", "B"));
  fx_flush();
  open_screen();
  TEST_ASSERT_EQUAL(0, pg::selected());
  press(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL_STRING("2 new pages", pg::message());
  TEST_ASSERT_EQUAL(2, nt::count());
  TEST_ASSERT_EQUAL(2, pg::selected());  // the newest page
  press(Key::Prev);
  press(Key::Prev);
  press(Key::Next);  // Auto-check row
  TEST_ASSERT_EQUAL(1, pg::selected());
  TEST_ASSERT_FALSE(sys::settings::get_bool("pages.auto"));
  press(Key::Ok);
  TEST_ASSERT_TRUE(sys::settings::get_bool("pages.auto"));
  press(Key::Ok);
  TEST_ASSERT_FALSE(sys::settings::get_bool("pages.auto"));
  // a second check with nothing new
  fx_add(poll_url("m002"), "");
  fx_flush();
  press(Key::Prev);
  press(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL_STRING("No new pages", pg::message());
}

void test_check_errors_are_said() {
  open_screen();
  press(Key::Ok);  // Wi-Fi is off and nothing is remembered
  settle();
  TEST_ASSERT_EQUAL_STRING("Not connected to Wi-Fi", pg::message());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  TEST_ASSERT_TRUE(hal::kv::del(nt::kSecretNs, nt::kSecretKey));
  press(Key::Ok);
  settle();
  TEST_ASSERT_EQUAL_STRING("Pages are not set up. Use Harbor.", pg::message());
  sh::pages_screen.draw();
  check_golden("pages_unset");
}

void test_delete_with_confirm() {
  seed();
  open_screen();
  press(Key::Next);
  press(Key::Next);
  press(Key::Ok);  // detail
  hold_ok();
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Confirm);
  press(Key::Back);  // cancel
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Detail);
  TEST_ASSERT_EQUAL(3, nt::count());
  hold_ok();
  press(Key::Ok);  // the dialog opens on Cancel
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::Detail);
  TEST_ASSERT_EQUAL(3, nt::count());
  hold_ok();
  press(Key::Prev);  // Delete
  press(Key::Ok);
  TEST_ASSERT_TRUE(pg::phase() == pg::Phase::List);
  TEST_ASSERT_EQUAL(2, nt::count());
  TEST_ASSERT_NULL(nt::find("pCCC"));
}

// ---------------------------------------------------------------- auto-check
// Ticks until the check is over (the radio released again); returns the pages the polling step reported. Every tick may
// make at most one network exchange: that is what keeps the UI loop responsive.
static int run_bg(int max_ticks = 20) {
  int added = 0;
  size_t calls = hal::host::net_calls().size();
  for (int i = 0; i < max_ticks; i++) {
    added += pg::background_tick();
    const size_t now_calls = hal::host::net_calls().size();
    TEST_ASSERT_TRUE_MESSAGE(now_calls - calls <= 1, "one network exchange per tick");
    calls = now_calls;
    if (sys::radio::wifi_refs() == 0 && i > 0) break;
  }
  return added;
}

void test_auto_check_every_15_minutes() {
  fx_add(poll_url("all"), nline("m001", T0, "bg"));
  fx_flush();
  join_wifi();
  // off: never runs
  hal::host::advance_ms(pg::kAutoEveryMs * 2);
  TEST_ASSERT_EQUAL(0, pg::background_tick());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
  // on: the first call starts the clock, the poll comes after 15 minutes
  sys::settings::set_bool("pages.auto", true);
  TEST_ASSERT_EQUAL(0, pg::background_tick());
  hal::host::advance_ms(pg::kAutoEveryMs - 1000);
  TEST_ASSERT_EQUAL(0, pg::background_tick());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
  hal::host::advance_ms(1000);
  TEST_ASSERT_EQUAL(1, run_bg());  // the new page arrives on the polling step
  TEST_ASSERT_EQUAL(1, (int)hal::host::net_calls().size());
  TEST_ASSERT_EQUAL(1, nt::count());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  // and not again until another 15 minutes
  hal::host::advance_ms(60000);
  TEST_ASSERT_EQUAL(0, pg::background_tick());
  TEST_ASSERT_EQUAL(1, (int)hal::host::net_calls().size());
}

void test_auto_check_needs_config_and_wifi() {
  sys::settings::set_bool("pages.auto", true);
  pg::background_tick();
  hal::host::advance_ms(pg::kAutoEveryMs);
  TEST_ASSERT_EQUAL(0, pg::background_tick());  // no Wi-Fi, nothing remembered: quietly skipped
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  TEST_ASSERT_TRUE(hal::kv::del(nt::kSecretNs, nt::kSecretKey));
  join_wifi();
  hal::host::advance_ms(pg::kAutoEveryMs);
  TEST_ASSERT_EQUAL(0, pg::background_tick());
  TEST_ASSERT_EQUAL(0, (int)hal::host::net_calls().size());
}

void test_auto_check_is_step_wise_and_sends_one_answer_per_step() {
  const std::string two = nline("p1", T0, "{\"v\":1,\"title\":\"P1\",\"choices\":[\"yes\"]}") +
                          nline("p2", T0, "{\"v\":1,\"title\":\"P2\",\"choices\":[\"yes\"]}");
  TEST_ASSERT_EQUAL(2, nt::ingest(two.data(), two.size()));
  TEST_ASSERT_EQUAL(nt::Err::Offline, nt::reply("p1", 0));  // no link: both answers are queued
  TEST_ASSERT_EQUAL(nt::Err::Offline, nt::reply("p2", 0));
  TEST_ASSERT_EQUAL(2, nt::pending_count());
  fx_add(reply_url(), "{}");
  fx_add(poll_url("p2"), "");
  fx_flush();
  join_wifi();
  const size_t calls0 = hal::host::net_calls().size();
  sys::settings::set_bool("pages.auto", true);
  pg::background_tick();
  hal::host::advance_ms(pg::kAutoEveryMs);
  int ticks = 0;
  size_t last = calls0;
  bool one_at_a_time = true;
  do {
    pg::background_tick();
    ticks++;
    const size_t n = hal::host::net_calls().size();
    if (n - last > 1) one_at_a_time = false;
    last = n;
  } while (sys::radio::wifi_refs() != 0 && ticks < 10);
  TEST_ASSERT_TRUE_MESSAGE(one_at_a_time, "no tick makes more than one network exchange");
  TEST_ASSERT_TRUE_MESSAGE(ticks >= 4, "join, two answers and the poll are separate steps");
  TEST_ASSERT_EQUAL(0, nt::pending_count());
  TEST_ASSERT_EQUAL(3, (int)(hal::host::net_calls().size() - calls0));  // two POSTs and the poll
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
}

void test_auto_check_waits_while_reading_and_drops_a_started_one() {
  fx_add(poll_url("all"), nline("m001", T0, "bg"));
  fx_flush();
  join_wifi();
  sys::settings::set_bool("pages.auto", true);
  pg::background_tick();
  hal::host::advance_ms(pg::kAutoEveryMs);
  const size_t calls0 = hal::host::net_calls().size();
  // reading: the check is due but does not start, whatever the clock says
  static const ui::Screen root = {nullptr, nullptr, nullptr, nullptr, nullptr};
  TEST_ASSERT_TRUE(sh::stack().push(&root));  // the root screen of a stack cannot be popped
  TEST_ASSERT_TRUE(sh::stack().push(&apps::book_reader::reader_screen));
  for (int i = 0; i < 5; i++) TEST_ASSERT_EQUAL(0, pg::background_tick());
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
  TEST_ASSERT_EQUAL(0, (int)(hal::host::net_calls().size() - calls0));
  // leaving the reader: it starts at once (it stayed due), and walking into the reader mid-check drops it
  sh::stack().pop();
  pg::background_tick();  // join step: radio held
  TEST_ASSERT_EQUAL(1, sys::radio::wifi_refs());
  TEST_ASSERT_TRUE(sh::stack().push(&apps::book_reader::reader_screen));
  pg::background_tick();
  TEST_ASSERT_EQUAL_MESSAGE(0, sys::radio::wifi_refs(), "the radio is released when the user starts reading");
  sh::stack().pop();
  TEST_ASSERT_EQUAL(1, run_bg());  // and it completes later
  TEST_ASSERT_EQUAL(0, sys::radio::wifi_refs());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_parse_json_page);
  RUN_TEST(test_parse_plain_text_gives_ok);
  RUN_TEST(test_parse_rejects_non_messages_and_bad_ids);
  RUN_TEST(test_parse_nested_keys_and_unicode);
  RUN_TEST(test_long_text_is_cut_on_a_character);
  RUN_TEST(test_config);
  RUN_TEST(test_poll_ndjson_since_and_order);
  RUN_TEST(test_poll_errors);
  RUN_TEST(test_ingest_ignores_partial_last_line);
  RUN_TEST(test_poll_parses_under_a_boost);
  RUN_TEST(test_inbox_trimmed_to_200);
  RUN_TEST(test_trim_keeps_pages_with_unsent_answers);
  RUN_TEST(test_store_round_trip_and_flags);
  RUN_TEST(test_inbox_file_format_and_corruption);
  RUN_TEST(test_page_table_lives_in_psram);
  RUN_TEST(test_reply_choice_posts_json);
  RUN_TEST(test_plain_page_answer_is_ok);
  RUN_TEST(test_reply_offline_is_queued_then_sent);
  RUN_TEST(test_reply_server_error_keeps_the_queue);
  RUN_TEST(test_free_text_reply);
  RUN_TEST(test_reply_validation);
  RUN_TEST(test_reply_body_encoding);
  RUN_TEST(test_sync_delivers_then_polls);
  RUN_TEST(test_inbox_golden);
  RUN_TEST(test_detail_golden_and_read_mark);
  RUN_TEST(test_answer_from_the_screen_online);
  RUN_TEST(test_answer_from_the_screen_offline);
  RUN_TEST(test_free_text_from_the_screen);
  RUN_TEST(test_plain_page_has_no_typed_reply);
  RUN_TEST(test_check_now_and_auto_toggle);
  RUN_TEST(test_check_errors_are_said);
  RUN_TEST(test_delete_with_confirm);
  RUN_TEST(test_auto_check_every_15_minutes);
  RUN_TEST(test_auto_check_needs_config_and_wifi);
  RUN_TEST(test_auto_check_is_step_wise_and_sends_one_answer_per_step);
  RUN_TEST(test_auto_check_waits_while_reading_and_drops_a_started_one);
  return UNITY_END();
}
