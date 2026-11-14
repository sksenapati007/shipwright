// test_secrets (Phase 8, task 8A): the account part of sys::secrets: set / list / delete, the 6-account and 384-byte
// limits, name rules, a listing that never carries the token, and a full kv store reported as NoSpace.
#include <string.h>
#include <string>
#include <unity.h>

#include "hal/host/hooks.h"
#include "hal/kv.h"
#include "sys/secrets.h"

namespace sec = sys::secrets;
using sec::Result;

void setUp() { hal::host::reset_all(); }
void tearDown() {}

static std::string val(const char* label, const char* host, const char* token) {
  return std::string("{\"label\":\"") + label + "\",\"hosts\":[\"" + host +
         "\"],\"header\":\"Authorization\",\"prefix\":\"Bearer \",\"token\":\"" + token + "\",\"added\":1700000000}";
}

void test_name_rules() {
  TEST_ASSERT_TRUE(sec::acct_name_ok("acct.github"));      // 5 + 6
  TEST_ASSERT_TRUE(sec::acct_name_ok("acct.a"));
  TEST_ASSERT_TRUE(sec::acct_name_ok("acct.abcde_1234"));  // 5 + 10, the NVS key ceiling
  TEST_ASSERT_FALSE(sec::acct_name_ok("acct.abcde_12345"));
  TEST_ASSERT_FALSE(sec::acct_name_ok("acct."));
  TEST_ASSERT_FALSE(sec::acct_name_ok("acct.Git"));
  TEST_ASSERT_FALSE(sec::acct_name_ok("acct.a-b"));
  TEST_ASSERT_FALSE(sec::acct_name_ok("acct.a.b"));
  TEST_ASSERT_FALSE(sec::acct_name_ok("wifi.0"));
  TEST_ASSERT_FALSE(sec::acct_name_ok("pages"));
  TEST_ASSERT_FALSE(sec::acct_name_ok(nullptr));
  TEST_ASSERT_EQUAL(Result::BadName, sec::acct_set("acct.Bad", val("x", "h.com", "t").c_str()));
  TEST_ASSERT_EQUAL(0, sec::acct_count());
}

void test_set_list_delete() {
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.zeta", val("Zeta", "z.example.com", "tok-z").c_str()));
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.github", val("GitHub", "api.github.com", "ghp_secret").c_str()));
  TEST_ASSERT_EQUAL_INT(2, sec::acct_count());
  TEST_ASSERT_TRUE(sec::acct_exists("acct.github"));
  TEST_ASSERT_FALSE(sec::acct_exists("acct.nope"));
  sec::Account a[6];
  TEST_ASSERT_EQUAL_INT(2, sec::acct_list(a, 6));
  TEST_ASSERT_EQUAL_STRING("acct.github", a[0].name);  // sorted by name
  TEST_ASSERT_EQUAL_STRING("GitHub", a[0].label);
  TEST_ASSERT_EQUAL_STRING("api.github.com", a[0].host);
  TEST_ASSERT_EQUAL_INT(1, a[0].hosts);
  TEST_ASSERT_EQUAL_INT64(1700000000, a[0].added);
  TEST_ASSERT_EQUAL_STRING("acct.zeta", a[1].name);
  // update in place keeps the count
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.github", val("GitHub 2", "api.github.com", "ghp_new").c_str()));
  TEST_ASSERT_EQUAL_INT(2, sec::acct_count());
  TEST_ASSERT_EQUAL_INT(2, sec::acct_list(a, 6));
  TEST_ASSERT_EQUAL_STRING("GitHub 2", a[0].label);
  TEST_ASSERT_EQUAL_INT(1, sec::acct_list(a, 1));  // max respected
  TEST_ASSERT_TRUE(sec::acct_del("acct.github"));
  TEST_ASSERT_FALSE(sec::acct_del("acct.github"));
  TEST_ASSERT_FALSE(sec::acct_del("wifi.0"));
  TEST_ASSERT_EQUAL_INT(1, sec::acct_count());
}

