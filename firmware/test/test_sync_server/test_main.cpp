// test_sync_server (Phase 6, task 6A): the Harbor sync server over an in-memory transport and a temp card. HELLO, LIST,
// PUT with acks / resume / CRC failure, GET with offset and backpressure, DELETE, every path rejection, the .lua cap,
// secret rules (NVS full, SECRET_LIST never echoes a token), TIME, safe mode, perf boost, BLE vs light sleep.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "hal/host/hooks.h"
#include "hal/host/minijson.h"
#include "sync/codec.h"
#include "sync/server.h"
#include "sys/fsutil.h"
#include "sys/perf.h"
#include "sys/powerlog.h"
#include "sys/radio.h"
#include "sys/safemode.h"
#include "sys/secrets.h"
#include "sys/settings.h"

namespace H = hal::host;
using hsync::Server;

static char kSd[64];
static void sh(const std::string& c) { (void)!system(c.c_str()); }

// ---- the in-memory transport -------------------------------------------------------------------------------------
struct Bus {
  std::vector<std::vector<uint8_t>> out;
  int fail_after = -1;  // accept this many more frames, then refuse (backpressure); -1 = never
  int accepted = 0;
};
static Bus g_bus;
static Server* g_srv;
static int g_mtu = 512;

static bool bus_send(void*, const uint8_t* p, size_t n) {
  if (g_bus.fail_after >= 0 && g_bus.accepted >= g_bus.fail_after) return false;
  g_bus.accepted++;
  g_bus.out.emplace_back(p, p + n);
  return true;
}

struct Msg {
  uint8_t op, flags;
  uint16_t rid;
  std::string payload;
  bool err() const { return flags & hsync::kErr; }
};

// Joins MORE chains of the same op/rid in the captured outgoing frames.
static std::vector<Msg> messages() {
  std::vector<Msg> v;
  bool open = false;
  for (const auto& fr : g_bus.out) {
    TEST_ASSERT_TRUE_MESSAGE((int)fr.size() <= g_mtu - 3, "frame exceeds mtu-3");
    hsync::Frame f;
    TEST_ASSERT_TRUE(hsync::decode(fr.data(), fr.size(), &f));
    if (!open) v.push_back({f.op, (uint8_t)(f.flags & ~hsync::kMore), f.rid, std::string()});
    v.back().payload.append((const char*)f.payload, f.len);
    v.back().flags = (uint8_t)(f.flags & ~hsync::kMore);
    open = (f.flags & hsync::kMore) != 0;
  }
  return v;
}

static void rx_frame(uint8_t op, uint8_t flags, uint16_t rid, const void* p, size_t n) {
  uint8_t buf[700];
  const size_t k = hsync::encode(op, flags, rid, (const uint8_t*)p, n, buf, sizeof buf);
  TEST_ASSERT_TRUE(k > 0);
  g_srv->on_rx(buf, k);
}
// A control request, split at the MTU like Harbor would.
static void req(uint8_t op, uint16_t rid, const std::string& json) {
  struct Ctx {
  } c;
  hsync::split(
      op, 0, rid, (const uint8_t*)json.data(), json.size(), g_mtu,
      [](void*, const uint8_t* f, size_t n) {
        g_srv->on_rx(f, n);
        return true;
      },
      &c);
}
static Msg ask(uint8_t op, uint16_t rid, const std::string& json) {
  g_bus.out.clear();
  req(op, rid, json);
  auto m = messages();
  TEST_ASSERT_TRUE_MESSAGE(!m.empty(), "no response");
  return m.back();
}
static std::string code_of(const Msg& m) {
  minijson::Value v;
  if (!m.err() || !minijson::parse(m.payload, v) || !v.get("code")) return "";
  return v.get("code")->s;
}
static void expect_err(const Msg& m, const char* code) {
  TEST_ASSERT_TRUE_MESSAGE(m.err(), m.payload.c_str());
  TEST_ASSERT_EQUAL_STRING(code, code_of(m).c_str());
}
static void expect_ok(const Msg& m) { TEST_ASSERT_FALSE_MESSAGE(m.err(), m.payload.c_str()); }
static minijson::Value parse(const std::string& s) {
  minijson::Value v;
  TEST_ASSERT_TRUE_MESSAGE(minijson::parse(s, v), s.c_str());
  return v;
}

#define NUM_EQ(expected, actual) TEST_ASSERT_EQUAL_INT64((int64_t)(expected), (int64_t)(actual))

static std::string num(double d) {
  char b[40];
  snprintf(b, sizeof b, "%.0f", d);
  return b;
}
static std::string put_begin_json(const std::string& path, size_t size, uint32_t crc) {
  return "{\"path\":\"" + path + "\",\"size\":" + num((double)size) + ",\"crc\":" + num(crc) + "}";
}
static std::vector<uint8_t> pattern(size_t n, int seed = 1) {
  std::vector<uint8_t> v(n);
  uint32_t x = 2463534242u + seed;
  for (auto& b : v) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    b = (uint8_t)x;
  }
  return v;
}
static std::string slurp(const char* path) {
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return "<missing>";
  std::string s;
  char b[1024];
  size_t n;
  while ((n = hal::fs::read(f, b, sizeof b)) > 0) s.append(b, n);
  hal::fs::close(f);
  return s;
}
static void write_file(const char* path, const std::string& data) {
  TEST_ASSERT_TRUE(sys::fsutil::write_atomic(path, data.data(), data.size()));
}
static void start(int mtu = 512) {
  g_mtu = mtu;
  hsync::Config c;
  c.send = bus_send;
  c.mtu = mtu;
  c.name = "Shipwright-A1B2";
  c.id = "AA:BB:CC:DD:A1:B2";
  TEST_ASSERT_TRUE(g_srv->begin(c) == hsync::Start::Ok);
  g_bus.out.clear();
}

// Sends the whole PUT: BEGIN, data in `chunk` pieces, END. Returns the END response. Collects acks in *acks.
static Msg do_put(const std::string& path, const std::vector<uint8_t>& data, uint32_t crc, size_t from = 0, size_t chunk = 500,
                  std::vector<uint32_t>* acks = nullptr, uint16_t rid = 21) {
  for (size_t off = from; off < data.size(); off += chunk) {
    const size_t n = data.size() - off < chunk ? data.size() - off : chunk;
    rx_frame(hsync::kPutData, 0, rid, data.data() + off, n);
  }
  if (acks)
    for (const auto& m : messages())
      if (m.op == hsync::kPutAck) {
        TEST_ASSERT_EQUAL_UINT32(4, m.payload.size());
        const uint8_t* p = (const uint8_t*)m.payload.data();
        acks->push_back(p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24));
      }
  (void)crc;
  return ask(hsync::kPutEnd, 22, "{}");
}

static uint64_t g_fake_free = 0;
static uint64_t fake_free() { return g_fake_free; }

void setUp() {
  H::reset_all();
  sys::radio::reset();
  sys::safemode::reset();
  sys::perf::reset();
  sys::settings::reset();
  if (!kSd[0]) snprintf(kSd, sizeof kSd, "/tmp/sw_test_sync_sd_%d", (int)getpid());
  sh(std::string("rm -rf '") + kSd + "'; mkdir -p '" + kSd + "'");
  H::fs_set_root(kSd);
  hal::fs::mount();
  g_bus = Bus();
  g_mtu = 512;
  g_srv = new Server();
}
void tearDown() {
  delete g_srv;
  g_srv = nullptr;
  sh(std::string("rm -rf '") + kSd + "'");
}

