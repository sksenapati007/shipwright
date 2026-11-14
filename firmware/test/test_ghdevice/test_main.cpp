// test_ghdevice (Phase 8, task 8A): the GitHub device flow against fixtures (code request, polling with
// authorization_pending / slow_down / expired_token / access_denied / success), the Connections screen (account list,
// remove, the QR + user code screen) and the "Add a token in Harbor" note when no client ID is built in.
// Goldens in test/golden/*.png, byte-compared; a mismatch writes <name>.actual.png; UPDATE_GOLDEN=1 rewrites.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unity.h>
#include <vector>

#include "apps/connections.h"
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/kv.h"
#include "hal/power.h"
#include "net/ghdevice.h"
#include "sys/radio.h"
#include "sys/secrets.h"

namespace H = hal::host;
namespace gh = net::ghdevice;
namespace sec = sys::secrets;
namespace C = apps::connections;
namespace sh = apps::shell;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static const char* kFx = "/tmp/sw_test_ghdevice_fx";
static const char* kSd = "/tmp/sw_test_ghdevice_sd";
static const char* kClient = "Iv1.testclientid";

static void put(const char* name, const char* text) {
  std::string p = std::string(kFx) + "/" + name;
  FILE* f = fopen(p.c_str(), "wb");
  fwrite(text, 1, strlen(text), f);
  fclose(f);
}
// One fixtures.json mapping a URL to a body file.
static void serve(const char* url, int status, const char* body) {
  put("body.json", body);
  std::string idx = std::string("{\"") + url + "\":{\"status\":" + std::to_string(status) + ",\"file\":\"body.json\"}}";
  put("fixtures.json", idx.c_str());
  TEST_ASSERT_TRUE(H::net_load_fixtures((std::string(kFx) + "/fixtures.json").c_str()));
}

static const char* kCodeBody =
    "{\"device_code\":\"3584d83530557fdd1f46af8289938c8ef79f9dc5\",\"user_code\":\"WDJB-MJHT\","
    "\"verification_uri\":\"https://github.com/login/device\",\"expires_in\":900,\"interval\":5}";

static void serve_poll(const char* body) { serve(gh::kTokenUrl, 200, body); }

static int calls_to(const char* url) {
  int n = 0;
  for (auto& c : H::net_calls())
    if (c.url == url) n++;
  return n;
}

void setUp() {
  H::reset_all();
  sys::radio::reset();
  sh::reset();
  C::reset();
  gh::set_client_id_for_test(kClient);
  H::power_set_heap(200 * 1024, 100 * 1024);
  H::power_set_psram_total(8u * 1024 * 1024);
  (void)!system("rm -rf /tmp/sw_test_ghdevice_fx /tmp/sw_test_ghdevice_sd; mkdir -p /tmp/sw_test_ghdevice_fx /tmp/sw_test_ghdevice_sd");
  H::fs_set_root(kSd);
  hal::fs::mount();
  H::net_assume_joined(true);
  H::clock_set_rtc_ok(true);
}
void tearDown() { gh::set_client_id_for_test(nullptr); }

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

// ---- parsers ----

