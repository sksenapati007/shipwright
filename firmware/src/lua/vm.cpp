#include <climits>  // first: Phase 0 finding for files that include Lua headers

#include "lua/vm.h"

#include <stdio.h>
#include <string.h>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "lua/ship_strlib.h"
}

#include "hal/fs.h"
#include "hal/power.h"
#include "sys/perf.h"

namespace lua::vm {
namespace {

constexpr uint32_t HOOK_STEP = 1000;  // VM instructions between budget checks

// ponytail: one psram_alloc per Lua object and copy-on-realloc (the frozen HAL has no realloc), upgrade path: add
// hal::power::psram_realloc (heap_caps_realloc) in a HAL revision if the on-device bench shows allocator cost.
void* lua_alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
  Vm* vm = static_cast<Vm*>(ud);
  if (!ptr) osize = 0;
  if (nsize == 0) {
    if (ptr) {
      hal::power::psram_free_block(ptr);
      vm->used -= osize;
    }
    return nullptr;
  }
  if (ptr && nsize == osize) return ptr;
  if (nsize > osize && vm->used - osize + nsize > vm->heap_cap) {
    vm->oom = true;
    return nullptr;
  }
  void* np = hal::power::psram_alloc(nsize);
  if (!np) {
    if (ptr && nsize < osize) {  // Lua assumes shrinking cannot fail: keep the old block
      vm->used -= osize - nsize;
      return ptr;
    }
    vm->oom = true;
    return nullptr;
  }
  if (ptr) {
    memcpy(np, ptr, osize < nsize ? osize : nsize);
    hal::power::psram_free_block(ptr);
  }
  vm->used = vm->used - osize + nsize;
  if (vm->used > vm->peak) vm->peak = vm->used;
  return np;
}

Vm* vm_of(lua_State* L) {
  void* ud = nullptr;
  lua_getallocf(L, &ud);
  return static_cast<Vm*>(ud);
}

void budget_hook(lua_State* L, lua_Debug*) {
  Vm* vm = vm_of(L);
  if (!vm->budget_exceeded) {
    if (vm->instr_left > vm->instr_step) {
      vm->instr_left -= vm->instr_step;
      return;
    }
    vm->instr_left = 0;
    vm->budget_exceeded = true;
    lua_sethook(L, budget_hook, LUA_MASKCOUNT, 1);  // from now on trap on every instruction
  }
  // Re-raised on every later instruction so a ship-level pcall cannot swallow the stop.
  luaL_error(L, "instruction budget exceeded");
}

int l_print(lua_State* L) {
  Vm* vm = vm_of(L);
  int n = lua_gettop(L);
  luaL_Buffer b;
  luaL_buffinit(L, &b);
  for (int i = 1; i <= n; i++) {
    luaL_tolstring(L, i, nullptr);
    if (i > 1) luaL_addchar(&b, '\t');
    luaL_addvalue(&b);
  }
  luaL_pushresult(&b);
  size_t len;
  const char* s = lua_tolstring(L, -1, &len);
  if (vm->print_sink) vm->print_sink(vm->print_ctx, s, len);
  return 0;
}

// Finalizers run with debug hooks disabled (GCTM clears allowhook), so no instruction budget can bound a __gc: the
// sandbox refuses to install one. Lua marks an object for finalization only when __gc is present at setmetatable time.
int l_setmetatable(lua_State* L) {
  if (lua_istable(L, 2) && (lua_pushliteral(L, "__gc"), lua_rawget(L, 2)) != LUA_TNIL) return luaL_error(L, "__gc is not allowed in ships");
  lua_settop(L, 2);
  lua_pushvalue(L, lua_upvalueindex(1));
  lua_insert(L, 1);
  lua_call(L, 2, 1);
  return 1;
}

int open_libs(lua_State* L) {
  static const luaL_Reg libs[] = {{LUA_GNAME, luaopen_base},   {LUA_STRLIBNAME, sw_luaopen_string},
                                  {LUA_TABLIBNAME, luaopen_table}, {LUA_MATHLIBNAME, luaopen_math},
                                  {LUA_UTF8LIBNAME, luaopen_utf8}, {nullptr, nullptr}};
  for (const luaL_Reg* l = libs; l->func; l++) {
    luaL_requiref(L, l->name, l->func, 1);
    lua_pop(L, 1);
  }
  static const char* const removed[] = {"dofile", "loadfile", "load", "require", "collectgarbage", "loadstring", "warn", nullptr};
  for (int i = 0; removed[i]; i++) {
    lua_pushnil(L);
    lua_setglobal(L, removed[i]);
  }
  lua_getglobal(L, LUA_STRLIBNAME);
  lua_pushnil(L);
  lua_setfield(L, -2, "dump");
  lua_pop(L, 1);
  lua_pushcfunction(L, l_print);
  lua_setglobal(L, "print");
  lua_getglobal(L, "setmetatable");
  lua_pushcclosure(L, l_setmetatable, 1);
  lua_setglobal(L, "setmetatable");
  return 0;
}

void set_err(Vm& vm, const char* msg) {
  snprintf(vm.err, ERR_CAP, "%s", msg ? msg : "unknown error");
}

// Pops the error value on the stack top into vm.err.
void take_error(Vm& vm) {
  const char* m = lua_tostring(vm.L, -1);
  if (m) set_err(vm, m);
  else {
    char buf[64];
    snprintf(buf, sizeof buf, "(error object is a %s value)", luaL_typename(vm.L, -1));
    set_err(vm, buf);
  }
  lua_pop(vm.L, 1);
}

struct ReadAdapter {
  Reader r;
  void* ctx;
};
const char* lua_reader(lua_State*, void* ud, size_t* sz) {
  ReadAdapter* a = static_cast<ReadAdapter*>(ud);
  size_t n = 0;
  const char* p = a->r(a->ctx, &n);
  if (!p || n == 0) {
    *sz = 0;
    return nullptr;
  }
  *sz = n;
  return p;
}

struct StrSrc {
  const char* p;
  size_t left;
};
const char* str_reader(void* ctx, size_t* n) {
  StrSrc* s = static_cast<StrSrc*>(ctx);
  if (s->left == 0) {
    *n = 0;
    return nullptr;
  }
  const char* r = s->p;
  *n = s->left;  // single piece; the streaming path is the same code
  s->p += s->left;
  s->left = 0;
  return r;
}

struct FileSrc {
  hal::fs::File* f;
  char buf[512];
};
const char* file_reader(void* ctx, size_t* n) {
  FileSrc* s = static_cast<FileSrc*>(ctx);
  *n = hal::fs::read(s->f, s->buf, sizeof s->buf);
  return *n ? s->buf : nullptr;
}

}  // namespace