// ---- HELLO / basics ----------------------------------------------------------------------------------------------
void test_hello_fields() {
  start();
  H::advance_ms(1000);
  H::power_set_battery({true, 87, 4000, false});
  hal::clock::set(1760000000);
  const Msg m = ask(hsync::kHello, 1, "{\"proto\":1,\"app\":\"harbor/1.0\"}");
  TEST_ASSERT_EQUAL_UINT8(hsync::kHello, m.op);
  TEST_ASSERT_EQUAL_UINT8(hsync::kResp, m.flags);
  TEST_ASSERT_EQUAL_UINT16(1, m.rid);
  const auto v = parse(m.payload);
  NUM_EQ(1, v.get("proto")->n);
  TEST_ASSERT_EQUAL_STRING("0.0.1", v.get("fw")->s.c_str());
  TEST_ASSERT_EQUAL_STRING("x4c", v.get("board")->s.c_str());
  TEST_ASSERT_NOT_NULL(v.get("panel"));
  TEST_ASSERT_EQUAL_STRING("AA:BB:CC:DD:A1:B2", v.get("id")->s.c_str());
  TEST_ASSERT_EQUAL_STRING("Shipwright-A1B2", v.get("name")->s.c_str());
  NUM_EQ(512, v.get("mtu")->n);
  NUM_EQ(87, v.get("batt")->n);
  TEST_ASSERT_FALSE(v.get("charging")->b);
  TEST_ASSERT_TRUE(v.get("time")->n >= 1760000000);
  TEST_ASSERT_TRUE(v.get("free_kb")->n > 0);
  NUM_EQ(65536, v.get("window")->n);
}

void test_hello_bad_proto_and_garbage() {
  start();
  expect_err(ask(hsync::kHello, 1, "{\"proto\":2}"), "unsupported");
  expect_err(ask(hsync::kHello, 2, "{}"), "bad_request");
  expect_err(ask(hsync::kHello, 3, "not json"), "bad_request");
  expect_err(ask(0x7E, 4, "{}"), "unsupported");
  expect_err(ask(hsync::kPutAck, 5, "{}"), "unsupported");  // device-to-host ops are not requests
}

void test_short_and_response_frames_ignored() {
  start();
  const uint8_t two[2] = {1, 0};
  g_srv->on_rx(two, 2);
  uint8_t buf[16];
  const size_t n = hsync::encode(hsync::kHello, hsync::kResp, 3, (const uint8_t*)"{}", 2, buf, sizeof buf);
  g_srv->on_rx(buf, n);
  TEST_ASSERT_TRUE(g_bus.out.empty());
}

void test_begin_config_checks_and_not_started() {
  Server s;
  hsync::Config c;
  TEST_ASSERT_TRUE(s.begin(c) == hsync::Start::BadConfig);  // no send callback
  c.send = bus_send;
  c.mtu = 10;
  TEST_ASSERT_TRUE(s.begin(c) == hsync::Start::BadConfig);
  uint8_t buf[16];
  const size_t n = hsync::encode(hsync::kHello, 0, 1, (const uint8_t*)"{\"proto\":1}", 11, buf, sizeof buf);
  s.on_rx(buf, n);  // not begun: ignored
  TEST_ASSERT_TRUE(g_bus.out.empty());
}

// ---- LIST --------------------------------------------------------------------------------------------------------
static std::vector<minijson::Value> lines(const std::string& payload) {
  std::vector<minijson::Value> out;
  size_t i = 0;
  while (i < payload.size()) {
    size_t j = payload.find('\n', i);
    if (j == std::string::npos) j = payload.size();
    if (j > i) out.push_back(parse(payload.substr(i, j - i)));
    i = j + 1;
  }
  return out;
}

void test_list_json_lines_hides_part_files() {
  start();
  write_file("/books/a.epub", std::string(10, 'x'));
  write_file("/books/we\"ird.txt", "hi");
  write_file("/books/x.1234.part", "partial");
  hal::fs::mkdirs("/books/sub");
  const Msg m = ask(hsync::kList, 4, "{\"dir\":\"/books\"}");
  expect_ok(m);
  TEST_ASSERT_EQUAL_UINT8(hsync::kList, m.op);
  const auto ls = lines(m.payload);
  TEST_ASSERT_EQUAL_UINT32(3, ls.size());
  bool saw_a = false, saw_dir = false, saw_q = false;
  for (const auto& l : ls) {
    if (l.get("n")->s == "a.epub") saw_a = l.get("s")->n == 10 && !l.get("d")->b;
    if (l.get("n")->s == "sub") saw_dir = l.get("d")->b;
    if (l.get("n")->s == "we\"ird.txt") saw_q = true;
  }
  TEST_ASSERT_TRUE(saw_a && saw_dir && saw_q);
}

void test_list_multi_frame_at_small_mtu() {
  start(23);
  for (int i = 0; i < 40; i++) {
    char p[64];
    snprintf(p, sizeof p, "/books/book_number_%02d.epub", i);
    write_file(p, "z");
  }
  g_bus.out.clear();
  req(hsync::kList, 8, "{\"dir\":\"/books\"}");
  size_t more = 0;
  for (const auto& fr : g_bus.out) more += (fr[1] & hsync::kMore) != 0;
  TEST_ASSERT_TRUE(g_bus.out.size() > 10);
  TEST_ASSERT_EQUAL_UINT32(g_bus.out.size() - 1, more);  // every frame but the last carries MORE
  const auto m = messages();
  TEST_ASSERT_EQUAL_UINT32(1, m.size());
  TEST_ASSERT_EQUAL_UINT32(40, lines(m[0].payload).size());
}

void test_list_empty_missing_and_bad_dirs() {
  start();
  hal::fs::mkdirs("/cache");
  const Msg e = ask(hsync::kList, 1, "{\"dir\":\"/cache\"}");
  expect_ok(e);
  TEST_ASSERT_EQUAL_UINT32(0, e.payload.size());
  expect_err(ask(hsync::kList, 2, "{\"dir\":\"/books/none\"}"), "not_found");
  expect_err(ask(hsync::kList, 3, "{\"dir\":\"/etc\"}"), "bad_path");
  expect_err(ask(hsync::kList, 4, "{\"dir\":\"/books/../x\"}"), "bad_path");
  expect_err(ask(hsync::kList, 5, "{\"dir\":\"/\"}"), "bad_path");
  expect_err(ask(hsync::kList, 6, "{}"), "bad_request");
}

