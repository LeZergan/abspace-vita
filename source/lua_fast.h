#ifndef LUA_FAST_H
#define LUA_FAST_H
#include <so_util/so_util.h>

/// Puts a faster loop in front of the game's Lua interpreter (see lua_fast.c).
void lua_fast_install(so_module *mod);
#endif