bool open(Vm& vm, const Options& opt) {
  if (vm.L) close(vm);
  vm.err[0] = 0;
  vm.heap_cap = opt.heap_cap;
  vm.used = vm.peak = 0;
  vm.oom = false;
  vm.instr_budget = opt.instr_budget;
  vm.instr_step = opt.instr_budget < HOOK_STEP ? (opt.instr_budget ? opt.instr_budget : 1) : HOOK_STEP;
  vm.instr_left = opt.instr_budget;
  vm.budget_exceeded = false;
  vm.print_sink = nullptr;
  vm.print_ctx = nullptr;
  lua_State* L = lua_newstate(lua_alloc, &vm);
  if (!L) {
    set_err(vm, "not enough memory");
    return false;
  }
  lua_pushcfunction(L, open_libs);
  if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
    vm.L = L;
    take_error(vm);
    vm.L = nullptr;
    lua_close(L);
    vm.used = 0;
    return false;
  }
  vm.L = L;
  return true;
}

void close(Vm& vm) {
  if (!vm.L) return;
  lua_close(vm.L);
  vm.L = nullptr;
  vm.used = 0;
}

void set_print_sink(Vm& vm, PrintSink sink, void* ctx) {
  vm.print_sink = sink;
  vm.print_ctx = ctx;
}

bool load(Vm& vm, const char* chunkname, Reader reader, void* ctx) {
  if (!vm.L) {
    set_err(vm, "vm closed");
    return false;
  }
  sys::perf::Boost boost;  // compiling a ship is CPU work too
  vm.err[0] = 0;
  ReadAdapter a{reader, ctx};
  if (lua_load(vm.L, lua_reader, &a, chunkname, "t") != LUA_OK) {  // "t": text only, never binary
    take_error(vm);
    return false;
  }
  return true;
}

bool load_string(Vm& vm, const char* chunkname, const char* src, size_t n) {
  StrSrc s{src, n};
  return load(vm, chunkname, str_reader, &s);
}

bool load_file(Vm& vm, const char* path) {
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) {
    snprintf(vm.err, ERR_CAP, "cannot open %s", path);
    return false;
  }
  if (hal::fs::size(f) > budget::LUA_SOURCE_MAX) {
    hal::fs::close(f);
    set_err(vm, "source too large");
    return false;
  }
  FileSrc s;
  s.f = f;
  char name[96];
  snprintf(name, sizeof name, "@%s", path);
  bool ok = load(vm, name, file_reader, &s);
  hal::fs::close(f);
  return ok;
}

bool pcall(Vm& vm, int nargs, int nresults) {
  sys::perf::Boost boost;  // every Lua callback runs at the boost clock
  vm.err[0] = 0;
  vm.instr_left = vm.instr_budget;
  vm.budget_exceeded = false;
  lua_sethook(vm.L, budget_hook, LUA_MASKCOUNT, (int)vm.instr_step);
  const uint64_t steps = (uint64_t)vm.instr_budget * 4;  // matcher steps share the budget (ship_strlib.c)
  sw_strlib_arm(vm.L, steps > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(steps ? steps : 1));
  int st = lua_pcall(vm.L, nargs, nresults, 0);
  sw_strlib_disarm();
  lua_sethook(vm.L, nullptr, 0, 0);
  if (st != LUA_OK) {
    take_error(vm);
    return false;
  }
  return true;
}

bool run_chunk(Vm& vm) { return pcall(vm, 0, 0); }

void collect(Vm& vm) {
  if (vm.L) lua_gc(vm.L, LUA_GCCOLLECT);
}
void clear_oom(Vm& vm) { vm.oom = false; }
void reset_peak(Vm& vm) { vm.peak = vm.used; }

}  // namespace lua::vm
