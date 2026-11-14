// test_pages_crypto (Phase 8.5, task N4): Pages end-to-end encryption. Every vector in docs/protocol/pages-vectors.json
// (AES-256-GCM, base64, envelopes, tampering, keys), the same file the TypeScript and Python sides check; the device
// behaviour with a key set (encrypted pages in, encrypted replies out, plaintext refused, since mark moves); the page
// flag name ("text") shared with the CLI; the budget entries of the Phase 8 PSRAM users.
#include <stdio.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/companion.h"
#include "budget.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/net.h"
#include "hal/rng_dev.h"
#include "hal/host/minijson.h"
#include "hal/kv.h"
#include "net/aesgcm.h"
#include "net/feeds.h"
#include "net/gsnap.h"
#include "net/ntfy.h"
#include "reader/notes.h"

namespace nt = net::ntfy;
namespace ag = net::aesgcm;
typedef std::vector<uint8_t> Bytes;

static minijson::Value g_vec;

static std::string slurp_vectors() {
  const char* paths[] = {"../docs/protocol/pages-vectors.json", "docs/protocol/pages-vectors.json",
                         "../../docs/protocol/pages-vectors.json", "../../../docs/protocol/pages-vectors.json"};
  for (const char* p : paths) {
    FILE* f = fopen(p, "rb");
    if (!f) continue;
    std::string s;
    char b[1024];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    fclose(f);
    return s;
  }
  return "";
}
static Bytes unhex(const std::string& h) {
  Bytes out;
  for (size_t i = 0; i + 1 < h.size(); i += 2) out.push_back((uint8_t)strtoul(h.substr(i, 2).c_str(), nullptr, 16));
  return out;
}
static std::string str(const minijson::Value* v) { return v ? v->s : std::string("<missing>"); }

static uint8_t g_key[32];
static std::string g_key_b64u;