void test_wifi_and_pages_are_not_accounts() {
  TEST_ASSERT_EQUAL(Result::Ok, sec::wifi_save("Home", "password123"));
  TEST_ASSERT_TRUE(hal::kv::set(sec::kNs, "pages", "{\"base\":\"https://ntfy.sh\",\"topic\":\"abc\"}"));
  TEST_ASSERT_EQUAL_INT(0, sec::acct_count());
  sec::Account a[6];
  TEST_ASSERT_EQUAL_INT(0, sec::acct_list(a, 6));
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.one", val("One", "one.example", "t1").c_str()));
  TEST_ASSERT_EQUAL_INT(1, sec::acct_count());
  TEST_ASSERT_EQUAL_INT(1, sec::wifi_count());
}

void test_six_account_limit() {
  const char* names[] = {"acct.a1", "acct.a2", "acct.a3", "acct.a4", "acct.a5", "acct.a6"};
  for (const char* n : names) TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set(n, val(n, "h.example", "tk").c_str()));
  TEST_ASSERT_EQUAL_INT(6, sec::acct_count());
  TEST_ASSERT_EQUAL(Result::TooMany, sec::acct_set("acct.a7", val("7", "h.example", "tk").c_str()));
  TEST_ASSERT_FALSE(sec::acct_exists("acct.a7"));
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.a3", val("three", "h.example", "tk2").c_str()));  // update is fine
  TEST_ASSERT_TRUE(sec::acct_del("acct.a1"));
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.a7", val("7", "h.example", "tk").c_str()));
  TEST_ASSERT_TRUE(strlen(sec::message(Result::TooMany)) > 0);
}

void test_384_byte_limit() {
  // Build a value of exactly n bytes by padding the token.
  auto sized = [](size_t n) {
    std::string base = val("L", "h.example", "");
    std::string v = val("L", "h.example", std::string(n - base.size(), 'x').c_str());
    TEST_ASSERT_EQUAL_UINT(n, v.size());
    return v;
  };
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.edge", sized(384).c_str()));
  char back[420];
  TEST_ASSERT_TRUE(hal::kv::get(sec::kNs, "acct.edge", back, sizeof back));
  TEST_ASSERT_EQUAL_UINT(384, strlen(back));
  TEST_ASSERT_EQUAL(Result::TooBig, sec::acct_set("acct.over", sized(385).c_str()));
  TEST_ASSERT_FALSE(sec::acct_exists("acct.over"));
  // the builder reports TooBig for a token that cannot fit
  TEST_ASSERT_EQUAL(Result::TooBig, sec::acct_put_bearer("acct.big", "L", "h.example", std::string(400, 'y').c_str(), 0));
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_put_bearer("acct.ok", "Label", "h.example", std::string(200, 'y').c_str(), 5));
}

void test_value_validation() {
  TEST_ASSERT_EQUAL(Result::BadValue, sec::acct_set("acct.x", ""));
  TEST_ASSERT_EQUAL(Result::BadValue, sec::acct_set("acct.x", "not json"));
  TEST_ASSERT_EQUAL(Result::BadValue, sec::acct_set("acct.x", "{\"label\":\"L\",\"hosts\":[\"h\"]}"));          // no token
  TEST_ASSERT_EQUAL(Result::BadValue, sec::acct_set("acct.x", "{\"label\":\"L\",\"hosts\":[\"h\"],\"token\":\"\"}"));
  TEST_ASSERT_EQUAL(Result::BadValue, sec::acct_set("acct.x", "{\"label\":\"L\",\"hosts\":[],\"token\":\"t\"}"));  // no host
  TEST_ASSERT_EQUAL(Result::BadValue, sec::acct_set("acct.x", "{\"label\":\"L\",\"token\":\"t\"}"));
  TEST_ASSERT_EQUAL(Result::BadValue, sec::acct_set("acct.x", nullptr));
  TEST_ASSERT_EQUAL_INT(0, sec::acct_count());
}

