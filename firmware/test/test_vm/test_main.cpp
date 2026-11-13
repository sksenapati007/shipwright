// test_vm (Phase 4, task 4A): allocator cap and "not enough memory", instruction budget, sandbox, print routing,
// streaming lua_load, exact peak counter, allocations through hal::power::psram_alloc (host counting stub).
#include <time.h>
#include <climits>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <string>
#include <unity.h>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}
#include "hal/host/hooks.h"
#include "hal/power.h"
#include "lua/vm.h"

using lua::vm::Vm;

void setUp() { hal::host::reset_all(); }
void tearDown() {}

struct Src {
  const char* p;
  size_t left;
  size_t piece;
  int chunks;
};
static const char* piece_reader(void* ctx, size_t* n) {
  Src* s = (Src*)ctx;
  if (s->left == 0) {
    *n = 0;
    return nullptr;
  }
  size_t k = s->left < s->piece ? s->left : s->piece;
  const char* r = s->p;
  s->p += k;
  s->left -= k;
  s->chunks++;
  *n = k;
  return r;
}

static bool run(Vm& vm, const char* src) {
  if (!lua::vm::load_string(vm, "=t", src, strlen(src))) return false;
  return lua::vm::pcall(vm, 0, 0);
}

struct Captured {
  std::string text;
};
static void capture(void* ctx, const char* line, size_t n) {
  ((Captured*)ctx)->text.append(line, n);
  ((Captured*)ctx)->text.push_back('\n');
}

void test_alloc_goes_through_psram_and_returns() {
  const uint32_t before = hal::power::psram_free();
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  TEST_ASSERT_TRUE(hal::power::psram_free() < before);
  TEST_ASSERT_EQUAL_UINT32(before - hal::power::psram_free(), (uint32_t)vm.used);  // exact accounting
  TEST_ASSERT_TRUE(run(vm, "local t = {} for i = 1, 1000 do t[i] = 'x' .. i end"));
  TEST_ASSERT_EQUAL_UINT32(before - hal::power::psram_free(), (uint32_t)vm.used);
  lua::vm::close(vm);
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());  // every byte went back
  lua::vm::close(vm);                                          // double close is safe
}

void test_gc_metamethod_is_refused_so_close_cannot_hang() {
  // Finalizers run with debug hooks off, so no budget could stop a runaway __gc: setmetatable refuses it.
  const uint32_t before = hal::power::psram_free();
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  TEST_ASSERT_FALSE(run(vm, "setmetatable({}, {__gc = function() while true do end end})"));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "__gc"));
  TEST_ASSERT_TRUE(run(vm, "local t = setmetatable({}, {__index = function() return 7 end}) assert(t.x == 7)"));
  lua::vm::close(vm);  // returns at once
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
}

void test_gc_bypass_via_index_rawset_is_refused() {
  // setmetatable must read __gc raw: an __index on the metatable that rawsets __gc must not slip a finalizer through.
  const uint32_t before = hal::power::psram_free();
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  // The raw lookup never fires the __index, so no __gc is ever installed and nothing is marked for finalization
  // (the same raw lookup Lua itself uses). Either way no finalizer can run: close() returns and PSRAM is freed.
  TEST_ASSERT_TRUE(run(vm,
                       "local mt = {} setmetatable(mt, {__index = function(t, k) if k == '__gc' then "
                       "rawset(t, '__gc', function() while true do end end) end end}) setmetatable({}, mt) "
                       "assert(rawget(mt, '__gc') == nil)"));
  // A __gc set directly stays refused.
  TEST_ASSERT_FALSE(run(vm, "setmetatable({}, {__gc = function() while true do end end})"));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "__gc"));
  lua::vm::close(vm);  // returns at once
  TEST_ASSERT_EQUAL_UINT32(before, hal::power::psram_free());
}

void test_default_cap_is_one_mib() {
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  TEST_ASSERT_EQUAL_UINT32(1048576, (uint32_t)vm.heap_cap);
  lua::vm::close(vm);
}

