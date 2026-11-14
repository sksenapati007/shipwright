// test_url (Phase 5, task 5A): relative URL resolution, fragment stripping, non-http(s) rejection.
#include <string.h>
#include <unity.h>

#include "net/http_util.h"

void setUp() {}
void tearDown() {}

static void expect(const char* base, const char* ref, const char* want) {
  char out[net::kMaxUrl];
  TEST_ASSERT_TRUE_MESSAGE(net::resolve_url(base, ref, out, sizeof out), ref);
  TEST_ASSERT_EQUAL_STRING(want, out);
}
static void reject(const char* base, const char* ref) {
  char out[net::kMaxUrl] = "x";
  TEST_ASSERT_FALSE_MESSAGE(net::resolve_url(base, ref, out, sizeof out), ref);
  TEST_ASSERT_EQUAL_STRING("", out);
}

static const char* B = "http://Example.com/a/b/c.html?x=1#top";

void test_relative_paths() {
  expect(B, "d.html", "http://example.com/a/b/d.html");
  expect(B, "./d.html", "http://example.com/a/b/d.html");
  expect(B, "../a", "http://example.com/a/a");
  expect(B, "../../x/y", "http://example.com/x/y");
  expect(B, "../../../../x", "http://example.com/x");  // cannot climb above the root
  expect(B, "sub/", "http://example.com/a/b/sub/");
  expect("https://h.org", "page", "https://h.org/page");
}
void test_absolute_path_and_network_path() {
  expect(B, "/root/p?q=2", "http://example.com/root/p?q=2");
  expect(B, "//cdn.net/lib.js", "http://cdn.net/lib.js");
  expect("https://e.com/x", "//Cdn.NET/y", "https://cdn.net/y");
}
void test_query_only_and_fragments() {
  expect(B, "?q=9", "http://example.com/a/b/c.html?q=9");
  expect(B, "#frag", "http://example.com/a/b/c.html?x=1");
  expect(B, "e.html#sec", "http://example.com/a/b/e.html");
  expect(B, "e.html?a=b#sec", "http://example.com/a/b/e.html?a=b");
  expect(B, "https://other.org/p#z", "https://other.org/p");
}
void test_absolute_refs() {
  expect(B, "HTTPS://Other.ORG/Path", "https://other.org/Path");
  expect(B, "http://h.com", "http://h.com/");
  expect(B, "http://h.com?q=1", "http://h.com/?q=1");
  expect(B, "http://h.com/a/./b/../c", "http://h.com/a/c");
}
void test_non_http_rejected() {
  reject(B, "mailto:a@b.c");
  reject(B, "javascript:alert(1)");
  reject(B, "file:///etc/passwd");
  reject(B, "ftp://h.com/x");
  reject(B, "data:text/plain,hi");
  reject(B, "http://");
  reject(B, "http:///path");
  reject("ftp://h.com/", "x.html");  // base is not http(s)
  reject(B, "a b");                  // whitespace inside
  reject(B, "a\nb");
}
void test_overflow() {
  char out[16];
  TEST_ASSERT_FALSE(net::resolve_url(B, "/a/very/long/path/that/does/not/fit", out, sizeof out));
  char longref[700];
  memset(longref, 'a', sizeof longref - 1);
  longref[sizeof longref - 1] = 0;
  char big[net::kMaxUrl];
  TEST_ASSERT_FALSE(net::resolve_url(B, longref, big, sizeof big));
}
void test_next_hop() {
  char out[net::kMaxUrl];
  TEST_ASSERT_EQUAL_INT((int)net::Hop::Ok, (int)net::next_hop("https://a.test/x/y", "../z", 0, out, sizeof out));
  TEST_ASSERT_EQUAL_STRING("https://a.test/z", out);
  TEST_ASSERT_EQUAL_INT((int)net::Hop::Ok, (int)net::next_hop("http://a.test/", "https://b.test/", 4, out, sizeof out));  // upgrade is fine
  TEST_ASSERT_EQUAL_INT((int)net::Hop::TooMany, (int)net::next_hop("https://a.test/", "/x", net::kMaxRedirects, out, sizeof out));
  TEST_ASSERT_EQUAL_INT((int)net::Hop::Bad, (int)net::next_hop("https://a.test/", "", 0, out, sizeof out));
  TEST_ASSERT_EQUAL_INT((int)net::Hop::Bad, (int)net::next_hop("https://a.test/", "mailto:x@y", 0, out, sizeof out));
  TEST_ASSERT_EQUAL_INT((int)net::Hop::Bad, (int)net::next_hop("https://a.test/", "http://a.test/", 0, out, sizeof out));  // downgrade
  TEST_ASSERT_TRUE(net::is_redirect_status(308));
  TEST_ASSERT_FALSE(net::is_redirect_status(304));
  TEST_ASSERT_TRUE(net::redirect_keeps_method(307));
  TEST_ASSERT_FALSE(net::redirect_keeps_method(302));
}

void test_is_http_url() {
  TEST_ASSERT_TRUE(net::is_http_url("http://a.b"));
  TEST_ASSERT_TRUE(net::is_http_url("HTTPS://a.b/x"));
  TEST_ASSERT_FALSE(net::is_http_url("https://"));
  TEST_ASSERT_FALSE(net::is_http_url("ftp://a.b"));
  TEST_ASSERT_FALSE(net::is_http_url("/rel"));
  TEST_ASSERT_FALSE(net::is_http_url(nullptr));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_relative_paths);
  RUN_TEST(test_absolute_path_and_network_path);
  RUN_TEST(test_query_only_and_fragments);
  RUN_TEST(test_absolute_refs);
  RUN_TEST(test_non_http_rejected);
  RUN_TEST(test_overflow);
  RUN_TEST(test_is_http_url);
  RUN_TEST(test_next_hop);
  return UNITY_END();
}