void test_list_never_returns_token() {
  const char* tok = "ghp_SUPERSECRETTOKEN123456";
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.github", val("GitHub", "api.github.com", tok).c_str()));
  sec::Account a[6];
  memset(a, 0, sizeof a);
  const int n = sec::acct_list(a, 6);
  TEST_ASSERT_EQUAL_INT(1, n);
  const std::string raw((const char*)a, sizeof a);  // every byte of the output array
  TEST_ASSERT_TRUE(raw.find("SUPERSECRET") == std::string::npos);
  TEST_ASSERT_TRUE(raw.find("ghp_") == std::string::npos);
  TEST_ASSERT_TRUE(raw.find("Bearer") == std::string::npos);
}

void test_hosts_count_and_escapes() {
  TEST_ASSERT_EQUAL(Result::Ok,
                    sec::acct_set("acct.multi", "{\"label\":\"Quo\\\"te\",\"hosts\":[\"a.example\", \"b.example\",\"c.example\"],"
                                                "\"token\":\"t\"}"));
  sec::Account a[6];
  TEST_ASSERT_EQUAL_INT(1, sec::acct_list(a, 6));
  TEST_ASSERT_EQUAL_INT(3, a[0].hosts);
  TEST_ASSERT_EQUAL_STRING("a.example", a[0].host);
  TEST_ASSERT_EQUAL_STRING("Quo\"te", a[0].label);
  TEST_ASSERT_EQUAL_INT64(0, a[0].added);
}

void test_put_bearer_builds_the_plan_record() {
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_put_bearer("acct.github", "GitHub", "api.github.com", "gho_abc", 1234));
  char v[420];
  TEST_ASSERT_TRUE(hal::kv::get(sec::kNs, "acct.github", v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("{\"label\":\"GitHub\",\"hosts\":[\"api.github.com\"],\"header\":\"Authorization\","
                           "\"prefix\":\"Bearer \",\"token\":\"gho_abc\",\"added\":1234}",
                           v);
  TEST_ASSERT_EQUAL(Result::BadValue, sec::acct_put_bearer("acct.github", "GitHub", "api.github.com", "", 0));
  TEST_ASSERT_EQUAL(Result::BadName, sec::acct_put_bearer("github", "GitHub", "api.github.com", "t", 0));
}

void test_kv_full_is_reported() {
  hal::host::kv_set_limit(2);
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.a", val("A", "h.example", "t").c_str()));
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.b", val("B", "h.example", "t").c_str()));
  TEST_ASSERT_EQUAL(Result::NoSpace, sec::acct_set("acct.c", val("C", "h.example", "t").c_str()));
  TEST_ASSERT_FALSE(sec::acct_exists("acct.c"));
  TEST_ASSERT_EQUAL(Result::NoSpace, sec::acct_put_bearer("acct.d", "D", "h.example", "t", 0));
  TEST_ASSERT_EQUAL_STRING("Storage full", sec::message(Result::NoSpace));
  // an update of an existing entry still works when full
  TEST_ASSERT_EQUAL(Result::Ok, sec::acct_set("acct.a", val("A2", "h.example", "t2").c_str()));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_name_rules);
  RUN_TEST(test_set_list_delete);
  RUN_TEST(test_wifi_and_pages_are_not_accounts);
  RUN_TEST(test_six_account_limit);
  RUN_TEST(test_384_byte_limit);
  RUN_TEST(test_value_validation);
  RUN_TEST(test_list_never_returns_token);
  RUN_TEST(test_hosts_count_and_escapes);
  RUN_TEST(test_put_bearer_builds_the_plan_record);
  RUN_TEST(test_kv_full_is_reported);
  return UNITY_END();
}