void test_parse_code() {
  gh::Code c;
  TEST_ASSERT_EQUAL(gh::Err::Ok, gh::parse_code(kCodeBody, &c));
  TEST_ASSERT_EQUAL_STRING("3584d83530557fdd1f46af8289938c8ef79f9dc5", c.device_code);
  TEST_ASSERT_EQUAL_STRING("WDJB-MJHT", c.user_code);
  TEST_ASSERT_EQUAL_STRING("https://github.com/login/device", c.uri);
  TEST_ASSERT_EQUAL_UINT32(900, c.expires_s);
  TEST_ASSERT_EQUAL_UINT32(5, c.interval_s);
  // defaults when interval / expires_in are missing; absurd values are clamped
  TEST_ASSERT_EQUAL(gh::Err::Ok, gh::parse_code("{\"device_code\":\"d\",\"user_code\":\"U\",\"verification_uri\":\"https://x.example/d\"}", &c));
  TEST_ASSERT_EQUAL_UINT32(5, c.interval_s);
  TEST_ASSERT_EQUAL_UINT32(900, c.expires_s);
  TEST_ASSERT_EQUAL(gh::Err::Ok, gh::parse_code("{\"device_code\":\"d\",\"user_code\":\"U\",\"verification_uri\":\"https://x.example/d\",\"expires_in\":99999,\"interval\":9999}", &c));
  TEST_ASSERT_EQUAL_UINT32(gh::kMaxExpiresS, c.expires_s);
  TEST_ASSERT_EQUAL_UINT32(60, c.interval_s);
  // refused: missing fields, a non-https verification URI, an error body, garbage
  TEST_ASSERT_EQUAL(gh::Err::BadResponse, gh::parse_code("{\"device_code\":\"d\",\"user_code\":\"U\"}", &c));
  TEST_ASSERT_EQUAL(gh::Err::BadResponse, gh::parse_code("{\"device_code\":\"d\",\"user_code\":\"U\",\"verification_uri\":\"http://x.example/d\"}", &c));
  TEST_ASSERT_EQUAL(gh::Err::BadResponse, gh::parse_code("{\"error\":\"incorrect_client_credentials\"}", &c));
  TEST_ASSERT_EQUAL(gh::Err::BadResponse, gh::parse_code("<html>", &c));
  TEST_ASSERT_EQUAL(gh::Err::BadResponse, gh::parse_code(nullptr, &c));
}

void test_parse_poll() {
  char tok[64];
  TEST_ASSERT_EQUAL(gh::Poll::Pending, gh::parse_poll("{\"error\":\"authorization_pending\",\"error_description\":\"x\"}", tok, sizeof tok));
  TEST_ASSERT_EQUAL(gh::Poll::SlowDown, gh::parse_poll("{\"error\":\"slow_down\",\"interval\":10}", tok, sizeof tok));
  TEST_ASSERT_EQUAL(gh::Poll::Expired, gh::parse_poll("{\"error\":\"expired_token\"}", tok, sizeof tok));
  TEST_ASSERT_EQUAL(gh::Poll::Denied, gh::parse_poll("{\"error\":\"access_denied\"}", tok, sizeof tok));
  TEST_ASSERT_EQUAL(gh::Poll::Error, gh::parse_poll("{\"error\":\"unsupported_grant_type\"}", tok, sizeof tok));
  TEST_ASSERT_EQUAL(gh::Poll::Error, gh::parse_poll("{}", tok, sizeof tok));
  TEST_ASSERT_EQUAL(gh::Poll::Error, gh::parse_poll("garbage", tok, sizeof tok));
  TEST_ASSERT_EQUAL(gh::Poll::Error, gh::parse_poll("{\"access_token\":\"\"}", tok, sizeof tok));
  TEST_ASSERT_EQUAL(gh::Poll::Success, gh::parse_poll("{\"access_token\":\"gho_16C7e42F292c6912E7710c838347Ae178B4a\",\"token_type\":\"bearer\",\"scope\":\"repo\"}", tok, sizeof tok));
  TEST_ASSERT_EQUAL_STRING("gho_16C7e42F292c6912E7710c838347Ae178B4a", tok);
  // a token that does not fit is refused, never cut
  char small[8];
  TEST_ASSERT_EQUAL(gh::Poll::Error, gh::parse_poll("{\"access_token\":\"gho_16C7e42F292c69\"}", small, sizeof small));
}

// ---- network steps (fixtures) ----

void test_request_code_posts_to_github() {
  serve(gh::kCodeUrl, 200, kCodeBody);
  gh::Code c;
  int st = 0;
  TEST_ASSERT_EQUAL(gh::Err::Ok, gh::request_code(kClient, &c, &st));
  TEST_ASSERT_EQUAL_INT(200, st);
  TEST_ASSERT_EQUAL_STRING("WDJB-MJHT", c.user_code);
  TEST_ASSERT_EQUAL_size_t(1, H::net_calls().size());
  TEST_ASSERT_EQUAL_STRING("POST", H::net_calls()[0].method.c_str());
  TEST_ASSERT_EQUAL_STRING("https://github.com/login/device/code", H::net_calls()[0].url.c_str());
}