void test_cap_gives_not_enough_memory_and_host_survives() {
  lua::vm::Options o;
  o.heap_cap = 128 * 1024;
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm, o));
  TEST_ASSERT_FALSE(run(vm, "local t = {} for i = 1, 1000000 do t[i] = {i} end"));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "not enough memory"));
  TEST_ASSERT_TRUE(vm.oom);
  TEST_ASSERT_TRUE(vm.used <= o.heap_cap);
  TEST_ASSERT_TRUE(vm.peak <= o.heap_cap);
  // a single huge string is refused too
  TEST_ASSERT_FALSE(run(vm, "local s = string.rep('x', 100000000)"));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "not enough memory"));
  // the VM is still usable once the garbage is collected
  lua::vm::collect(vm);
  lua::vm::clear_oom(vm);
  TEST_ASSERT_TRUE(run(vm, "x = 1 + 1"));
  TEST_ASSERT_FALSE(vm.oom);
  lua::vm::close(vm);
}

void test_infinite_loop_stopped_by_budget() {
  lua::vm::Options o;
  o.instr_budget = 100000;
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm, o));
  TEST_ASSERT_FALSE(run(vm, "while true do end"));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "instruction budget"));
  TEST_ASSERT_TRUE(vm.budget_exceeded);
  // a ship's own pcall cannot swallow it
  TEST_ASSERT_FALSE(run(vm, "while true do pcall(function() while true do end end) end"));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "instruction budget"));
  // the next call gets a fresh budget
  TEST_ASSERT_TRUE(run(vm, "local n = 0 for i = 1, 1000 do n = n + i end"));
  TEST_ASSERT_FALSE(vm.budget_exceeded);
  lua::vm::close(vm);
}

void test_catastrophic_pattern_errors_within_budget() {
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  const char* bad[] = {
      "string.find(string.rep('a',40), string.rep('a*',40)..'b')",
      "string.match(string.rep('a',40), string.rep('a*',40)..'b')",
      "for w in string.gmatch(string.rep('a',40), string.rep('a*',40)..'b') do end",
      "string.gsub(string.rep('a',40), string.rep('a*',40)..'b', 'x')",
  };
  for (const char* src : bad) {
    const uint32_t t0 = (uint32_t)clock();
    TEST_ASSERT_FALSE(run(vm, src));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(vm.err, "pattern too complex"), vm.err);
    TEST_ASSERT_TRUE((clock() - t0) < 5 * CLOCKS_PER_SEC);
  }
  // a pcall in the ship cannot turn it into an unbounded loop
  TEST_ASSERT_FALSE(run(vm, "while true do pcall(string.find, string.rep('a',40), string.rep('a*',40)..'b') end"));
  // normal patterns still work, and the next call gets fresh steps
  TEST_ASSERT_TRUE(run(vm,
      "assert(string.find('hello world', 'o w') == 5)"
      "assert(string.match('key=val', '(%w+)=(%w+)') == 'key')"
      "assert(string.gsub('a,b,c', ',', ';') == 'a;b;c')"
      "local n=0 for w in string.gmatch('one two three', '%a+') do n=n+1 end assert(n==3)"
      "assert(string.find(string.rep('a',5000), 'b') == nil)"));
  lua::vm::close(vm);
}

void test_default_budget_allows_real_work() {
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  TEST_ASSERT_EQUAL_UINT32(2000000, vm.instr_budget);
  TEST_ASSERT_TRUE(run(vm, "local n = 0 for i = 1, 100000 do n = n + i end"));
  TEST_ASSERT_FALSE(run(vm, "local n = 0 for i = 1, 100000000 do n = n + i end"));
  lua::vm::close(vm);
}