// ---- trust boundary ----------------------------------------------------------------------------------------------
void test_path_ok_table() {
  TEST_ASSERT_TRUE(hsync::path_ok("/books/a.epub"));
  TEST_ASSERT_TRUE(hsync::path_ok("/ships/art/x.sbm"));
  TEST_ASSERT_TRUE(hsync::path_ok("/data/weather.json"));
  TEST_ASSERT_TRUE(hsync::path_ok("/cache/x"));
  TEST_ASSERT_TRUE(hsync::path_ok("/update/fw.bin"));
  TEST_ASSERT_FALSE(hsync::path_ok(nullptr));
  TEST_ASSERT_FALSE(hsync::path_ok(""));
  TEST_ASSERT_FALSE(hsync::path_ok("books/a"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books/"));
  TEST_ASSERT_FALSE(hsync::path_ok("/log.txt"));
  TEST_ASSERT_FALSE(hsync::path_ok("/etc/passwd"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books/../etc/passwd"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books/./a"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books//a"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books\\a"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books/a\tb"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books/a:b"));
  TEST_ASSERT_FALSE(hsync::path_ok("/books/a?b"));
  std::string p120 = "/books/" + std::string(113, 'a'), p121 = p120 + "a";
  TEST_ASSERT_EQUAL_UINT32(120, p120.size());
  TEST_ASSERT_TRUE(hsync::path_ok(p120.c_str()));
  TEST_ASSERT_FALSE(hsync::path_ok(p121.c_str()));
}

void test_put_begin_rejects_every_bad_path() {
  start();
  const char* bad[] = {"books/a.epub", "/books", "/log.txt", "/etc/x", "/books/../x", "/books/./x", "/books//x", "/books/a\\\\b",
                       "/books/a\\u0001b", "/sys/x", "/books/x.part"};
  for (const char* p : bad) expect_err(ask(hsync::kPutBegin, 1, put_begin_json(p, 10, 0)), "bad_path");
  const std::string long_path = "/books/" + std::string(114, 'a');
  expect_err(ask(hsync::kPutBegin, 2, put_begin_json(long_path, 10, 0)), "bad_path");
  TEST_ASSERT_FALSE(g_srv->put_active());
  // GET and DELETE use the same validator
  expect_err(ask(hsync::kGet, 3, "{\"path\":\"/etc/passwd\"}"), "bad_path");
  expect_err(ask(hsync::kGet, 3, "{\"path\":\"/books/../../etc/passwd\"}"), "bad_path");
  expect_err(ask(hsync::kDelete, 4, "{\"path\":\"/log.txt\"}"), "bad_path");
  expect_err(ask(hsync::kDelete, 4, "{\"path\":\"/books\"}"), "bad_path");
  expect_err(ask(hsync::kDelete, 4, "{\"path\":\"/books/../x\"}"), "bad_path");
}

void test_put_begin_bad_request_fields() {
  start();
  expect_err(ask(hsync::kPutBegin, 1, "{\"path\":\"/books/a\",\"size\":10}"), "bad_request");
  expect_err(ask(hsync::kPutBegin, 1, "{\"path\":\"/books/a\",\"size\":-1,\"crc\":0}"), "bad_request");
  expect_err(ask(hsync::kPutBegin, 1, "{\"path\":\"/books/a\",\"size\":10,\"crc\":4294967296}"), "bad_request");
  expect_err(ask(hsync::kPutBegin, 1, "{\"path\":5,\"size\":10,\"crc\":0}"), "bad_request");
  expect_err(ask(hsync::kPutBegin, 1, put_begin_json("/books/a", 4294967296.0, 0)), "too_large");
}

void test_lua_cap() {
  start();
  const auto over = ask(hsync::kPutBegin, 1, put_begin_json("/ships/big.lua", 131073, 0));
  expect_err(over, "too_large");
  expect_err(ask(hsync::kPutBegin, 1, put_begin_json("/ships/BIG.LUA", 131073, 0)), "too_large");
  expect_ok(ask(hsync::kPutBegin, 1, put_begin_json("/ships/ok.lua", 131072, 0)));
  TEST_ASSERT_TRUE(g_srv->put_active());
  // other files are not capped at 128 KB
  start();
  expect_ok(ask(hsync::kPutBegin, 1, put_begin_json("/books/big.epub", 300000, 0)));
}

void test_put_no_space_from_free_space_rule() {
  g_fake_free = 10u * 1024 * 1024;
  hsync::Config c;
  c.send = bus_send;
  c.mtu = 512;
  c.free_bytes = fake_free;
  TEST_ASSERT_TRUE(g_srv->begin(c) == hsync::Start::Ok);
  // 10 MB free, 4 MB must stay free: 6 MB fits exactly, one byte more does not
  expect_err(ask(hsync::kPutBegin, 1, put_begin_json("/books/a.epub", 6u * 1024 * 1024 + 1, 0)), "no_space");
  TEST_ASSERT_FALSE(g_srv->put_active());
  expect_ok(ask(hsync::kPutBegin, 2, put_begin_json("/books/a.epub", 6u * 1024 * 1024, 0)));
  TEST_ASSERT_TRUE(g_srv->put_active());
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth() - 1);  // the boost is held while the PUT is open
}

void test_put_write_failure_gives_no_space_and_removes_part() {
  start();
  const auto data = pattern(8000);
  expect_ok(ask(hsync::kPutBegin, 5, put_begin_json("/books/f.bin", data.size(), sys::fsutil::crc32(data.data(), data.size()))));
  signal(SIGXFSZ, SIG_IGN);
  struct rlimit old, lim;
  getrlimit(RLIMIT_FSIZE, &old);
  lim = old;
  lim.rlim_cur = 1000;  // the card "fills up" at 1000 bytes
  setrlimit(RLIMIT_FSIZE, &lim);
  g_bus.out.clear();
  for (size_t off = 0; off < data.size(); off += 500) rx_frame(hsync::kPutData, 0, 5, data.data() + off, 500);
  setrlimit(RLIMIT_FSIZE, &old);
  bool saw = false;
  for (const auto& m : messages())
    if (m.err() && code_of(m) == "no_space") saw = true;
  TEST_ASSERT_TRUE(saw);
  TEST_ASSERT_FALSE(g_srv->put_active());
  int parts = 0;
  hal::fs::list("/books", [](void* c, const hal::fs::Ent&) { return ++*(int*)c, true; }, &parts);
  TEST_ASSERT_EQUAL_INT(0, parts);  // the .part was removed to give the space back
}

// ---- PUT ---------------------------------------------------------------------------------------------------------
void test_put_full_file_with_acks() {
  start();
  const auto data = pattern(100000);
  const uint32_t crc = sys::fsutil::crc32(data.data(), data.size());
  const Msg b = ask(hsync::kPutBegin, 21, put_begin_json("/books/new/dir/b.epub", data.size(), crc));
  expect_ok(b);
  TEST_ASSERT_EQUAL_UINT8(hsync::kPutBegin, b.op);
  NUM_EQ(0, parse(b.payload).get("from")->n);
  TEST_ASSERT_TRUE(g_srv->put_active());
  g_bus.out.clear();
  std::vector<uint32_t> acks;
  const Msg e = do_put("/books/new/dir/b.epub", data, crc, 0, 512, &acks);
  expect_ok(e);
  TEST_ASSERT_EQUAL_STRING("{}", e.payload.c_str());
  TEST_ASSERT_EQUAL_UINT32(4, acks.size());
  TEST_ASSERT_EQUAL_UINT32(32768, acks[0]);
  TEST_ASSERT_EQUAL_UINT32(65536, acks[1]);
  TEST_ASSERT_EQUAL_UINT32(98304, acks[2]);
  TEST_ASSERT_EQUAL_UINT32(100000, acks[3]);
  TEST_ASSERT_TRUE(slurp("/books/new/dir/b.epub") == std::string((const char*)data.data(), data.size()));
  TEST_ASSERT_FALSE(g_srv->put_active());
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
  TEST_ASSERT_EQUAL_UINT32(1, sys::perf::boosts_started());
  // no stray .part
  const Msg l = ask(hsync::kList, 30, "{\"dir\":\"/books/new/dir\"}");
  TEST_ASSERT_EQUAL_UINT32(1, lines(l.payload).size());
}

void test_put_replaces_existing_file_and_empty_file() {
  start();
  write_file("/books/a.txt", "old old old");
  const std::string nw = "new";
  expect_ok(ask(hsync::kPutBegin, 1, put_begin_json("/books/a.txt", 3, sys::fsutil::crc32(nw.data(), 3))));
  rx_frame(hsync::kPutData, 0, 1, nw.data(), 3);
  expect_ok(ask(hsync::kPutEnd, 2, "{}"));
  TEST_ASSERT_EQUAL_STRING("new", slurp("/books/a.txt").c_str());
  expect_ok(ask(hsync::kPutBegin, 3, put_begin_json("/books/empty", 0, 0)));
  expect_ok(ask(hsync::kPutEnd, 4, "{}"));
  TEST_ASSERT_TRUE(hal::fs::exists("/books/empty"));
  TEST_ASSERT_EQUAL_STRING("", slurp("/books/empty").c_str());
}

void test_put_resume_after_mid_file_disconnect() {
  start();
  const auto data = pattern(100000, 3);
  const uint32_t crc = sys::fsutil::crc32(data.data(), data.size());
  expect_ok(ask(hsync::kPutBegin, 21, put_begin_json("/books/r.epub", data.size(), crc)));
  for (size_t off = 0; off < 60000; off += 500) rx_frame(hsync::kPutData, 0, 21, data.data() + off, 500);
  TEST_ASSERT_EQUAL_UINT32(60000, g_srv->put_received());
  g_srv->end();  // link drops
  TEST_ASSERT_FALSE(g_srv->put_active());
  TEST_ASSERT_FALSE(hal::fs::exists("/books/r.epub"));
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
  start();
  const Msg b = ask(hsync::kPutBegin, 31, put_begin_json("/books/r.epub", data.size(), crc));
  expect_ok(b);
  NUM_EQ(60000, parse(b.payload).get("from")->n);
  TEST_ASSERT_EQUAL_UINT32(60000, g_srv->progress_done());
  TEST_ASSERT_EQUAL_UINT32(100000, g_srv->progress_total());
  std::vector<uint32_t> acks;
  g_bus.out.clear();
  const Msg e = do_put("/books/r.epub", data, crc, 60000, 500, &acks, 31);
  expect_ok(e);
  TEST_ASSERT_TRUE(slurp("/books/r.epub") == std::string((const char*)data.data(), data.size()));
  TEST_ASSERT_EQUAL_UINT32(40000, g_srv->bytes_in());
  TEST_ASSERT_TRUE(!acks.empty() && acks.back() == 100000);
}

void test_put_does_not_resume_a_different_file_or_oversized_part() {
  start();
  const auto data = pattern(5000, 4);
  const uint32_t crc = sys::fsutil::crc32(data.data(), data.size());
  expect_ok(ask(hsync::kPutBegin, 1, put_begin_json("/books/q.bin", data.size(), crc)));
  for (size_t off = 0; off < 2000; off += 500) rx_frame(hsync::kPutData, 0, 1, data.data() + off, 500);
  g_srv->end();
  start();
  // same path, other crc: starts from zero
  const Msg b = ask(hsync::kPutBegin, 2, put_begin_json("/books/q.bin", data.size(), crc ^ 1));
  NUM_EQ(0, parse(b.payload).get("from")->n);
  g_srv->end();
  start();
  // same crc but announced smaller than the part on disk: the stale part is discarded
  const Msg c = ask(hsync::kPutBegin, 3, put_begin_json("/books/q.bin", 1000, crc));
  NUM_EQ(0, parse(c.payload).get("from")->n);
}

void test_put_crc_mismatch_gives_crc_error_and_no_file() {
  start();
  const auto data = pattern(3000, 5);
  const uint32_t crc = sys::fsutil::crc32(data.data(), data.size());
  expect_ok(ask(hsync::kPutBegin, 9, put_begin_json("/books/bad.epub", data.size(), crc + 1)));
  const Msg e = do_put("/books/bad.epub", data, crc + 1);
  expect_err(e, "crc");
  TEST_ASSERT_FALSE(hal::fs::exists("/books/bad.epub"));
  TEST_ASSERT_FALSE(g_srv->put_active());
  const Msg l = ask(hsync::kList, 10, "{\"dir\":\"/books\"}");
  TEST_ASSERT_EQUAL_UINT32(0, l.payload.size());  // not even a .part (and none is hidden by LIST: check disk)
  int files = 0;
  hal::fs::list("/books", [](void* c, const hal::fs::Ent&) { return ++*(int*)c, true; }, &files);
  TEST_ASSERT_EQUAL_INT(0, files);
  // a failed CRC must not poison a retry
  const Msg b = ask(hsync::kPutBegin, 11, put_begin_json("/books/bad.epub", data.size(), crc));
  NUM_EQ(0, parse(b.payload).get("from")->n);
}

void test_put_end_short_file_is_crc_error_and_existing_file_kept() {
  start();
  write_file("/books/keep.txt", "KEEP");
  const auto data = pattern(1000, 6);
  expect_ok(ask(hsync::kPutBegin, 1, put_begin_json("/books/keep.txt", data.size(), sys::fsutil::crc32(data.data(), data.size()))));
  rx_frame(hsync::kPutData, 0, 1, data.data(), 400);
  expect_err(ask(hsync::kPutEnd, 2, "{}"), "crc");
  TEST_ASSERT_EQUAL_STRING("KEEP", slurp("/books/keep.txt").c_str());
}

void test_put_protocol_errors() {
  start();
  const auto data = pattern(100, 7);
  // data / end without begin
  g_bus.out.clear();
  rx_frame(hsync::kPutData, 0, 3, data.data(), 10);
  auto m = messages();
  TEST_ASSERT_EQUAL_UINT32(1, m.size());
  expect_err(m[0], "bad_request");
  expect_err(ask(hsync::kPutEnd, 4, "{}"), "bad_request");
  // wrong rid on data
  expect_ok(ask(hsync::kPutBegin, 5, put_begin_json("/books/p.bin", 100, sys::fsutil::crc32(data.data(), 100))));
  g_bus.out.clear();
  rx_frame(hsync::kPutData, 0, 6, data.data(), 10);
  expect_err(messages()[0], "bad_request");
  TEST_ASSERT_EQUAL_UINT32(0, g_srv->put_received());
  // second begin while one is open: busy; GET while a PUT is open: busy
  expect_err(ask(hsync::kPutBegin, 7, put_begin_json("/books/other.bin", 5, 0)), "busy");
  write_file("/books/g.txt", "g");
  expect_err(ask(hsync::kGet, 8, "{\"path\":\"/books/g.txt\"}"), "busy");
  // more data than announced
  g_bus.out.clear();
  std::vector<uint8_t> big(200, 1);
  rx_frame(hsync::kPutData, 0, 5, big.data(), big.size());
  expect_err(messages()[0], "too_large");
  TEST_ASSERT_FALSE(g_srv->put_active());
}

// ---- GET ---------------------------------------------------------------------------------------------------------
struct GetResult {
  std::string data;
  uint32_t size = 0, crc = 0;
  bool ended = false;
  bool saw_err = false;
};
static GetResult collect_get() {
  GetResult r;
  for (const auto& fr : g_bus.out) {
    hsync::Frame f;
    hsync::decode(fr.data(), fr.size(), &f);
    if (f.op == hsync::kGetData) r.data.append((const char*)f.payload, f.len);
    if (f.op == hsync::kGetEnd) {
      const auto v = parse(std::string((const char*)f.payload, f.len));
      r.ended = true;
      r.size = (uint32_t)v.get("size")->n;
      r.crc = (uint32_t)v.get("crc")->n;
    }
    if (f.flags & hsync::kErr) r.saw_err = true;
  }
  return r;
}

void test_get_whole_file_and_offset() {
  start(185);
  const auto data = pattern(3000, 8);
  write_file("/data/books/aabbccdd/state.json", std::string((const char*)data.data(), data.size()));
  g_bus.out.clear();
  req(hsync::kGet, 40, "{\"path\":\"/data/books/aabbccdd/state.json\",\"from\":0}");
  GetResult r = collect_get();
  TEST_ASSERT_TRUE(r.ended);
  TEST_ASSERT_EQUAL_UINT32(3000, r.size);
  TEST_ASSERT_EQUAL_UINT32(sys::fsutil::crc32(data.data(), data.size()), r.crc);
  TEST_ASSERT_TRUE(r.data == std::string((const char*)data.data(), data.size()));
  for (const auto& fr : g_bus.out) {
    TEST_ASSERT_TRUE((int)fr.size() <= 185 - 3);
    TEST_ASSERT_EQUAL_UINT8(hsync::kResp, fr[1] & ~hsync::kMore);
    TEST_ASSERT_EQUAL_UINT8(40, fr[2]);
  }
  TEST_ASSERT_FALSE(g_srv->get_active());
  TEST_ASSERT_EQUAL_UINT32(3000, g_srv->bytes_out());
  // from an offset: only the tail, but the CRC still covers the whole file
  g_bus.out.clear();
  req(hsync::kGet, 41, "{\"path\":\"/data/books/aabbccdd/state.json\",\"from\":1234}");
  r = collect_get();
  TEST_ASSERT_TRUE(r.ended);
  TEST_ASSERT_EQUAL_UINT32(3000, r.size);
  TEST_ASSERT_EQUAL_UINT32(sys::fsutil::crc32(data.data(), data.size()), r.crc);
  TEST_ASSERT_TRUE(r.data == std::string((const char*)data.data() + 1234, 3000 - 1234));
  // from == size: no data, just the end frame
  g_bus.out.clear();
  req(hsync::kGet, 42, "{\"path\":\"/data/books/aabbccdd/state.json\",\"from\":3000}");
  r = collect_get();
  TEST_ASSERT_TRUE(r.ended);
  TEST_ASSERT_EQUAL_UINT32(0, r.data.size());
  TEST_ASSERT_EQUAL_UINT32(sys::fsutil::crc32(data.data(), data.size()), r.crc);
}

void test_get_errors_and_empty_file() {
  start();
  write_file("/books/z", "");
  g_bus.out.clear();
  req(hsync::kGet, 1, "{\"path\":\"/books/z\"}");
  const GetResult r = collect_get();
  TEST_ASSERT_TRUE(r.ended);
  TEST_ASSERT_EQUAL_UINT32(0, r.size);
  TEST_ASSERT_EQUAL_UINT32(0, r.crc);
  expect_err(ask(hsync::kGet, 2, "{\"path\":\"/books/missing.epub\"}"), "not_found");
  hal::fs::mkdirs("/books/sub");
  expect_err(ask(hsync::kGet, 3, "{\"path\":\"/books/sub\"}"), "bad_path");
  expect_err(ask(hsync::kGet, 4, "{\"path\":\"/books/z\",\"from\":1}"), "bad_request");
  expect_err(ask(hsync::kGet, 5, "{\"path\":\"/books/z\",\"from\":-1}"), "bad_request");
  expect_err(ask(hsync::kGet, 6, "{}"), "bad_request");
}

void test_get_paced_by_backpressure_and_resumes_in_pump() {
  start(23);
  const auto data = pattern(2000, 9);
  write_file("/books/slow.bin", std::string((const char*)data.data(), data.size()));
  g_bus.fail_after = 5;  // the radio takes five frames, then pushes back
  g_bus.out.clear();
  req(hsync::kGet, 50, "{\"path\":\"/books/slow.bin\"}");
  TEST_ASSERT_EQUAL_UINT32(5, g_bus.out.size());
  TEST_ASSERT_TRUE(g_srv->get_active());
  TEST_ASSERT_TRUE(g_srv->pump());  // still refused: nothing lost, nothing advanced
  TEST_ASSERT_EQUAL_UINT32(5, g_bus.out.size());
  int guard = 0;
  while (g_srv->get_active() && guard++ < 1000) {
    g_bus.fail_after = g_bus.accepted + 7;
    g_srv->pump();
  }
  TEST_ASSERT_TRUE(guard < 1000);
  const GetResult r = collect_get();
  TEST_ASSERT_TRUE(r.ended);
  TEST_ASSERT_TRUE(r.data == std::string((const char*)data.data(), data.size()));
  TEST_ASSERT_EQUAL_UINT32(sys::fsutil::crc32(data.data(), data.size()), r.crc);
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
}

void test_get_dropped_mid_stream_then_new_session() {
  start(23);
  write_file("/books/s.bin", std::string(1000, 's'));
  g_bus.fail_after = 3;
  req(hsync::kGet, 1, "{\"path\":\"/books/s.bin\"}");
  TEST_ASSERT_TRUE(g_srv->get_active());
  TEST_ASSERT_EQUAL_INT(1, sys::perf::depth());
  g_srv->end();
  TEST_ASSERT_FALSE(g_srv->get_active());
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
  g_bus = Bus();
  start(23);
  g_bus.out.clear();
  req(hsync::kGet, 2, "{\"path\":\"/books/s.bin\"}");
  TEST_ASSERT_TRUE(collect_get().ended);
}

// ---- DELETE ------------------------------------------------------------------------------------------------------
void test_delete() {
  start();
  write_file("/books/d.epub", "x");
  hal::fs::mkdirs("/books/folder");
  expect_ok(ask(hsync::kDelete, 1, "{\"path\":\"/books/d.epub\"}"));
  TEST_ASSERT_FALSE(hal::fs::exists("/books/d.epub"));
  expect_err(ask(hsync::kDelete, 2, "{\"path\":\"/books/d.epub\"}"), "not_found");
  expect_err(ask(hsync::kDelete, 3, "{\"path\":\"/books/folder\"}"), "bad_path");
  TEST_ASSERT_TRUE(hal::fs::exists("/books/folder"));
  expect_err(ask(hsync::kDelete, 4, "{}"), "bad_request");
}

// ---- secrets -----------------------------------------------------------------------------------------------------
void test_secret_name_rules() {
  TEST_ASSERT_TRUE(hsync::secret_name_ok("pages"));
  TEST_ASSERT_TRUE(hsync::secret_name_ok("wifi.0"));
  TEST_ASSERT_TRUE(hsync::secret_name_ok("wifi.5"));
  TEST_ASSERT_TRUE(hsync::secret_name_ok("acct.github"));
  TEST_ASSERT_TRUE(hsync::secret_name_ok("acct.a_1"));
  TEST_ASSERT_TRUE(hsync::secret_name_ok("acct.0123456789"));  // 15 chars: the NVS key limit
  TEST_ASSERT_FALSE(hsync::secret_name_ok("acct.01234567890"));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("acct."));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("acct.GitHub"));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("acct.a-b"));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("acct.a b"));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("wifi.6"));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("wifi.10"));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("wifi."));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("page"));
  TEST_ASSERT_FALSE(hsync::secret_name_ok("pages2"));
  TEST_ASSERT_FALSE(hsync::secret_name_ok(""));
  TEST_ASSERT_FALSE(hsync::secret_name_ok(nullptr));
}