void test_request_code_failures() {
  gh::Code c;
  TEST_ASSERT_EQUAL(gh::Err::NoClientId, gh::request_code("", &c));
  TEST_ASSERT_EQUAL(gh::Err::NoClientId, gh::request_code(nullptr, &c));
  TEST_ASSERT_EQUAL_size_t(0, H::net_calls().size());       // no request without a client ID
  TEST_ASSERT_EQUAL(gh::Err::Offline, gh::request_code(kClient, &c));  // unknown URL = offline on the host
  serve(gh::kCodeUrl, 503, "");
  TEST_ASSERT_EQUAL(gh::Err::Http, gh::request_code(kClient, &c));
  serve(gh::kCodeUrl, 200, "{\"nope\":1}");
  TEST_ASSERT_EQUAL(gh::Err::BadResponse, gh::request_code(kClient, &c));
  serve(gh::kCodeUrl, 404, "{\"error\":\"not_found\"}");  // a bad client ID answers 4xx with an error body
  TEST_ASSERT_EQUAL(gh::Err::BadResponse, gh::request_code(kClient, &c));
}

// ---- the flow with its timing ----

static void start_flow(gh::Flow& f) {
  serve(gh::kCodeUrl, 200, kCodeBody);
  TEST_ASSERT_EQUAL(gh::Err::Ok, f.start());
  TEST_ASSERT_EQUAL(gh::Flow::State::Waiting, f.state());
}

void test_flow_waits_the_interval_between_polls() {
  gh::Flow f;
  start_flow(f);
  serve_poll("{\"error\":\"authorization_pending\"}");
  H::advance_ms(4900);
  f.step();
  TEST_ASSERT_EQUAL_INT(0, calls_to(gh::kTokenUrl));  // not yet
  H::advance_ms(200);
  TEST_ASSERT_EQUAL(gh::Flow::State::Waiting, f.step());
  TEST_ASSERT_EQUAL_INT(1, calls_to(gh::kTokenUrl));
  TEST_ASSERT_EQUAL_INT(1, f.polls());
  H::advance_ms(2000);
  f.step();
  TEST_ASSERT_EQUAL_INT(1, calls_to(gh::kTokenUrl));  // interval counts from the last poll
  H::advance_ms(3100);
  f.step();
  TEST_ASSERT_EQUAL_INT(2, calls_to(gh::kTokenUrl));
  TEST_ASSERT_EQUAL_UINT32(5, f.interval_s());
  TEST_ASSERT_FALSE(sec::acct_exists("acct.github"));
}

void test_flow_slow_down_adds_five_seconds() {
  gh::Flow f;
  start_flow(f);
  serve_poll("{\"error\":\"slow_down\"}");
  H::advance_ms(5000);
  f.step();
  TEST_ASSERT_EQUAL_UINT32(10, f.interval_s());
  TEST_ASSERT_EQUAL_INT(1, calls_to(gh::kTokenUrl));
  H::advance_ms(9900);
  f.step();
  TEST_ASSERT_EQUAL_INT(1, calls_to(gh::kTokenUrl));  // 10 s now
  H::advance_ms(200);
  f.step();
  TEST_ASSERT_EQUAL_INT(2, calls_to(gh::kTokenUrl));
  TEST_ASSERT_EQUAL_UINT32(15, f.interval_s());  // a second slow_down adds another 5
  TEST_ASSERT_EQUAL(gh::Flow::State::Waiting, f.state());
}

