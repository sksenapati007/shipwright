// test_net_redirect (Phase 5.5b, P2): redirect following through the host net HAL (the same net::next_hop the device
// HAL uses): 3-hop chain, relative Location, loop, more than 5 hops, https -> http downgrade, POST -> GET on 303.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unistd.h>
#include <unity.h>

#include "hal/host/hooks.h"
#include "hal/net.h"
#include "net/http_util.h"

namespace H = hal::host;

static std::string g_dir;
static std::string g_body;

static bool sink(void*, const uint8_t* p, size_t n) {
  g_body.append((const char*)p, n);
  return true;
}

static void write_file(const std::string& path, const std::string& data) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
}

static void load(const std::string& json) {
  write_file(g_dir + "/final.txt", "payload");
  write_file(g_dir + "/fx.json", json);
  TEST_ASSERT_TRUE(H::net_load_fixtures((g_dir + "/fx.json").c_str()));
}

static int get(const char* url, const char* method = nullptr) {
  hal::net::Req r{};
  r.url = url;
  r.method = method;
  g_body.clear();
  return hal::net::http(r, sink, nullptr, 4096);
}

void setUp() {
  H::reset_all();
  char tmpl[] = ".pio/redir_XXXXXX";
  (void)!system("mkdir -p .pio");
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_dir = d;
  hal::net::wifi_on();
  H::net_assume_joined(true);
}
void tearDown() {
  std::string cmd = "rm -rf '" + g_dir + "'";
  (void)!system(cmd.c_str());
}

void test_three_hop_chain() {
  load(R"j({"https://a.test/1":{"status":301,"location":"https://a.test/2"},
           "https://a.test/2":{"status":302,"location":"https://b.test/3"},
           "https://b.test/3":{"status":307,"location":"https://b.test/done"},
           "https://b.test/done":{"status":200,"file":"final.txt"}})j");
  TEST_ASSERT_EQUAL_INT(200, get("https://a.test/1"));
  TEST_ASSERT_EQUAL_STRING("payload", g_body.c_str());
  TEST_ASSERT_EQUAL_UINT(4, H::net_calls().size());
  TEST_ASSERT_EQUAL_STRING("https://b.test/done", H::net_calls().back().url.c_str());
}

void test_relative_location() {
  load(R"j({"https://a.test/x/y":{"status":302,"location":"../z/final"},
           "https://a.test/z/final":{"status":302,"location":"/root?q=1#frag"},
           "https://a.test/root?q=1":{"status":302,"location":"//c.test/end"},
           "https://c.test/end":{"status":200,"file":"final.txt"}})j");
  TEST_ASSERT_EQUAL_INT(200, get("https://a.test/x/y"));
  TEST_ASSERT_EQUAL_UINT(4, H::net_calls().size());
}

void test_five_hops_allowed_six_refused() {
  std::string j = "{";
  for (int i = 0; i < 6; i++) j += "\"https://h.test/" + std::to_string(i) + "\":{\"status\":302,\"location\":\"/" + std::to_string(i + 1) + "\"},";
  j += "\"https://h.test/6\":{\"status\":200,\"file\":\"final.txt\"}}";
  load(j);
  // /0 -> ... -> /5 is five redirects, /5 -> /6 would be the sixth hop.
  TEST_ASSERT_TRUE(get("https://h.test/0") < 0);
  H::reset_all();
  hal::net::wifi_on();
  H::net_assume_joined(true);
  std::string k = "{";
  for (int i = 0; i < 5; i++) k += "\"https://h.test/" + std::to_string(i) + "\":{\"status\":302,\"location\":\"/" + std::to_string(i + 1) + "\"},";
  k += "\"https://h.test/5\":{\"status\":200,\"file\":\"final.txt\"}}";
  load(k);
  TEST_ASSERT_EQUAL_INT(200, get("https://h.test/0"));  // exactly 5 hops
  TEST_ASSERT_EQUAL_UINT(6, H::net_calls().size());
}

