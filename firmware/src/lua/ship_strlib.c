// Copyright (C) 1994-2024 Lua.org, PUC-Rio (MIT license, see NOTICE). This file compiles the vendored lstrlib.c with
// l_unlikely() (evaluated at every do_match() entry) turned into a step counter. No vendored source is modified.
#include <limits.h>
#include <stdint.h>

#include "lua/ship_strlib.h"

#define LUA_LIB
#include "luaconf.h"
#include "lauxlib.h"
#include "lua.h"

static lua_State* g_L;
static uint32_t g_steps, g_limit;

static void sw_tick(void) {
  if (!g_L) return;
  if (++g_steps > g_limit) {
    g_steps = g_limit;  // saturate: a ship pcall that swallows the error trips again at once
    luaL_error(g_L, "pattern too complex");
  }
}

void sw_strlib_arm(lua_State* L, uint32_t limit) {
  g_L = L;
  g_steps = 0;
  g_limit = limit;
}
void sw_strlib_disarm(void) { g_L = NULL; }

#undef l_unlikely
#define l_unlikely(x) (sw_tick(), luai_unlikely(x))
#define luaopen_string sw_luaopen_string

#include "../../lib/lua/src/lstrlib.c"