void test_flow_success_stores_acct_github() {
  gh::Flow f;
  start_flow(f);
  serve_poll("{\"error\":\"authorization_pending\"}");
  H::advance_ms(5000);
  f.step();
  serve_poll("{\"access_token\":\"gho_TOKEN_VALUE_123\",\"token_type\":\"bearer\",\"scope\":\"repo\"}");
  H::advance_ms(5000);
  TEST_ASSERT_EQUAL(gh::Flow::State::Done, f.step());
  TEST_ASSERT_EQUAL(gh::Err::Ok, f.error());
  char v[420];
  TEST_ASSERT_TRUE(hal::kv::get(sec::kNs, "acct.github", v, sizeof v));
  TEST_ASSERT_NOT_NULL(strstr(v, "\"hosts\":[\"api.github.com\"]"));
  TEST_ASSERT_NOT_NULL(strstr(v, "\"token\":\"gho_TOKEN_VALUE_123\""));
  TEST_ASSERT_NOT_NULL(strstr(v, "\"header\":\"Authorization\""));
  TEST_ASSERT_NOT_NULL(strstr(v, "\"label\":\"GitHub\""));
  sec::Account a[6];
  TEST_ASSERT_EQUAL_INT(1, sec::acct_list(a, 6));
  TEST_ASSERT_EQUAL_STRING("api.github.com", a[0].host);
  // the flow dropped its codes
  TEST_ASSERT_EQUAL_STRING("", f.code().device_code);
  TEST_ASSERT_EQUAL_STRING("", f.code().user_code);
  // further steps do nothing
  const int n = calls_to(gh::kTokenUrl);
  H::advance_ms(20000);
  f.step();
  TEST_ASSERT_EQUAL_INT(n, calls_to(gh::kTokenUrl));
}

void test_flow_terminal_errors() {
  const struct {
    const char* body;
    gh::Err err;
  } cases[] = {{"{\"error\":\"expired_token\"}", gh::Err::Expired}, {"{\"error\":\"access_denied\"}", gh::Err::Denied}};
  for (auto& k : cases) {
    gh::Flow f;
    start_flow(f);
    serve_poll(k.body);
    H::advance_ms(5000);
    TEST_ASSERT_EQUAL(gh::Flow::State::Failed, f.step());
    TEST_ASSERT_EQUAL(k.err, f.error());
    TEST_ASSERT_FALSE(sec::acct_exists("acct.github"));
    TEST_ASSERT_TRUE(strlen(gh::message(f.error())) > 0);
  }
}

void test_flow_local_expiry_and_cancel() {
  gh::Flow f;
  start_flow(f);
  serve_poll("{\"error\":\"authorization_pending\"}");
  TEST_ASSERT_TRUE(f.seconds_left() > 890);
  H::advance_ms(901 * 1000);
  TEST_ASSERT_EQUAL(gh::Flow::State::Failed, f.step());
  TEST_ASSERT_EQUAL(gh::Err::Expired, f.error());
  gh::Flow g;
  start_flow(g);
  g.cancel();
  TEST_ASSERT_EQUAL(gh::Flow::State::Idle, g.state());
  TEST_ASSERT_EQUAL_STRING("", g.code().device_code);
  H::advance_ms(6000);
  g.step();
  TEST_ASSERT_EQUAL_INT(0, calls_to(gh::kTokenUrl));
}

void test_flow_transient_error_keeps_polling_and_full_store_fails() {
  gh::Flow f;
  start_flow(f);
  serve_poll("<html>bad gateway</html>");
  H::advance_ms(5000);
  TEST_ASSERT_EQUAL(gh::Flow::State::Waiting, f.step());  // unreadable body: try again later
  H::kv_set_limit(0);
  serve_poll("{\"access_token\":\"gho_x\"}");
  H::advance_ms(5000);
  TEST_ASSERT_EQUAL(gh::Flow::State::Failed, f.step());
  TEST_ASSERT_EQUAL(gh::Err::NoSpace, f.error());
  TEST_ASSERT_FALSE(sec::acct_exists("acct.github"));
}

void test_flow_without_client_id() {
  gh::set_client_id_for_test(nullptr);  // the build default is empty
  TEST_ASSERT_EQUAL_STRING("", gh::client_id());
  gh::Flow f;
  TEST_ASSERT_EQUAL(gh::Err::NoClientId, f.start());
  TEST_ASSERT_EQUAL(gh::Flow::State::Failed, f.state());
  TEST_ASSERT_EQUAL_STRING("Add a token in Harbor", gh::message(gh::Err::NoClientId));
}

// ---- Connections screen ----