static std::string g_tmp;
void setUp() {
  nt::reset();
  hal::host::reset_all();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/pcrypto_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  hal::host::fs_set_root(g_tmp.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
}
void tearDown() {
  nt::reset();
  nt::set_reply_observer(nullptr);
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  hal::host::fs_set_root(nullptr);
}

void test_vectors_load() {
  const std::string text = slurp_vectors();
  TEST_ASSERT_TRUE_MESSAGE(!text.empty(), "docs/protocol/pages-vectors.json not found");
  g_vec = minijson::Value();
  TEST_ASSERT_TRUE(minijson::parse(text, g_vec));
  TEST_ASSERT_NOT_NULL(g_vec.get("aes_gcm"));
  const Bytes k = unhex(str(g_vec.get("key_hex")));
  TEST_ASSERT_EQUAL(32, (int)k.size());
  memcpy(g_key, k.data(), 32);
  g_key_b64u = str(g_vec.get("key_b64url"));
}

void test_aes_gcm_vectors() {
  const auto& cases = g_vec.get("aes_gcm")->a;
  TEST_ASSERT_TRUE(cases.size() >= 5);
  for (const auto& c : cases) {
    const std::string name = str(c.get("name"));
    const Bytes key = unhex(str(c.get("key"))), nonce = unhex(str(c.get("nonce"))), aad = unhex(str(c.get("aad")));
    const Bytes pt = unhex(str(c.get("pt"))), ct = unhex(str(c.get("ct"))), tag = unhex(str(c.get("tag")));
    Bytes out(pt.size() + 16);
    TEST_ASSERT_TRUE(ag::seal(key.data(), nonce.data(), aad.data(), aad.size(), pt.data(), pt.size(), out.data()));
    if (!ct.empty()) TEST_ASSERT_EQUAL_MEMORY_MESSAGE(ct.data(), out.data(), ct.size(), name.c_str());
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(tag.data(), out.data() + pt.size(), 16, name.c_str());
    Bytes back(pt.size() + 1);
    TEST_ASSERT_TRUE_MESSAGE(ag::open(key.data(), nonce.data(), aad.data(), aad.size(), out.data(), out.size(), back.data()), name.c_str());
    if (!pt.empty()) TEST_ASSERT_EQUAL_MEMORY_MESSAGE(pt.data(), back.data(), pt.size(), name.c_str());
    // any single flipped bit (ciphertext, tag) or a different aad fails
    Bytes bad = out;
    bad[bad.size() - 1] ^= 1;
    TEST_ASSERT_FALSE_MESSAGE(ag::open(key.data(), nonce.data(), aad.data(), aad.size(), bad.data(), bad.size(), back.data()), name.c_str());
    if (!pt.empty()) {
      bad = out;
      bad[0] ^= 0x80;
      TEST_ASSERT_FALSE(ag::open(key.data(), nonce.data(), aad.data(), aad.size(), bad.data(), bad.size(), back.data()));
    }
    Bytes aad2 = aad;
    aad2.push_back(0);
    TEST_ASSERT_FALSE(ag::open(key.data(), nonce.data(), aad2.data(), aad2.size(), out.data(), out.size(), back.data()));
  }
  uint8_t tiny[8] = {0};
  uint8_t o[8];
  TEST_ASSERT_FALSE_MESSAGE(ag::open(g_key, tiny, nullptr, 0, tiny, 8, o), "shorter than a tag");
}

void test_base64_vectors() {
  for (const auto& c : g_vec.get("base64")->a) {
    const Bytes raw = unhex(str(c.get("hex")));
    const std::string b = str(c.get("b64"));
    TEST_ASSERT_EQUAL_STRING(b.c_str(), ag::b64_encode(raw.data(), raw.size()).c_str());
    std::string back;
    TEST_ASSERT_TRUE(ag::b64_decode(b.data(), b.size(), back));
    TEST_ASSERT_EQUAL_UINT32(raw.size(), back.size());
    if (!raw.empty()) TEST_ASSERT_EQUAL_MEMORY(raw.data(), back.data(), raw.size());
  }
  const uint8_t fb[2] = {0xfb, 0xff};
  TEST_ASSERT_EQUAL_STRING("-_8", ag::b64url_encode(fb, 2).c_str());
  std::string d;
  TEST_ASSERT_TRUE_MESSAGE(ag::b64_decode("-_8", 3, d) && d.size() == 2 && (uint8_t)d[0] == 0xfb, "url-safe, unpadded");
  TEST_ASSERT_FALSE(ag::b64_decode("Zm 8=", 5, d));
  TEST_ASSERT_FALSE(ag::b64_decode("Zm8===", 6, d));
  TEST_ASSERT_FALSE(ag::b64_decode("Z", 1, d));
}

void test_key_strings() {
  uint8_t k[32];
  for (const auto& v : g_vec.get("keys")->get("valid")->a) TEST_ASSERT_TRUE_MESSAGE(nt::key_parse(v.s.c_str(), k), v.s.c_str());
  for (const auto& v : g_vec.get("keys")->get("invalid")->a) TEST_ASSERT_FALSE_MESSAGE(nt::key_parse(v.s.c_str(), k), v.s.c_str());
  TEST_ASSERT_FALSE(nt::key_parse(nullptr, k));
  TEST_ASSERT_TRUE(nt::key_parse(g_key_b64u.c_str(), k));
  TEST_ASSERT_EQUAL_MEMORY(g_key, k, 32);
}

void test_envelope_vectors() {
  for (const auto& e : g_vec.get("envelopes")->a) {
    const std::string name = str(e.get("name")), aad = str(e.get("aad")), plain = str(e.get("plain")), env = str(e.get("envelope"));
    const Bytes nonce = unhex(str(e.get("nonce")));
    TEST_ASSERT_EQUAL_STRING_MESSAGE(env.c_str(), nt::seal_envelope(g_key, nonce.data(), aad.c_str(), plain.data(), plain.size()).c_str(),
                                     name.c_str());
    std::string got;
    TEST_ASSERT_TRUE_MESSAGE(nt::open_envelope(g_key, aad.c_str(), env.data(), env.size(), got), name.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(plain.c_str(), got.c_str(), name.c_str());
  }
  for (const auto& e : g_vec.get("bad_envelopes")->a) {
    const std::string name = str(e.get("name")), aad = str(e.get("aad")), env = str(e.get("envelope"));
    std::string got = "x";
    TEST_ASSERT_FALSE_MESSAGE(nt::open_envelope(g_key, aad.c_str(), env.data(), env.size(), got), name.c_str());
    TEST_ASSERT_TRUE_MESSAGE(got.empty(), name.c_str());
  }
  // a different key does not open a good one
  const std::string good = str(g_vec.get("envelopes")->a[0].get("envelope"));
  uint8_t other[32];
  memcpy(other, g_key, 32);
  other[0] ^= 1;
  std::string got;
  TEST_ASSERT_FALSE(nt::open_envelope(other, nt::kAadPage, good.data(), good.size(), got));
}

// ---------------------------------------------------------------- the device with a key
static const char* kTopic = "sw-0123456789abcdef0123456789abcdef";

static std::string nline(const std::string& id, const std::string& message) {
  std::string m = "\"";
  for (char c : message) {
    if (c == '"' || c == '\\') m += '\\';
    m += c;
  }
  m += '"';
  return "{\"id\":\"" + id + "\",\"time\":1794560400,\"event\":\"message\",\"topic\":\"" + kTopic + "\",\"title\":\"PLAIN TITLE\",\"message\":" + m +
         "}\n";
}
static void configure(bool with_key, const char* key = nullptr) {
  std::string j = std::string("{\"topic\":\"") + kTopic + "\"";
  if (with_key) j += std::string(",\"key\":\"") + (key ? key : g_key_b64u.c_str()) + "\"";
  j += "}";
  TEST_ASSERT_TRUE(hal::kv::set(nt::kSecretNs, nt::kSecretKey, j.c_str()));
}
static std::string page_env(const char* plain, uint8_t salt = 7) {
  uint8_t nonce[12];
  for (int i = 0; i < 12; i++) nonce[i] = (uint8_t)(salt + i);
  return nt::seal_envelope(g_key, nonce, nt::kAadPage, plain, strlen(plain));
}
static std::vector<std::string> g_bodies;
static void observer(const char*, const char* body) { g_bodies.push_back(body); }

void test_config_reads_the_key_and_rejects_a_broken_one() {
  configure(false);
  nt::Config c;
  TEST_ASSERT_TRUE(nt::config(c));
  TEST_ASSERT_FALSE(c.has_key);
  configure(true);
  TEST_ASSERT_TRUE(nt::config(c));
  TEST_ASSERT_TRUE(c.has_key);
  TEST_ASSERT_EQUAL_MEMORY(g_key, c.key, 32);
  configure(true, "AAAA");
  TEST_ASSERT_FALSE_MESSAGE(nt::config(c), "a broken key must not quietly switch encryption off");
  TEST_ASSERT_FALSE(nt::configured());
}

void test_secret_valid() {
  const std::string k = g_key_b64u;
  auto sv = [](const std::string& j) { return nt::secret_valid(j.data(), j.size()); };
  TEST_ASSERT_TRUE(sv(std::string("{\"topic\":\"sw-abc\"}")));
  TEST_ASSERT_TRUE(sv(std::string("{\"topic\":\"sw-abc\",\"base\":\"https://ntfy.example.com\",\"key\":\"") + k + "\"}"));
  TEST_ASSERT_FALSE(sv(std::string("{\"topic\":\"has space\"}")));
  TEST_ASSERT_FALSE(sv(std::string("{\"topic\":\"\"}")));
  TEST_ASSERT_FALSE(sv(std::string("{\"base\":\"https://x.io\"}")));
  TEST_ASSERT_FALSE(sv(std::string("{\"topic\":\"t\",\"base\":\"ftp://x\"}")));
  TEST_ASSERT_FALSE(sv(std::string("{\"topic\":\"t\",\"key\":\"short\"}")));
  TEST_ASSERT_FALSE(sv(std::string("{\"topic\":\"t\",\"key\":12}")));
}

void test_encrypted_page_is_accepted_and_marked() {
  configure(true);
  const std::string env = page_env("{\"v\":1,\"title\":\"Deploy?\",\"body\":\"Ship it\",\"choices\":[\"yes\",\"no\"],\"text\":true,\"from\":\"agent\",\"thread\":\"t1\"}");
  const std::string line = nline("m1", env);
  nt::Page p;
  TEST_ASSERT_TRUE(nt::parse_line(line.data(), line.size(), p, g_key));
  TEST_ASSERT_EQUAL_STRING("Deploy?", p.title);  // from the plaintext inside, not the PLAIN TITLE header
  TEST_ASSERT_EQUAL_STRING("Ship it", p.body);
  TEST_ASSERT_EQUAL(2, p.n_choices);
  TEST_ASSERT_TRUE(p.free_text);
  TEST_ASSERT_TRUE(p.encrypted);
  TEST_ASSERT_EQUAL_STRING("agent", p.from);
  TEST_ASSERT_EQUAL_STRING("t1", p.thread);
  TEST_ASSERT_EQUAL(1, nt::ingest(line.data(), line.size()));
  TEST_ASSERT_TRUE(nt::at(0)->encrypted);
  // the flag survives a save and a load
  nt::reset();
  TEST_ASSERT_TRUE(nt::load());
  TEST_ASSERT_EQUAL(1, nt::count());
  TEST_ASSERT_TRUE(nt::at(0)->encrypted);
}

void test_plaintext_and_foreign_pages_are_refused_when_a_key_is_set() {
  configure(true);
  nt::Page p;
  const std::string plain = nline("m2", "{\"v\":1,\"title\":\"Forged\",\"body\":\"x\"}");
  TEST_ASSERT_FALSE_MESSAGE(nt::parse_line(plain.data(), plain.size(), p, g_key), "plaintext JSON refused with a key");
  const std::string text = nline("m3", "just text");
  TEST_ASSERT_FALSE(nt::parse_line(text.data(), text.size(), p, g_key));
  // a reply envelope replayed onto the page topic (wrong additional data)
  const std::string reply_env = nt::seal_envelope(g_key, (const uint8_t*)"123456789012", nt::kAadReply, "{\"v\":1,\"title\":\"T\"}", 19);
  const std::string rl = nline("m4", reply_env);
  TEST_ASSERT_FALSE(nt::parse_line(rl.data(), rl.size(), p, g_key));
  // an envelope for another key
  uint8_t other[32];
  memcpy(other, g_key, 32);
  other[5] ^= 0x10;
  const std::string el = nline("m5", nt::seal_envelope(other, (const uint8_t*)"123456789012", nt::kAadPage, "{\"v\":1,\"title\":\"T\"}", 19));
  TEST_ASSERT_FALSE(nt::parse_line(el.data(), el.size(), p, g_key));
  // the same through ingest: nothing is added, but the since mark still moves past the refused messages
  const std::string all = plain + text + rl + el;
  TEST_ASSERT_EQUAL(0, nt::ingest(all.data(), all.size()));
  TEST_ASSERT_EQUAL(0, nt::count());
  TEST_ASSERT_EQUAL_STRING("m5", nt::since());
}

void test_without_a_key_envelopes_are_dropped_and_plaintext_still_reads() {
  configure(false);
  const std::string env = nline("m6", page_env("{\"v\":1,\"title\":\"Secret\"}"));
  nt::Page p;
  TEST_ASSERT_FALSE_MESSAGE(nt::parse_line(env.data(), env.size(), p, nullptr), "no key: cannot open it");
  const std::string plain = nline("m7", "{\"v\":1,\"title\":\"Old style\",\"body\":\"b\",\"choices\":[\"a\"]}");
  TEST_ASSERT_TRUE(nt::parse_line(plain.data(), plain.size(), p, nullptr));
  TEST_ASSERT_EQUAL_STRING("Old style", p.title);
  TEST_ASSERT_FALSE(p.encrypted);
  const std::string both = env + plain;
  TEST_ASSERT_EQUAL(1, nt::ingest(both.data(), both.size()));
}

void test_replies_are_encrypted_when_a_key_is_set() {
  configure(true);
  nt::set_reply_observer(observer);
  g_bodies.clear();
  const std::string env = page_env("{\"v\":1,\"title\":\"Deploy?\",\"choices\":[\"yes\",\"no\"],\"thread\":\"t9\"}");
  const std::string line = nline("m8", env);
  TEST_ASSERT_EQUAL(1, nt::ingest(line.data(), line.size()));
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
  (void)nt::reply("m8", 1, nullptr);  // no fixture for the POST: the observer still sees what would be sent
  TEST_ASSERT_EQUAL(1, (int)g_bodies.size());
  const std::string& body = g_bodies[0];
  TEST_ASSERT_TRUE(body.find("\"v\":2") != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(body.find("\"choice\"") == std::string::npos && body.find("\"m8\"") == std::string::npos, "nothing readable on the wire");  // quoted: base64 ciphertext never has a quote, a bare "m8" can occur in it by chance (flaky)
  std::string plain;
  TEST_ASSERT_TRUE(nt::open_envelope(g_key, nt::kAadReply, body.data(), body.size(), plain));
  TEST_ASSERT_TRUE(plain.find("\"re\":\"m8\"") != std::string::npos);
  TEST_ASSERT_TRUE(plain.find("\"choice\":\"no\"") != std::string::npos);
  TEST_ASSERT_TRUE(plain.find("\"thread\":\"t9\"") != std::string::npos);
  TEST_ASSERT_FALSE_MESSAGE(nt::open_envelope(g_key, nt::kAadPage, body.data(), body.size(), plain), "a reply never opens as a page");
  nt::set_reply_observer(nullptr);
}

void test_replies_stay_plaintext_without_a_key() {
  configure(false);
  nt::set_reply_observer(observer);
  g_bodies.clear();
  const std::string line = nline("m9", "{\"v\":1,\"title\":\"Q\",\"choices\":[\"yes\"]}");
  TEST_ASSERT_EQUAL(1, nt::ingest(line.data(), line.size()));
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
  (void)nt::reply("m9", 0, nullptr);
  TEST_ASSERT_EQUAL(1, (int)g_bodies.size());
  TEST_ASSERT_TRUE(g_bodies[0].find("\"choice\":\"yes\"") != std::string::npos);
  nt::set_reply_observer(nullptr);
}

void test_every_reply_has_its_own_nonce() {
  configure(true);
  nt::set_reply_observer(observer);
  g_bodies.clear();
  const std::string l = nline("a1", page_env("{\"v\":1,\"title\":\"Q\",\"choices\":[\"yes\"]}", 1)) +
                        nline("a2", page_env("{\"v\":1,\"title\":\"Q\",\"choices\":[\"yes\"]}", 2));
  TEST_ASSERT_EQUAL(2, nt::ingest(l.data(), l.size()));
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
  (void)nt::reply("a1", 0, nullptr);
  (void)nt::reply("a2", 0, nullptr);
  TEST_ASSERT_EQUAL(2, (int)g_bodies.size());
  auto nonce_of = [](const std::string& b) {
    const size_t p = b.find("\"n\":\"");
    return b.substr(p + 5, 16);
  };
  TEST_ASSERT_TRUE(nonce_of(g_bodies[0]) != nonce_of(g_bodies[1]));
  nt::set_reply_observer(nullptr);
}

void test_nonces_ignore_the_ship_random_seed() {
  configure(true);
  nt::set_reply_observer(observer);
  g_bodies.clear();
  const std::string l = nline("a1", page_env("{\"v\":1,\"title\":\"Q\",\"choices\":[\"yes\"]}", 1)) +
                        nline("a2", page_env("{\"v\":1,\"title\":\"Q\",\"choices\":[\"yes\"]}", 2));
  TEST_ASSERT_EQUAL(2, nt::ingest(l.data(), l.size()));
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
  hal::rng::seed(1);
  (void)nt::reply("a1", 0, nullptr);
  hal::rng::seed(1);  // same ship.random seed again: a seeded nonce would repeat
  (void)nt::reply("a2", 0, nullptr);
  TEST_ASSERT_EQUAL(2, (int)g_bodies.size());
  auto nonce_of = [](const std::string& b) {
    const size_t p = b.find("\"n\":\"");
    return b.substr(p + 5, 16);
  };
  TEST_ASSERT_TRUE(nonce_of(g_bodies[0]) != nonce_of(g_bodies[1]));
  nt::set_reply_observer(nullptr);
}

// ---------------------------------------------------------------- one name for the free-text flag
void test_free_text_flag_is_text_across_cli_and_device() {
  TEST_ASSERT_EQUAL_STRING("text", str(g_vec.get("free_text_flag")).c_str());
  // the page the CLI builds (pinned in the vectors; drydock/tests/test_page_crypto.py builds it from the same args)
  const auto* cp = g_vec.get("cli_page");
  const std::string wire = str(cp->get("wire"));
  const std::string line = nline("c1", wire);
  nt::Page p;
  configure(false);
  TEST_ASSERT_TRUE(nt::parse_line(line.data(), line.size(), p, nullptr));
  const auto* ex = cp->get("expect");
  TEST_ASSERT_EQUAL_STRING(str(ex->get("title")).c_str(), p.title);
  TEST_ASSERT_EQUAL_STRING(str(ex->get("from")).c_str(), p.from);
  TEST_ASSERT_EQUAL_STRING(str(ex->get("thread")).c_str(), p.thread);
  TEST_ASSERT_EQUAL((int)ex->get("choices")->a.size(), p.n_choices);
  TEST_ASSERT_TRUE_MESSAGE(p.free_text, "a page from the CLI with text:true is a free-text page");
  for (const auto& c : g_vec.get("page_parse")->a) {
    const std::string l = nline("c2", str(c.get("wire")));
    nt::Page q;
    TEST_ASSERT_TRUE(nt::parse_line(l.data(), l.size(), q, nullptr));
    TEST_ASSERT_EQUAL_MESSAGE(c.get("free_text")->b ? 1 : 0, q.free_text ? 1 : 0, str(c.get("name")).c_str());
  }
}

// ---------------------------------------------------------------- budget entries
static_assert(budget::PAGES_MAX_ENTRIES == net::ntfy::kMaxPages, "Pages inbox size");
static_assert(sizeof(net::ntfy::Page) * net::ntfy::kMaxPages <= budget::PAGES_TABLE_PSRAM, "Pages table budget");
static_assert(budget::PAGES_POLL_MAX == net::ntfy::kMaxPoll, "Pages poll cap");
static_assert(budget::FEEDS_FEED_READ_MAX == net::feeds::kMaxFeedBytes, "feeds read cap");
static_assert(budget::FEEDS_NEWS_DOC_MAX == net::feeds::kMaxNewsDoc, "news doc cap");
static_assert(budget::GSNAP_DOC_MAX == net::gsnap::kMaxDoc, "gsnap doc cap");
static_assert(::reader::notes::MAX_NOTES * 66 <= budget::NOTES_TITLE_TABLE_BYTES, "notes title table (500 * 66 B)");
static_assert(apps::companion::kMaxItems * 224 <= budget::COMPANION_ITEMS_MAX_BYTES, "companion items table");

void test_budget_entries_are_named() {
  TEST_ASSERT_TRUE(budget::LOCK_GITHUB_BODY_MAX >= 64 * 1024);
  TEST_ASSERT_TRUE(budget::PAGES_INBOX_FILE_MAX > budget::PAGES_TABLE_PSRAM);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_vectors_load);
  RUN_TEST(test_aes_gcm_vectors);
  RUN_TEST(test_base64_vectors);
  RUN_TEST(test_key_strings);
  RUN_TEST(test_envelope_vectors);
  RUN_TEST(test_config_reads_the_key_and_rejects_a_broken_one);
  RUN_TEST(test_secret_valid);
  RUN_TEST(test_encrypted_page_is_accepted_and_marked);
  RUN_TEST(test_plaintext_and_foreign_pages_are_refused_when_a_key_is_set);
  RUN_TEST(test_without_a_key_envelopes_are_dropped_and_plaintext_still_reads);
  RUN_TEST(test_replies_are_encrypted_when_a_key_is_set);
  RUN_TEST(test_replies_stay_plaintext_without_a_key);
  RUN_TEST(test_every_reply_has_its_own_nonce);
  RUN_TEST(test_nonces_ignore_the_ship_random_seed);
  RUN_TEST(test_free_text_flag_is_text_across_cli_and_device);
  RUN_TEST(test_budget_entries_are_named);
  return UNITY_END();
}
