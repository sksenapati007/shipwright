// test_sync_codec (Phase 6, task 6A): every vector in docs/protocol/vectors.json (frames, multi-frame splits at MTU
// 23/185/512, reassembly, the over-long control message, PUT ack cadence, window arithmetic, CRC32), plus edge cases.
#include <stdio.h>
#include <string.h>
#include <string>
#include <unity.h>
#include <vector>

#include "hal/host/minijson.h"
#include "sync/codec.h"
#include "sys/fsutil.h"

static minijson::Value g_vec;

static std::string slurp_vectors() {
  const char* paths[] = {"../docs/protocol/vectors.json", "docs/protocol/vectors.json", "../../docs/protocol/vectors.json",
                         "../../../docs/protocol/vectors.json"};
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

static std::vector<uint8_t> unhex(const std::string& h) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < h.size(); i += 2) out.push_back((uint8_t)strtoul(h.substr(i, 2).c_str(), nullptr, 16));
  return out;
}

void setUp() {}
void tearDown() {}

void test_vectors_load() {
  const std::string text = slurp_vectors();
  TEST_ASSERT_TRUE_MESSAGE(!text.empty(), "docs/protocol/vectors.json not found");
  TEST_ASSERT_TRUE(minijson::parse(text, g_vec));
  TEST_ASSERT_NOT_NULL(g_vec.get("frames"));
  TEST_ASSERT_NOT_NULL(g_vec.get("splits"));
}

