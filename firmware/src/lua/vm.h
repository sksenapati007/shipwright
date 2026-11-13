// Lua VM wrapper (plan 3.1, 1.6, Phase 4 task 4A). One ship VM at a time.
//  - Stock Lua 5.4.9 (lib/lua, unmodified luaconf.h).
//  - Heap: counting lua_Alloc on hal::power::psram_alloc(), hard cap budget::LUA_HEAP (configurable for tests).
//    A failed allocation is Lua's "not enough memory"; the host never aborts.
//  - Sandbox: libraries base, string, table, math, utf8. Removed: io os package debug coroutine dofile
//    loadfile load require collectgarbage (and warn, string.dump). print routes to a sink (ship.log).
//  - Instruction budget per callback via the count hook; once exceeded, every later hook re-raises so a ship's own
//    pcall cannot swallow it.
//  - Ship source is loaded through a streaming reader (text chunks only, never binary).
// Files that include Lua headers must #include <climits> first (Phase 0 finding); this header needs no Lua headers.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "budget.h"

struct lua_State;

namespace lua::vm {

// Streaming source reader: return the next chunk and set *n; return nullptr or *n == 0 at end.
using Reader = const char* (*)(void* ctx, size_t* n);
// Receives each print()/ship.log() line (no trailing newline, arguments joined by tab).
using PrintSink = void (*)(void* ctx, const char* line, size_t n);

constexpr size_t ERR_CAP = 256;

struct Options {
  size_t heap_cap = budget::LUA_HEAP;
  uint32_t instr_budget = budget::LUA_INSTRUCTIONS_PER_CALLBACK;
};

struct Vm {
  lua_State* L = nullptr;
  char err[ERR_CAP] = {0};  // last error message (load or pcall)
  // ---- internal state, shared with the allocator and the hook (address must stay stable) ----
  size_t heap_cap = 0;
  size_t used = 0;
  size_t peak = 0;
  bool oom = false;               // an allocation was refused since the last clear
  uint32_t instr_budget = 0;
  uint32_t instr_left = 0;
  uint32_t instr_step = 0;
  bool budget_exceeded = false;
  PrintSink print_sink = nullptr;
  void* print_ctx = nullptr;
  Vm() = default;
  Vm(const Vm&) = delete;
  Vm& operator=(const Vm&) = delete;
};

// Create the state, open the sandboxed libraries. False (vm.err set) when PSRAM or the cap cannot hold the state.
bool open(Vm& vm, const Options& opt = Options());
void close(Vm& vm);  // frees every byte back to PSRAM; safe on a closed Vm

void set_print_sink(Vm& vm, PrintSink sink, void* ctx);

// Load a ship chunk (text) through `reader`. chunkname such as "@/ships/snake.lua". On success the function is on the
// stack top. On failure vm.err holds the message and the stack is unchanged.
bool load(Vm& vm, const char* chunkname, Reader reader, void* ctx);
// Convenience: load a whole in-memory string through the streaming path.
bool load_string(Vm& vm, const char* chunkname, const char* src, size_t n);
// Load a card file (hal::fs) in 512-byte pieces. Refuses files over budget::LUA_SOURCE_MAX ("source too large").
bool load_file(Vm& vm, const char* path);

// lua_pcall with a fresh instruction budget. false: vm.err set, error value popped.
bool pcall(Vm& vm, int nargs, int nresults);
// Load + run the chunk once (defines ship.* callbacks). false: vm.err set.
bool run_chunk(Vm& vm);

void collect(Vm& vm);          // full GC (engine use and tests; ships cannot call it)
void clear_oom(Vm& vm);
void reset_peak(Vm& vm);       // peak := used

}  // namespace lua::vm