static std::string kv_get(const char* key) {
  char b[512];
  return hal::kv::get(sys::secrets::kNs, key, b, sizeof b) ? b : "<none>";
}

void test_secret_set_del_and_rules() {
  start();
  const std::string acct = "{\"label\":\"GitHub\",\"hosts\":[\"api.github.com\"],\"header\":\"Authorization\",\"prefix\":\"Bearer \","
                           "\"token\":\"ghp_SECRET\",\"added\":1760000000}";
  expect_ok(ask(hsync::kSecretSet, 1, "{\"name\":\"acct.github\",\"value\":" + acct + "}"));
  TEST_ASSERT_EQUAL_STRING(acct.c_str(), kv_get("acct.github").c_str());
  expect_ok(ask(hsync::kSecretSet, 2, "{\"value\":{\"topic\":\"sw-abc\"},\"name\":\"pages\"}"));  // member order does not matter
  TEST_ASSERT_EQUAL_STRING("{\"topic\":\"sw-abc\"}", kv_get("pages").c_str());
  // bad names
  for (const char* n : {"acct.", "acct.UP", "wifi.9", "other", "acct.has space", "../x"})
    expect_err(ask(hsync::kSecretSet, 3, std::string("{\"name\":\"") + n + "\",\"value\":{}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 3, "{\"value\":{}}"), "bad_request");
  // value must be an object
  expect_err(ask(hsync::kSecretSet, 4, "{\"name\":\"pages\",\"value\":\"str\"}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 4, "{\"name\":\"pages\",\"value\":[1]}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 4, "{\"name\":\"pages\"}"), "bad_request");
  // a nested "name" inside the value is not the secret name
  expect_err(ask(hsync::kSecretSet, 5, "{\"value\":{\"name\":\"pages\"}}"), "bad_request");
  // delete
  expect_ok(ask(hsync::kSecretDel, 6, "{\"name\":\"pages\"}"));
  TEST_ASSERT_EQUAL_STRING("<none>", kv_get("pages").c_str());
  expect_err(ask(hsync::kSecretDel, 7, "{\"name\":\"pages\"}"), "not_found");
  expect_err(ask(hsync::kSecretDel, 8, "{\"name\":\"nope\"}"), "bad_request");
}

void test_secret_value_size_limit_384() {
  start();
  auto make = [](size_t total) {
    // {"hosts":["h.io"],"token":"aaaa..."} padded to exactly `total` bytes
    std::string pre = "{\"hosts\":[\"h.io\"],\"token\":\"", post = "\"}";
    return pre + std::string(total - pre.size() - post.size(), 'a') + post;
  };
  const std::string ok = make(384), big = make(385);
  TEST_ASSERT_EQUAL_UINT32(384, ok.size());
  expect_ok(ask(hsync::kSecretSet, 1, "{\"name\":\"acct.big\",\"value\":" + ok + "}"));
  expect_err(ask(hsync::kSecretSet, 2, "{\"name\":\"acct.big2\",\"value\":" + big + "}"), "too_large");
  TEST_ASSERT_EQUAL_STRING("<none>", kv_get("acct.big2").c_str());
}

void test_secret_set_across_small_mtu_frames() {
  start(23);  // 16 bytes per frame: a 300 byte request is 19 frames
  const std::string val = "{\"hosts\":[\"h.io\"],\"token\":\"" + std::string(270, 'q') + "\"}";
  expect_ok(ask(hsync::kSecretSet, 1, "{\"name\":\"acct.multi\",\"value\":" + val + "}"));
  TEST_ASSERT_EQUAL_STRING(val.c_str(), kv_get("acct.multi").c_str());
}

void test_overlong_control_message_is_refused_and_server_recovers() {
  start();
  const std::string huge = "{\"name\":\"pages\",\"value\":{\"a\":\"" + std::string(4100, 'x') + "\"}}";
  g_bus.out.clear();
  req(hsync::kSecretSet, 1, huge);
  const auto m = messages();
  TEST_ASSERT_EQUAL_UINT32(1, m.size());
  expect_err(m[0], "too_large");
  TEST_ASSERT_EQUAL_STRING("<none>", kv_get("pages").c_str());
  expect_ok(ask(hsync::kHello, 2, "{\"proto\":1}"));
}

void test_secret_set_kv_full_is_no_space() {
  start();
  H::kv_set_limit(1);
  expect_ok(ask(hsync::kSecretSet, 1, "{\"name\":\"pages\",\"value\":{\"topic\":\"t1\",\"base\":\"https://ntfy.sh\"}}"));
  expect_err(ask(hsync::kSecretSet, 2, "{\"name\":\"acct.one\",\"value\":{\"hosts\":[\"h.io\"],\"token\":\"t\"}}"), "no_space");
  // updating the existing key still works with the table full
  expect_ok(ask(hsync::kSecretSet, 3, "{\"name\":\"pages\",\"value\":{\"topic\":\"t1\",\"base\":\"https://other\"}}"));
}

void test_secret_wifi_roundtrips_through_secrets_module() {
  start();
  expect_ok(ask(hsync::kSecretSet, 1, "{\"name\":\"wifi.2\",\"value\":{\"ssid\":\"Home \\\"Net\\\"\",\"psk\":\"hunter2hunter2\"}}"));
  sys::secrets::Wifi w;
  TEST_ASSERT_TRUE(sys::secrets::wifi_find("Home \"Net\"", &w));
  TEST_ASSERT_EQUAL_STRING("hunter2hunter2", w.psk);
  expect_ok(ask(hsync::kSecretSet, 2, "{\"name\":\"wifi.3\",\"value\":{\"ssid\":\"Open\",\"psk\":\"\"}}"));
  TEST_ASSERT_TRUE(sys::secrets::wifi_find("Open", &w));
  expect_err(ask(hsync::kSecretSet, 3, "{\"name\":\"wifi.4\",\"value\":{\"ssid\":\"\",\"psk\":\"hunter2hunter2\"}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 3, "{\"name\":\"wifi.4\",\"value\":{\"ssid\":\"x\",\"psk\":\"short\"}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 3, "{\"name\":\"wifi.4\",\"value\":{\"psk\":\"hunter2hunter2\"}}"), "bad_request");
  TEST_ASSERT_EQUAL_STRING("<none>", kv_get("wifi.4").c_str());
}

// Phase 8.5 (N4): SECRET_SET enforces the rules of sys::secrets for accounts and the Pages setup.
static std::string acct_json(const char* host, const char* token) {
  return std::string("{\"label\":\"L\",\"hosts\":[\"") + host + "\"],\"header\":\"Authorization\",\"prefix\":\"Bearer \",\"token\":\"" + token +
         "\"}";
}
void test_secret_set_account_rules_match_sys_secrets() {
  start();
  // missing or empty token, missing or empty hosts
  expect_err(ask(hsync::kSecretSet, 1, "{\"name\":\"acct.a\",\"value\":{\"hosts\":[\"h.io\"]}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 2, "{\"name\":\"acct.a\",\"value\":{\"hosts\":[\"h.io\"],\"token\":\"\"}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 3, "{\"name\":\"acct.a\",\"value\":{\"token\":\"t\"}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 4, "{\"name\":\"acct.a\",\"value\":{\"hosts\":[],\"token\":\"t\"}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 5, "{\"name\":\"acct.a\",\"value\":{\"hosts\":\"h.io\",\"token\":\"t\"}}"), "bad_request");
  TEST_ASSERT_EQUAL_STRING("<none>", kv_get("acct.a").c_str());
  TEST_ASSERT_EQUAL(0, sys::secrets::acct_count());
  // six accounts fit, the seventh is refused, an update of an existing one still works
  const char* names[] = {"a1", "a2", "a3", "a4", "a5", "a6"};
  for (int i = 0; i < 6; i++)
    expect_ok(ask(hsync::kSecretSet, (uint16_t)(10 + i), std::string("{\"name\":\"acct.") + names[i] + "\",\"value\":" + acct_json("h.io", "tok") + "}"));
  TEST_ASSERT_EQUAL(6, sys::secrets::acct_count());
  const Msg m7 = ask(hsync::kSecretSet, 20, "{\"name\":\"acct.a7\",\"value\":" + acct_json("h.io", "tok") + "}");
  expect_err(m7, "bad_request");
  TEST_ASSERT_TRUE(m7.payload.find("Six accounts") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("<none>", kv_get("acct.a7").c_str());
  expect_ok(ask(hsync::kSecretSet, 21, "{\"name\":\"acct.a3\",\"value\":" + acct_json("other.io", "newtok") + "}"));
  TEST_ASSERT_TRUE(kv_get("acct.a3").find("newtok") != std::string::npos);
  TEST_ASSERT_EQUAL(6, sys::secrets::acct_count());
  // deleting one makes room again
  expect_ok(ask(hsync::kSecretDel, 22, "{\"name\":\"acct.a1\"}"));
  expect_ok(ask(hsync::kSecretSet, 23, "{\"name\":\"acct.a7\",\"value\":" + acct_json("h.io", "tok") + "}"));
}

void test_secret_set_pages_checks_topic_server_and_key() {
  start();
  const std::string key = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";  // 32 bytes, base64url
  expect_ok(ask(hsync::kSecretSet, 1, "{\"name\":\"pages\",\"value\":{\"topic\":\"sw-abc123\",\"key\":\"" + key + "\"}}"));
  expect_ok(ask(hsync::kSecretSet, 2, "{\"name\":\"pages\",\"value\":{\"topic\":\"sw-abc123\",\"base\":\"https://ntfy.example.com\"}}"));
  expect_err(ask(hsync::kSecretSet, 3, "{\"name\":\"pages\",\"value\":{\"base\":\"https://ntfy.sh\"}}"), "bad_request");       // no topic
  expect_err(ask(hsync::kSecretSet, 4, "{\"name\":\"pages\",\"value\":{\"topic\":\"has space\"}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 5, "{\"name\":\"pages\",\"value\":{\"topic\":\"t\",\"base\":\"ftp://x\"}}"), "bad_request");
  expect_err(ask(hsync::kSecretSet, 6, "{\"name\":\"pages\",\"value\":{\"topic\":\"t\",\"key\":\"short\"}}"), "bad_request");
  // the refused ones changed nothing: the last good value is still there, without a key
  TEST_ASSERT_TRUE(kv_get("pages").find("ntfy.example.com") != std::string::npos);
  // a stored key is never listed
  expect_ok(ask(hsync::kSecretSet, 7, "{\"name\":\"pages\",\"value\":{\"topic\":\"sw-abc123\",\"key\":\"" + key + "\"}}"));
  const Msg l = ask(hsync::kSecretList, 8, "{}");
  expect_ok(l);
  TEST_ASSERT_TRUE(l.payload.find(key) == std::string::npos);
  TEST_ASSERT_TRUE(l.payload.find("key") == std::string::npos);
  TEST_ASSERT_TRUE(l.payload.find("sw-abc123") == std::string::npos);
}

void test_secret_list_never_echoes_tokens() {
  start();
  expect_ok(ask(hsync::kSecretSet, 1,
                "{\"name\":\"acct.github\",\"value\":{\"label\":\"GitHub\",\"hosts\":[\"api.github.com\",\"x.io\"],"
                "\"header\":\"Authorization\",\"prefix\":\"Bearer \",\"token\":\"ghp_TOPSECRET\",\"added\":1760000000}}"));
  expect_ok(ask(hsync::kSecretSet, 2, "{\"name\":\"pages\",\"value\":{\"base\":\"https://ntfy.sh\",\"topic\":\"TOPICSECRET\"}}"));
  expect_ok(ask(hsync::kSecretSet, 3, "{\"name\":\"wifi.0\",\"value\":{\"ssid\":\"Home\",\"psk\":\"WIFISECRETPW\"}}"));
  const Msg m = ask(hsync::kSecretList, 4, "{}");
  expect_ok(m);
  TEST_ASSERT_TRUE(m.payload.find("TOPSECRET") == std::string::npos);
  TEST_ASSERT_TRUE(m.payload.find("TOPICSECRET") == std::string::npos);
  TEST_ASSERT_TRUE(m.payload.find("WIFISECRETPW") == std::string::npos);
  TEST_ASSERT_TRUE(m.payload.find("Bearer") == std::string::npos);
  TEST_ASSERT_TRUE(m.payload.find("token") == std::string::npos);
  const auto v = parse(m.payload);
  TEST_ASSERT_TRUE(v.t == minijson::Value::Arr);
  TEST_ASSERT_EQUAL_UINT32(3, v.a.size());
  bool saw = false;
  for (const auto& e : v.a)
    if (e.get("name")->s == "acct.github") {
      saw = true;
      TEST_ASSERT_EQUAL_STRING("GitHub", e.get("label")->s.c_str());
      TEST_ASSERT_EQUAL_UINT32(2, e.get("hosts")->a.size());
      TEST_ASSERT_EQUAL_STRING("api.github.com", e.get("hosts")->a[0].s.c_str());
      NUM_EQ(1760000000, e.get("added")->n);
    }
  TEST_ASSERT_TRUE(saw);
}

void test_secret_list_empty() {
  start();
  const Msg m = ask(hsync::kSecretList, 1, "{}");
  expect_ok(m);
  TEST_ASSERT_EQUAL_STRING("[]", m.payload.c_str());
}

// ---- TIME --------------------------------------------------------------------------------------------------------
void test_time_sets_clock_and_timezone() {
  start();
  const Msg m = ask(hsync::kTime, 1, "{\"unix\":1760000000,\"off\":60,\"next\":1774000000,\"next_off\":120}");
  expect_ok(m);
  TEST_ASSERT_EQUAL_STRING("{}", m.payload.c_str());
  TEST_ASSERT_TRUE(hal::clock::now() >= 1760000000 && hal::clock::now() < 1760000100);
  std::string raw;
  TEST_ASSERT_TRUE(sys::settings::get_raw("tz", raw));
  const auto tz = parse(raw);
  NUM_EQ(60, tz.get("offset_min")->n);
  NUM_EQ(1774000000, tz.get("next_change_unix")->n);
  NUM_EQ(120, tz.get("next_offset_min")->n);
  // persisted to the card
  sys::settings::reset();
  sys::settings::load();
  TEST_ASSERT_TRUE(sys::settings::get_raw("tz", raw));
  // no next change
  expect_ok(ask(hsync::kTime, 2, "{\"unix\":1760000500,\"off\":-300}"));
  TEST_ASSERT_TRUE(sys::settings::get_raw("tz", raw));
  const auto tz2 = parse(raw);
  NUM_EQ(-300, tz2.get("offset_min")->n);
  NUM_EQ(0, tz2.get("next_change_unix")->n);
}

void test_time_keeps_the_chosen_city_when_the_offset_matches() {
  start();
  sys::settings::set_raw("tz", "{\"offset_min\":0,\"next_change_unix\":0,\"next_offset_min\":0,\"posix\":\"GMT0BST,M3.5.0/1,M10.5.0\",\"city\":\"London, GB\"}");
  // 1760000000 is 2025-10-09: BST, +60
  expect_ok(ask(hsync::kTime, 1, "{\"unix\":1760000000,\"off\":60}"));
  TEST_ASSERT_TRUE(hal::clock::now() >= 1760000000 && hal::clock::now() < 1760000100);
  std::string raw;
  TEST_ASSERT_TRUE(sys::settings::get_raw("tz", raw));
  TEST_ASSERT_TRUE(raw.find("London, GB") != std::string::npos);
  TEST_ASSERT_TRUE(raw.find("GMT0BST") != std::string::npos);
  // a different offset replaces the rule with the manual offset
  expect_ok(ask(hsync::kTime, 2, "{\"unix\":1760000500,\"off\":-300}"));
  TEST_ASSERT_TRUE(sys::settings::get_raw("tz", raw));
  TEST_ASSERT_TRUE(raw.find("London") == std::string::npos);
  TEST_ASSERT_TRUE(raw.find("\"offset_min\":-300") != std::string::npos);
}

void test_time_rejects_bad_values_without_changing_anything() {
  start();
  hal::clock::set(1700000000);
  expect_err(ask(hsync::kTime, 1, "{\"unix\":1760000000}"), "bad_request");
  expect_err(ask(hsync::kTime, 1, "{\"unix\":1760000000,\"off\":900}"), "bad_request");
  expect_err(ask(hsync::kTime, 1, "{\"unix\":5,\"off\":0}"), "bad_request");
  expect_err(ask(hsync::kTime, 1, "{\"unix\":1760000000,\"off\":0,\"next\":1774000000}"), "bad_request");
  TEST_ASSERT_TRUE(hal::clock::now() < 1700000100);
  std::string raw;
  TEST_ASSERT_FALSE(sys::settings::get_raw("tz", raw));
}

// ---- radios, boost, sleep ----------------------------------------------------------------------------------------
void test_safe_mode_refuses_to_start_and_says_why() {
  sys::safemode::set_active(true);
  hsync::Config c;
  c.send = bus_send;
  c.mtu = 512;
  TEST_ASSERT_TRUE(g_srv->begin(c) == hsync::Start::Blocked);
  TEST_ASSERT_FALSE(g_srv->active());
  TEST_ASSERT_NOT_NULL(hsync::blocked_reason());
  TEST_ASSERT_TRUE(strstr(hsync::blocked_reason(), "Safe mode") != nullptr);
  uint8_t buf[16];
  const size_t n = hsync::encode(hsync::kHello, 0, 1, (const uint8_t*)"{\"proto\":1}", 11, buf, sizeof buf);
  g_srv->on_rx(buf, n);
  TEST_ASSERT_TRUE(g_bus.out.empty());
  sys::safemode::set_active(false);
  TEST_ASSERT_NULL(hsync::blocked_reason());
  TEST_ASSERT_TRUE(g_srv->begin(c) == hsync::Start::Ok);
}

void test_very_low_battery_refuses_to_start() {
  sys::safemode::set_very_low(true);
  hsync::Config c;
  c.send = bus_send;
  TEST_ASSERT_TRUE(g_srv->begin(c) == hsync::Start::Blocked);
  TEST_ASSERT_TRUE(strstr(hsync::blocked_reason(), "Battery") != nullptr);
}

void test_safe_mode_ends_a_running_session_only_via_end_not_silently() {
  start();
  sys::safemode::set_active(true);  // cannot normally happen mid-session; a new begin() must still refuse
  hsync::Config c;
  c.send = bus_send;
  TEST_ASSERT_TRUE(g_srv->begin(c) == hsync::Start::Blocked);
  TEST_ASSERT_FALSE(g_srv->active());  // begin() on an active server ends the old session first
}

void test_light_sleep_refused_while_ble_is_up() {
  TEST_ASSERT_TRUE(sys::powerlog::light_sleep_allowed(false, false, false, false));
  TEST_ASSERT_TRUE(sys::radio::ble_acquire("Shipwright-0000", 123456, [](const uint8_t*, size_t) {}, [](bool) {}) ==
                   sys::radio::Status::Ok);
  TEST_ASSERT_TRUE(sys::radio::ble_up());
  TEST_ASSERT_FALSE(sys::powerlog::light_sleep_allowed_now());
  sys::radio::ble_release();
  TEST_ASSERT_FALSE(sys::radio::ble_up());
}

void test_transfers_run_under_boost() {
  start();
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
  const auto data = pattern(2000, 11);
  const uint32_t crc = sys::fsutil::crc32(data.data(), data.size());
  expect_ok(ask(hsync::kPutBegin, 1, put_begin_json("/books/b.bin", data.size(), crc)));
  TEST_ASSERT_EQUAL_INT(1, sys::perf::depth());
  TEST_ASSERT_EQUAL_INT(sys::perf::kBoostMhz, sys::perf::mhz());
  expect_ok(do_put("/books/b.bin", data, crc, 0, 500, nullptr, 1));
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
  TEST_ASSERT_EQUAL_INT(sys::perf::kBaseMhz, sys::perf::mhz());
  const uint32_t before = sys::perf::boosts_started();
  req(hsync::kGet, 2, "{\"path\":\"/books/b.bin\"}");
  TEST_ASSERT_EQUAL_UINT32(before + 1, sys::perf::boosts_started());
  TEST_ASSERT_EQUAL_INT(0, sys::perf::depth());
}

void test_progress_accessors() {
  start();
  TEST_ASSERT_EQUAL_UINT32(0, g_srv->progress_total());
  expect_ok(ask(hsync::kPutBegin, 1, put_begin_json("/books/prog.epub", 1000, 0)));
  TEST_ASSERT_EQUAL_UINT32(1000, g_srv->progress_total());
  TEST_ASSERT_EQUAL_STRING("prog.epub", g_srv->progress_name());
  const std::string d(400, 'p');
  rx_frame(hsync::kPutData, 0, 1, d.data(), d.size());
  TEST_ASSERT_EQUAL_UINT32(400, g_srv->progress_done());
  g_srv->end();
  TEST_ASSERT_EQUAL_UINT32(0, g_srv->progress_total());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_hello_fields);
  RUN_TEST(test_hello_bad_proto_and_garbage);
  RUN_TEST(test_short_and_response_frames_ignored);
  RUN_TEST(test_begin_config_checks_and_not_started);
  RUN_TEST(test_list_json_lines_hides_part_files);
  RUN_TEST(test_list_multi_frame_at_small_mtu);
  RUN_TEST(test_list_empty_missing_and_bad_dirs);
  RUN_TEST(test_path_ok_table);
  RUN_TEST(test_put_begin_rejects_every_bad_path);
  RUN_TEST(test_put_begin_bad_request_fields);
  RUN_TEST(test_lua_cap);
  RUN_TEST(test_put_no_space_from_free_space_rule);
  RUN_TEST(test_put_write_failure_gives_no_space_and_removes_part);
  RUN_TEST(test_put_full_file_with_acks);
  RUN_TEST(test_put_replaces_existing_file_and_empty_file);
  RUN_TEST(test_put_resume_after_mid_file_disconnect);
  RUN_TEST(test_put_does_not_resume_a_different_file_or_oversized_part);
  RUN_TEST(test_put_crc_mismatch_gives_crc_error_and_no_file);
  RUN_TEST(test_put_end_short_file_is_crc_error_and_existing_file_kept);
  RUN_TEST(test_put_protocol_errors);
  RUN_TEST(test_get_whole_file_and_offset);
  RUN_TEST(test_get_errors_and_empty_file);
  RUN_TEST(test_get_paced_by_backpressure_and_resumes_in_pump);
  RUN_TEST(test_get_dropped_mid_stream_then_new_session);
  RUN_TEST(test_delete);
  RUN_TEST(test_secret_name_rules);
  RUN_TEST(test_secret_set_del_and_rules);
  RUN_TEST(test_secret_value_size_limit_384);
  RUN_TEST(test_secret_set_across_small_mtu_frames);
  RUN_TEST(test_overlong_control_message_is_refused_and_server_recovers);
  RUN_TEST(test_secret_set_kv_full_is_no_space);
  RUN_TEST(test_secret_wifi_roundtrips_through_secrets_module);
  RUN_TEST(test_secret_set_account_rules_match_sys_secrets);
  RUN_TEST(test_secret_set_pages_checks_topic_server_and_key);
  RUN_TEST(test_secret_list_never_echoes_tokens);
  RUN_TEST(test_secret_list_empty);
  RUN_TEST(test_time_sets_clock_and_timezone);
  RUN_TEST(test_time_keeps_the_chosen_city_when_the_offset_matches);
  RUN_TEST(test_time_rejects_bad_values_without_changing_anything);
  RUN_TEST(test_safe_mode_refuses_to_start_and_says_why);
  RUN_TEST(test_very_low_battery_refuses_to_start);
  RUN_TEST(test_safe_mode_ends_a_running_session_only_via_end_not_silently);
  RUN_TEST(test_light_sleep_refused_while_ble_is_up);
  RUN_TEST(test_transfers_run_under_boost);
  RUN_TEST(test_progress_accessors);
  return UNITY_END();
}