static void press(Key k, bool held = false) { sh::connections_screen.key(k, held); }
static void frame() {
  sh::connections_screen.draw();
  sh::connections_screen.tick();
}
static void open_screen() {
  sh::connections_screen.enter();
  sh::connections_screen.draw();
}
static void add_acct(const char* name, const char* label, const char* host, const char* tok) {
  TEST_ASSERT_EQUAL(sec::Result::Ok, sec::acct_put_bearer(name, label, host, tok, 1700000000));
}

void test_screen_no_client_id_says_add_a_token_in_harbor() {
  gh::set_client_id_for_test(nullptr);
  open_screen();
  TEST_ASSERT_FALSE(C::signin_available());
  TEST_ASSERT_EQUAL_INT(0, C::count());
  check_golden("connections_no_client");
  press(Key::Ok);  // nothing to act on
  TEST_ASSERT_TRUE(C::phase() == C::Phase::List);
  TEST_ASSERT_EQUAL_size_t(0, H::net_calls().size());
  sh::connections_screen.leave();
}

void test_screen_lists_accounts_without_tokens() {
  add_acct("acct.github", "GitHub", "api.github.com", "gho_NEVER_SHOWN");
  add_acct("acct.notes", "Work notes", "notes.example.com", "tok_NEVER_SHOWN_2");
  open_screen();
  TEST_ASSERT_EQUAL_INT(2, C::count());
  TEST_ASSERT_EQUAL_STRING("acct.github", C::name_at(0));
  TEST_ASSERT_EQUAL_STRING("Work notes", C::label_at(1));
  TEST_ASSERT_EQUAL_STRING("notes.example.com", C::host_at(1));
  check_golden("connections_list");
  sh::connections_screen.leave();
}

void test_screen_remove_asks_first() {
  add_acct("acct.github", "GitHub", "api.github.com", "gho_x");
  add_acct("acct.notes", "Work notes", "notes.example.com", "tok");
  open_screen();
  press(Key::Ok);
  TEST_ASSERT_TRUE(C::phase() == C::Phase::Confirm);
  sh::connections_screen.draw();
  check_golden("connections_confirm");
  press(Key::Back);  // cancel keeps it
  TEST_ASSERT_TRUE(C::phase() == C::Phase::List);
  TEST_ASSERT_TRUE(sec::acct_exists("acct.github"));
  press(Key::Ok);
  press(Key::Ok);  // confirm
  TEST_ASSERT_TRUE(C::phase() == C::Phase::List);
  TEST_ASSERT_FALSE(sec::acct_exists("acct.github"));
  TEST_ASSERT_TRUE(sec::acct_exists("acct.notes"));
  TEST_ASSERT_EQUAL_INT(1, C::count());
  TEST_ASSERT_EQUAL_STRING("Removed GitHub", C::message());
  sh::connections_screen.leave();
}

void test_screen_selection_wraps_and_signin_row() {
  add_acct("acct.github", "GitHub", "api.github.com", "gho_x");
  open_screen();
  TEST_ASSERT_TRUE(C::signin_available());
  TEST_ASSERT_EQUAL_INT(0, C::selected());
  press(Key::Next);  // the sign-in row follows the account
  TEST_ASSERT_EQUAL_INT(1, C::selected());
  press(Key::Next);
  TEST_ASSERT_EQUAL_INT(0, C::selected());
  press(Key::Prev);
  TEST_ASSERT_EQUAL_INT(1, C::selected());
  sh::connections_screen.leave();
}

void test_screen_signin_shows_qr_and_user_code() {
  serve(gh::kCodeUrl, 200, kCodeBody);
  open_screen();  // no accounts: the only row is "Sign in with GitHub"
  press(Key::Ok);
  TEST_ASSERT_TRUE(C::phase() == C::Phase::Starting);
  TEST_ASSERT_EQUAL_INT(1, sys::radio::wifi_refs());
  frame();  // paints the busy frame, then runs the request
  TEST_ASSERT_TRUE(C::phase() == C::Phase::Code);
  TEST_ASSERT_EQUAL_INT(1, calls_to(gh::kCodeUrl));
  sh::connections_screen.draw();
  check_golden("connections_code");
  // Back cancels: radio released, no token polling happened
  press(Key::Back);
  TEST_ASSERT_TRUE(C::phase() == C::Phase::List);
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
  H::advance_ms(20000);
  frame();
  TEST_ASSERT_EQUAL_INT(0, calls_to(gh::kTokenUrl));
  sh::connections_screen.leave();
}