void test_removed_globals_are_nil() {
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  const char* gone[] = {"io", "os", "package", "debug", "coroutine", "dofile", "loadfile",
                        "load", "require", "collectgarbage", "loadstring", "warn"};
  for (const char* g : gone) {
    lua_getglobal(vm.L, g);
    TEST_ASSERT_TRUE_MESSAGE(lua_isnil(vm.L, -1), g);
    lua_pop(vm.L, 1);
  }
  const char* kept[] = {"string", "table", "math", "utf8", "print", "pairs", "ipairs", "pcall", "error",
                        "select", "tostring", "tonumber", "type", "setmetatable", "next", "assert"};
  for (const char* g : kept) {
    lua_getglobal(vm.L, g);
    TEST_ASSERT_FALSE_MESSAGE(lua_isnil(vm.L, -1), g);
    lua_pop(vm.L, 1);
  }
  TEST_ASSERT_TRUE(run(vm, "assert(string.dump == nil)"));
  TEST_ASSERT_TRUE(run(vm, "assert(math.floor(2.5) == 2 and utf8.len('abc') == 3 and #table.concat({1,2}) == 2)"));
  // binary chunks are refused by the loader
  Src s{"\x1bLua", 4, 4, 0};
  TEST_ASSERT_FALSE(lua::vm::load(vm, "=bin", piece_reader, &s));
  lua::vm::close(vm);
}

void test_print_routed() {
  Vm vm;
  Captured cap;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  lua::vm::set_print_sink(vm, capture, &cap);
  TEST_ASSERT_TRUE(run(vm, "print('hello', 42, nil, true) print()"));
  TEST_ASSERT_EQUAL_STRING("hello\t42\tnil\ttrue\n\n", cap.text.c_str());
  lua::vm::close(vm);
}

void test_streaming_load() {
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  const char* src = "-- @ship T\nx = 0\nfor i = 1, 10 do x = x + i end\nfunction f() return x end\n";
  Src s{src, strlen(src), 5, 0};
  TEST_ASSERT_TRUE(lua::vm::load(vm, "@/ships/t.lua", piece_reader, &s));
  TEST_ASSERT_TRUE(s.chunks > 5);  // it really arrived in pieces
  TEST_ASSERT_TRUE(lua::vm::pcall(vm, 0, 0));
  lua_getglobal(vm.L, "f");
  TEST_ASSERT_TRUE(lua::vm::pcall(vm, 0, 1));
  TEST_ASSERT_EQUAL(55, (int)lua_tointeger(vm.L, -1));
  lua_pop(vm.L, 1);
  // syntax error carries chunkname and line
  const char* bad = "x = 1\ny = = 2\n";
  Src b{bad, strlen(bad), 4, 0};
  TEST_ASSERT_FALSE(lua::vm::load(vm, "@/ships/bad.lua", piece_reader, &b));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "bad.lua:2:"));
  lua::vm::close(vm);
}

void test_runtime_error_has_line() {
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  const char* src = "local a = 1\nlocal b = nil\nreturn b.x\n";
  TEST_ASSERT_TRUE(lua::vm::load_string(vm, "@ship.lua", src, strlen(src)));
  TEST_ASSERT_FALSE(lua::vm::pcall(vm, 0, 0));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "ship.lua:3:"));
  TEST_ASSERT_EQUAL(0, lua_gettop(vm.L));
  lua::vm::close(vm);
}