void test_frame_vectors_encode_and_decode() {
  const auto& frames = g_vec.get("frames")->a;
  TEST_ASSERT_TRUE(frames.size() >= 6);
  for (const auto& v : frames) {
    const auto payload = unhex(v.get("payload_hex")->s);
    const auto wire = unhex(v.get("hex")->s);
    const uint8_t op = (uint8_t)v.get("op")->n, flags = (uint8_t)v.get("flags")->n;
    const uint16_t rid = (uint16_t)v.get("rid")->n;
    uint8_t buf[600];
    const size_t n = hsync::encode(op, flags, rid, payload.data(), payload.size(), buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(wire.size(), n, v.get("name")->s.c_str());
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(wire.data(), buf, n, v.get("name")->s.c_str());
    hsync::Frame f;
    TEST_ASSERT_TRUE(hsync::decode(wire.data(), wire.size(), &f));
    TEST_ASSERT_EQUAL_UINT8(op, f.op);
    TEST_ASSERT_EQUAL_UINT8(flags, f.flags);
    TEST_ASSERT_EQUAL_UINT16(rid, f.rid);
    TEST_ASSERT_EQUAL_UINT32(payload.size(), f.len);
    if (!payload.empty()) TEST_ASSERT_EQUAL_MEMORY(payload.data(), f.payload, payload.size());
  }
}

void test_decode_rejects_short_and_encode_rejects_small_buffer() {
  uint8_t b[3] = {1, 0, 0};
  hsync::Frame f;
  TEST_ASSERT_FALSE(hsync::decode(b, 3, &f));
  TEST_ASSERT_FALSE(hsync::decode(nullptr, 4, &f));
  uint8_t out[5];
  const uint8_t pay[2] = {1, 2};
  TEST_ASSERT_EQUAL_UINT32(0, hsync::encode(1, 0, 0, pay, 2, out, sizeof out));
  TEST_ASSERT_EQUAL_UINT32(5, hsync::encode(1, 0, 0, pay, 1, out, sizeof out));
  TEST_ASSERT_EQUAL_UINT32(4, hsync::encode(1, 0, 0, nullptr, 0, out, sizeof out));
}

struct Collect {
  std::vector<std::vector<uint8_t>> frames;
};
static bool collect_cb(void* c, const uint8_t* p, size_t n) {
  ((Collect*)c)->frames.emplace_back(p, p + n);
  return true;
}

void test_split_vectors() {
  const auto& splits = g_vec.get("splits")->a;
  TEST_ASSERT_TRUE(splits.size() >= 6);
  for (const auto& v : splits) {
    const auto payload = unhex(v.get("payload_hex")->s);
    const int mtu = (int)v.get("mtu")->n;
    Collect c;
    TEST_ASSERT_TRUE(hsync::split((uint8_t)v.get("op")->n, (uint8_t)v.get("flags")->n, (uint16_t)v.get("rid")->n, payload.data(),
                                 payload.size(), mtu, collect_cb, &c));
    const auto& want = v.get("frames")->a;
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(want.size(), c.frames.size(), v.get("name")->s.c_str());
    for (size_t i = 0; i < want.size(); i++) {
      const auto w = unhex(want[i].s);
      TEST_ASSERT_EQUAL_UINT32(w.size(), c.frames[i].size());
      TEST_ASSERT_EQUAL_MEMORY(w.data(), c.frames[i].data(), w.size());
      TEST_ASSERT_TRUE_MESSAGE((int)c.frames[i].size() <= mtu - 3, "frame exceeds mtu-3");
    }
  }
}

void test_split_stops_on_emit_failure_and_bad_mtu() {
  uint8_t pay[100] = {0};
  TEST_ASSERT_FALSE(hsync::split(1, 2, 1, pay, sizeof pay, 7, collect_cb, nullptr));  // no room for a payload byte
  struct One {
    int n = 0;
  } one;
  auto cb = [](void* c, const uint8_t*, size_t) { return ++((One*)c)->n < 2; };
  TEST_ASSERT_FALSE(hsync::split(1, 2, 1, pay, sizeof pay, 23, cb, &one));
  TEST_ASSERT_EQUAL_INT(2, one.n);
}

static const char* result_name(hsync::Reassembler::Result r) {
  switch (r) {
    case hsync::Reassembler::Result::Partial: return "partial";
    case hsync::Reassembler::Result::Complete: return "complete";
    case hsync::Reassembler::Result::TooLong: return "too_long";
    case hsync::Reassembler::Result::Dropped: return "dropped";
  }
  return "?";
}

void test_reassembly_vectors() {
  for (const auto& v : g_vec.get("reassembly")->a) {
    hsync::Reassembler r;
    const auto& frames = v.get("frames")->a;
    const auto& results = v.get("results")->a;
    TEST_ASSERT_EQUAL_UINT32(results.size(), frames.size());
    for (size_t i = 0; i < frames.size(); i++) {
      const auto w = unhex(frames[i].s);
      hsync::Frame f;
      TEST_ASSERT_TRUE(hsync::decode(w.data(), w.size(), &f));
      TEST_ASSERT_EQUAL_STRING_MESSAGE(results[i].s.c_str(), result_name(r.feed(f)), v.get("name")->s.c_str());
    }
    const auto want = unhex(v.get("payload_hex")->s);
    TEST_ASSERT_EQUAL_UINT32(want.size(), r.size());
    TEST_ASSERT_EQUAL_MEMORY(want.data(), r.data(), want.size());
  }
}

void test_overlong_control_message() {
  const auto* g = g_vec.get("reassembly_overlong")->get("generate");
  const int mtu = (int)g->get("mtu")->n;
  const size_t count = (size_t)g->get("count")->n;
  TEST_ASSERT_EQUAL_UINT32(4097, count);
  std::vector<uint8_t> payload(count, (uint8_t)strtoul(g->get("fill_hex")->s.c_str(), nullptr, 16));
  Collect c;
  TEST_ASSERT_TRUE(hsync::split((uint8_t)g->get("op")->n, 0, (uint16_t)g->get("rid")->n, payload.data(), payload.size(), mtu,
                               collect_cb, &c));
  hsync::Reassembler r;
  int too_long = 0, dropped = 0, complete = 0;
  for (const auto& fr : c.frames) {
    hsync::Frame f;
    TEST_ASSERT_TRUE(hsync::decode(fr.data(), fr.size(), &f));
    switch (r.feed(f)) {
      case hsync::Reassembler::Result::TooLong: too_long++; break;
      case hsync::Reassembler::Result::Dropped: dropped++; break;
      case hsync::Reassembler::Result::Complete: complete++; break;
      default: break;
    }
  }
  TEST_ASSERT_EQUAL_INT(1, too_long);
  TEST_ASSERT_EQUAL_INT(0, complete);
  (void)dropped;
  // a longer message: one TooLong, the rest of it swallowed (not mistaken for new messages)
  payload.assign(5000, 0x62);
  c.frames.clear();
  hsync::split(0x20, 0, 13, payload.data(), payload.size(), 512, collect_cb, &c);
  hsync::Reassembler r3;
  too_long = dropped = complete = 0;
  for (const auto& fr : c.frames) {
    hsync::Frame f;
    hsync::decode(fr.data(), fr.size(), &f);
    switch (r3.feed(f)) {
      case hsync::Reassembler::Result::TooLong: too_long++; break;
      case hsync::Reassembler::Result::Dropped: dropped++; break;
      case hsync::Reassembler::Result::Complete: complete++; break;
      default: break;
    }
  }
  TEST_ASSERT_EQUAL_INT(1, too_long);
  TEST_ASSERT_EQUAL_INT(0, complete);
  TEST_ASSERT_TRUE(dropped >= 1);
  // exactly 4096 still passes
  payload.resize(4096);
  c.frames.clear();
  hsync::split(0x20, 0, 12, payload.data(), payload.size(), 512, collect_cb, &c);
  hsync::Reassembler r2;
  hsync::Reassembler::Result last = hsync::Reassembler::Result::Partial;
  for (const auto& fr : c.frames) {
    hsync::Frame f;
    hsync::decode(fr.data(), fr.size(), &f);
    last = r2.feed(f);
  }
  TEST_ASSERT_TRUE(last == hsync::Reassembler::Result::Complete);
  TEST_ASSERT_EQUAL_UINT32(4096, r2.size());
}

void test_reassembly_keeps_flags_and_clears_more() {
  hsync::Reassembler r;
  uint8_t a[8], b[8];
  const size_t na = hsync::encode(0x10, hsync::kResp | hsync::kMore, 77, (const uint8_t*)"ab", 2, a, sizeof a);
  const size_t nb = hsync::encode(0x10, hsync::kResp, 77, (const uint8_t*)"cd", 2, b, sizeof b);
  hsync::Frame f;
  hsync::decode(a, na, &f);
  TEST_ASSERT_TRUE(r.feed(f) == hsync::Reassembler::Result::Partial);
  hsync::decode(b, nb, &f);
  TEST_ASSERT_TRUE(r.feed(f) == hsync::Reassembler::Result::Complete);
  TEST_ASSERT_EQUAL_UINT8(hsync::kResp, r.flags());
  TEST_ASSERT_EQUAL_UINT16(77, r.rid());
  TEST_ASSERT_EQUAL_UINT8(0x10, r.op());
}

void test_ack_vectors() {
  for (const auto& v : g_vec.get("acks")->a) {
    const uint32_t size = (uint32_t)v.get("size")->n;
    const auto& steps = v.get("steps")->a;
    const auto& acks = v.get("acks")->a;
    uint32_t off = 0;
    for (size_t i = 0; i < steps.size(); i++) {
      const uint32_t before = off;
      off += (uint32_t)steps[i].n;
      const bool due = hsync::ack_due(before, off, size);
      TEST_ASSERT_EQUAL_INT(acks[i].t == minijson::Value::Null ? 0 : 1, due ? 1 : 0);
      if (due) TEST_ASSERT_EQUAL_UINT32((uint32_t)acks[i].n, off);
    }
  }
}

void test_window_vectors() {
  for (const auto& v : g_vec.get("window")->a)
    TEST_ASSERT_EQUAL_UINT32((uint32_t)v.get("avail")->n,
                             hsync::window_avail((uint32_t)v.get("window")->n, (uint32_t)v.get("sent")->n,
                                                (uint32_t)v.get("acked")->n));
  TEST_ASSERT_EQUAL_UINT32(65536, hsync::window_avail(65536, 5, 9));  // acked ahead of sent: nothing outstanding
}

void test_crc32_vectors_and_incremental() {
  for (const auto& v : g_vec.get("crc32")->a) {
    const std::string& t = v.get("text")->s;
    TEST_ASSERT_EQUAL_UINT32((uint32_t)v.get("crc")->n, hsync::crc32_update(0, t.data(), t.size()));
    TEST_ASSERT_EQUAL_UINT32(sys::fsutil::crc32(t.data(), t.size()), hsync::crc32_update(0, t.data(), t.size()));
  }
  std::vector<uint8_t> big(10007);
  for (size_t i = 0; i < big.size(); i++) big[i] = (uint8_t)(i * 31 + 7);
  uint32_t c = 0;
  for (size_t off = 0; off < big.size(); off += 997) c = hsync::crc32_update(c, big.data() + off, big.size() - off < 997 ? big.size() - off : 997);
  TEST_ASSERT_EQUAL_UINT32(sys::fsutil::crc32(big.data(), big.size()), c);
}

void test_error_codes() {
  TEST_ASSERT_EQUAL_STRING("bad_path", hsync::err_code(hsync::Err::BadPath));
  TEST_ASSERT_EQUAL_STRING("no_space", hsync::err_code(hsync::Err::NoSpace));
  TEST_ASSERT_EQUAL_STRING("too_large", hsync::err_code(hsync::Err::TooLarge));
  TEST_ASSERT_EQUAL_STRING("crc", hsync::err_code(hsync::Err::Crc));
  TEST_ASSERT_EQUAL_STRING("busy", hsync::err_code(hsync::Err::Busy));
  TEST_ASSERT_EQUAL_STRING("not_found", hsync::err_code(hsync::Err::NotFound));
  TEST_ASSERT_EQUAL_STRING("bad_request", hsync::err_code(hsync::Err::BadRequest));
  TEST_ASSERT_EQUAL_STRING("unsupported", hsync::err_code(hsync::Err::Unsupported));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_vectors_load);
  RUN_TEST(test_frame_vectors_encode_and_decode);
  RUN_TEST(test_decode_rejects_short_and_encode_rejects_small_buffer);
  RUN_TEST(test_split_vectors);
  RUN_TEST(test_split_stops_on_emit_failure_and_bad_mtu);
  RUN_TEST(test_reassembly_vectors);
  RUN_TEST(test_overlong_control_message);
  RUN_TEST(test_reassembly_keeps_flags_and_clears_more);
  RUN_TEST(test_ack_vectors);
  RUN_TEST(test_window_vectors);
  RUN_TEST(test_crc32_vectors_and_incremental);
  RUN_TEST(test_error_codes);
  return UNITY_END();
}
