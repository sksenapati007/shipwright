// Ship-side string library: Lua's lstrlib.c (MIT, Lua.org, PUC-Rio) compiled with a step counter in the pattern matcher,
// so string.find/match/gmatch/gsub with a catastrophic pattern raise "pattern too complex" instead of running unbounded
// (C-side matching is invisible to the VM instruction hook).
#pragma once
#include <stdint.h>

typedef struct lua_State lua_State;

#ifdef __cplusplus
extern "C" {
#endif
int sw_luaopen_string(lua_State* L);
// Arm the counter for one pcall (limit in matcher steps) / disarm it afterwards.
void sw_strlib_arm(lua_State* L, uint32_t limit);
void sw_strlib_disarm(void);
#ifdef __cplusplus
}
#endif