void test_peak_counter_exact() {
  const uint32_t before = hal::power::psram_free();
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  lua::vm::collect(vm);
  lua::vm::reset_peak(vm);
  const size_t base = vm.used;
  TEST_ASSERT_EQUAL_UINT32((uint32_t)base, (uint32_t)vm.peak);
  TEST_ASSERT_TRUE(run(vm, "big = string.rep('x', 200000)"));
  TEST_ASSERT_TRUE(vm.peak >= base + 200000);
  TEST_ASSERT_TRUE(vm.peak < base + 3 * 200000);  // string.rep's buffer doubling is part of the true peak
  const size_t peak = vm.peak;
  TEST_ASSERT_TRUE(vm.used <= peak);
  TEST_ASSERT_EQUAL_UINT32(before - hal::power::psram_free(), (uint32_t)vm.used);  // used matches the PSRAM stub
  TEST_ASSERT_TRUE(run(vm, "big = nil"));
  lua::vm::collect(vm);
  TEST_ASSERT_TRUE(vm.used < peak - 190000);
  TEST_ASSERT_EQUAL_UINT32((uint32_t)peak, (uint32_t)vm.peak);  // peak is a high-water mark
  lua::vm::reset_peak(vm);
  TEST_ASSERT_EQUAL_UINT32((uint32_t)vm.used, (uint32_t)vm.peak);
  lua::vm::close(vm);
}

void test_load_file_streams_and_caps_size() {
  char tmpl[] = "/tmp/vmtestXXXXXX";
  TEST_ASSERT_NOT_NULL(mkdtemp(tmpl));
  std::string root = tmpl;
  FILE* f = fopen((root + "/a.lua").c_str(), "wb");
  std::string body = "total = 0\n";
  for (int i = 0; i < 200; i++) body += "total = total + 1 -- padding padding padding\n";
  fwrite(body.data(), 1, body.size(), f);
  fclose(f);
  f = fopen((root + "/big.lua").c_str(), "wb");
  std::string big(131073, '-');
  fwrite(big.data(), 1, big.size(), f);
  fclose(f);
  hal::host::fs_set_root(root.c_str());
  TEST_ASSERT_TRUE(hal::fs::mount());
  Vm vm;
  TEST_ASSERT_TRUE(lua::vm::open(vm));
  TEST_ASSERT_TRUE(body.size() > 512);
  TEST_ASSERT_TRUE(lua::vm::load_file(vm, "/a.lua"));
  TEST_ASSERT_TRUE(lua::vm::pcall(vm, 0, 0));
  lua_getglobal(vm.L, "total");
  TEST_ASSERT_EQUAL(200, (int)lua_tointeger(vm.L, -1));
  lua_pop(vm.L, 1);
  TEST_ASSERT_FALSE(lua::vm::load_file(vm, "/big.lua"));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "too large"));
  TEST_ASSERT_FALSE(lua::vm::load_file(vm, "/missing.lua"));
  TEST_ASSERT_NOT_NULL(strstr(vm.err, "cannot open"));
  lua::vm::close(vm);
  std::string cmd = "rm -rf " + root;
  (void)!system(cmd.c_str());
}

void test_open_fails_cleanly_when_psram_exhausted() {
  hal::host::power_set_psram_total(2048);
  Vm vm;
  TEST_ASSERT_FALSE(lua::vm::open(vm));
  TEST_ASSERT_NULL(vm.L);
  TEST_ASSERT_TRUE(strlen(vm.err) > 0);
  TEST_ASSERT_EQUAL_UINT32(2048, hal::power::psram_free());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_alloc_goes_through_psram_and_returns);
  RUN_TEST(test_gc_metamethod_is_refused_so_close_cannot_hang);
  RUN_TEST(test_gc_bypass_via_index_rawset_is_refused);
  RUN_TEST(test_default_cap_is_one_mib);
  RUN_TEST(test_cap_gives_not_enough_memory_and_host_survives);
  RUN_TEST(test_infinite_loop_stopped_by_budget);
  RUN_TEST(test_catastrophic_pattern_errors_within_budget);
  RUN_TEST(test_default_budget_allows_real_work);
  RUN_TEST(test_removed_globals_are_nil);
  RUN_TEST(test_print_routed);
  RUN_TEST(test_streaming_load);
  RUN_TEST(test_runtime_error_has_line);
  RUN_TEST(test_peak_counter_exact);
  RUN_TEST(test_load_file_streams_and_caps_size);
  RUN_TEST(test_open_fails_cleanly_when_psram_exhausted);
  return UNITY_END();
}