void test_loop_is_refused() {
  load(R"j({"https://l.test/a":{"status":302,"location":"/b"},"https://l.test/b":{"status":302,"location":"/a"}})j");
  TEST_ASSERT_TRUE(get("https://l.test/a") < 0);
  TEST_ASSERT_TRUE(H::net_calls().size() <= (size_t)net::kMaxRedirects + 1);
}

void test_downgrade_and_bad_location_refused() {
  load(R"j({"https://s.test/a":{"status":302,"location":"http://s.test/b"},
           "https://s.test/m":{"status":302,"location":"javascript:alert(1)"},
           "http://s.test/b":{"status":200,"file":"final.txt"}})j");
  TEST_ASSERT_TRUE(get("https://s.test/a") < 0);
  TEST_ASSERT_TRUE(get("https://s.test/m") < 0);
}

void test_303_turns_post_into_get() {
  load(R"j({"https://p.test/post":{"status":303,"location":"/got"},"https://p.test/got":{"status":200,"file":"final.txt"}})j");
  TEST_ASSERT_EQUAL_INT(200, get("https://p.test/post", "POST"));
  TEST_ASSERT_EQUAL_STRING("POST", H::net_calls()[0].method.c_str());
  TEST_ASSERT_EQUAL_STRING("GET", H::net_calls()[1].method.c_str());
}

void test_credentials_not_sent_cross_host() {
  load(R"j({"https://a.test/1":{"status":302,"location":"https://a.test/2"},
           "https://a.test/2":{"status":302,"location":"https://evil.test/3"},
           "https://evil.test/3":{"status":200,"file":"final.txt"}})j");
  hal::net::Req r{};
  r.url = "https://a.test/1";
  r.method = "POST";
  r.hdr[0] = "Content-Type: application/json";
  r.hdr[1] = "Authorization: Bearer SECRET";
  TEST_ASSERT_EQUAL_INT(200, hal::net::http(r, sink, nullptr, 4096));
  TEST_ASSERT_EQUAL_UINT(3, H::net_calls().size());
  TEST_ASSERT_EQUAL_UINT(2, H::net_calls()[0].hdrs.size());  // original host
  TEST_ASSERT_EQUAL_UINT(2, H::net_calls()[1].hdrs.size());  // same-host hop keeps it
  TEST_ASSERT_EQUAL_UINT(1, H::net_calls()[2].hdrs.size());  // cross-host hop: Content-Type only
  TEST_ASSERT_EQUAL_STRING("Content-Type: application/json", H::net_calls()[2].hdrs[0].c_str());
}

// A GET has no Content-Type in hdr[0]; a header in a later slot must still be sent (session 1 GitHub 422 bug).
void test_headers_after_an_empty_slot_are_sent() {
  load(R"j({"https://a.test/g":{"status":200,"file":"final.txt"}})j");
  hal::net::Req r{};
  r.url = "https://a.test/g";
  r.method = "GET";
  r.hdr[1] = "Authorization: Bearer SECRET";
  TEST_ASSERT_EQUAL_INT(200, hal::net::http(r, sink, nullptr, 4096));
  TEST_ASSERT_EQUAL_UINT(1, H::net_calls()[0].hdrs.size());
  TEST_ASSERT_EQUAL_STRING("Authorization: Bearer SECRET", H::net_calls()[0].hdrs[0].c_str());
}

void test_joined_requires_radio_on() {
  H::net_assume_joined(true);
  TEST_ASSERT_TRUE(hal::net::joined());
  hal::net::wifi_off();
  TEST_ASSERT_FALSE(hal::net::joined());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_three_hop_chain);
  RUN_TEST(test_relative_location);
  RUN_TEST(test_five_hops_allowed_six_refused);
  RUN_TEST(test_loop_is_refused);
  RUN_TEST(test_downgrade_and_bad_location_refused);
  RUN_TEST(test_303_turns_post_into_get);
  RUN_TEST(test_credentials_not_sent_cross_host);
  RUN_TEST(test_headers_after_an_empty_slot_are_sent);
  RUN_TEST(test_joined_requires_radio_on);
  return UNITY_END();
}