void test_screen_signin_end_to_end() {
  serve(gh::kCodeUrl, 200, kCodeBody);
  open_screen();
  press(Key::Ok);
  frame();
  TEST_ASSERT_TRUE(C::phase() == C::Phase::Code);
  serve_poll("{\"error\":\"authorization_pending\"}");
  H::advance_ms(5000);
  frame();
  TEST_ASSERT_TRUE(C::phase() == C::Phase::Code);
  serve_poll("{\"access_token\":\"gho_END_TO_END\"}");
  H::advance_ms(5000);
  frame();
  TEST_ASSERT_TRUE(C::phase() == C::Phase::Result);
  TEST_ASSERT_EQUAL_STRING("Signed in to GitHub", C::message());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
  TEST_ASSERT_EQUAL_INT(1, C::count());
  TEST_ASSERT_EQUAL_STRING("acct.github", C::name_at(0));
  sh::connections_screen.draw();
  check_golden("connections_signed_in");
  press(Key::Back);
  TEST_ASSERT_TRUE(C::phase() == C::Phase::List);
  sh::connections_screen.leave();
}

void test_screen_signin_failure_messages() {
  open_screen();  // GitHub unreachable: the code request goes offline
  press(Key::Ok);
  frame();
  TEST_ASSERT_TRUE(C::phase() == C::Phase::Result);
  TEST_ASSERT_EQUAL_STRING("Could not reach GitHub", C::message());
  TEST_ASSERT_EQUAL_INT(0, sys::radio::wifi_refs());
  press(Key::Ok);
  TEST_ASSERT_TRUE(C::phase() == C::Phase::List);
  // the user declines on the phone
  serve(gh::kCodeUrl, 200, kCodeBody);
  press(Key::Ok);
  frame();
  serve_poll("{\"error\":\"access_denied\"}");
  H::advance_ms(5000);
  frame();
  TEST_ASSERT_TRUE(C::phase() == C::Phase::Result);
  TEST_ASSERT_EQUAL_STRING("Sign-in was declined", C::message());
  TEST_ASSERT_EQUAL_INT(0, sec::acct_count());
  sh::connections_screen.leave();
}

void test_screen_frees_its_block_on_leave() {
  const uint32_t free0 = hal::power::psram_free();
  open_screen();
  TEST_ASSERT_TRUE(hal::power::psram_free() < free0);
  sh::connections_screen.leave();
  TEST_ASSERT_EQUAL_UINT32(free0, hal::power::psram_free());
  sh::connections_screen.leave();  // idempotent
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_parse_code);
  RUN_TEST(test_parse_poll);
  RUN_TEST(test_request_code_posts_to_github);
  RUN_TEST(test_request_code_failures);
  RUN_TEST(test_flow_waits_the_interval_between_polls);
  RUN_TEST(test_flow_slow_down_adds_five_seconds);
  RUN_TEST(test_flow_success_stores_acct_github);
  RUN_TEST(test_flow_terminal_errors);
  RUN_TEST(test_flow_local_expiry_and_cancel);
  RUN_TEST(test_flow_transient_error_keeps_polling_and_full_store_fails);
  RUN_TEST(test_flow_without_client_id);
  RUN_TEST(test_screen_no_client_id_says_add_a_token_in_harbor);
  RUN_TEST(test_screen_lists_accounts_without_tokens);
  RUN_TEST(test_screen_remove_asks_first);
  RUN_TEST(test_screen_selection_wraps_and_signin_row);
  RUN_TEST(test_screen_signin_shows_qr_and_user_code);
  RUN_TEST(test_screen_signin_end_to_end);
  RUN_TEST(test_screen_signin_failure_messages);
  RUN_TEST(test_screen_frees_its_block_on_leave);
  return UNITY_END();
}
