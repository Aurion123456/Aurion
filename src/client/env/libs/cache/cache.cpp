#include "client/env/libs/cache/Cache.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/instance/instance.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "utils/utils.hpp"

#include <lapi.h>
#include <lgc.h>
#include <lstate.h>
#include <lualib.h>
namespace HelpFunc
{
void ValidateInstance(lua_State* L, int idx)
{
    const char* type_name = luaL_typename(L, idx);
    if (!type_name || strcmp(type_name, "Instance") != 0 || lua_type(L, idx) != LUA_TUSERDATA ||
        lua_objlen(L, idx) < static_cast<int>(sizeof(void*)))
    {
        luaL_typeerrorL(L, idx, "Instance");
    }
}
} // namespace HelpFunc

namespace Cache
{
static inline void luaL_trimstack(lua_State* L, int n)
{
    lua_settop(L, n);
}

static bool read_instance_pointer(lua_State* L, int idx, uintptr_t& out)
{
    HelpFunc::ValidateInstance(L, idx);
    if (lua_type(L, idx) != LUA_TUSERDATA ||
        lua_objlen(L, idx) < static_cast<int>(sizeof(uintptr_t)))
        return false;

    const void* payload = lua_touserdata(L, idx);
    if (!payload)
        return false;

    memcpy(&out, payload, sizeof(out));
    return true;
}

static bool push_cache_table(lua_State* L)
{
    if (!lua_checkstack(L, 3))
        return false;

    lua_pushlightuserdata(L, (void*)Roblox::PushInstance);
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_type(L, -1) != LUA_TTABLE)
    {
        lua_pop(L, 1);
        return false;
    }
    return true;
}

int invalidate(lua_State* L)
{
    uintptr_t rawUserdata = 0;
    if (!read_instance_pointer(L, 1, rawUserdata))
        return 0;
    if (!push_cache_table(L))
        return 0;

    lua_pushlightuserdata(L, reinterpret_cast<void*>(rawUserdata));
    lua_pushnil(L);
    lua_rawset(L, -3);

    return 0;
}

int replace(lua_State* L)
{
    uintptr_t rawUserdata = 0;
    uintptr_t cachedUserdata = 0;
    if (!read_instance_pointer(L, 1, rawUserdata) || !read_instance_pointer(L, 2, cachedUserdata))
        return 0;
    if (!push_cache_table(L))
        return 0;

    lua_pushlightuserdata(L, reinterpret_cast<void*>(rawUserdata));
    lua_pushvalue(L, 2);
    lua_rawset(L, -3);

    return 0;
}

int iscached(lua_State* L)
{
    uintptr_t rawUserdata = 0;
    if (!read_instance_pointer(L, 1, rawUserdata))
        return 0;
    if (!push_cache_table(L))
    {
        lua_pushboolean(L, 0);
        return 1;
    }

    lua_pushlightuserdata(L, reinterpret_cast<void*>(rawUserdata));
    lua_rawget(L, -2);
    lua_pushboolean(L, lua_rawequal(L, -1, 1) != 0);

    return 1;
}

int getreg(lua_State* L)
{
    Cache::luaL_trimstack(L, (int)0);

    lua_rawcheckstack(L, 1);
    luaC_threadbarrier(L);

    lua_pushvalue(L, LUA_REGISTRYINDEX);
    return 1;
}

int compareinstances(lua_State* L)
{
    uintptr_t instance_one = 0;
    uintptr_t instance_two = 0;
    if (!read_instance_pointer(L, 1, instance_one) || !read_instance_pointer(L, 2, instance_two))
        return 0;

    lua_pushboolean(L, instance_one == instance_two);

    return 1;
}

void register_lib(lua_State* L)
{
    if (!L)
        return;

    lua_newtable(L);

    Environment->make_table_function(L, ("invalidate"), invalidate, funcnameinc++);
    Environment->make_table_function(L, ("iscached"), iscached, funcnameinc++);
    Environment->make_table_function(L, ("replace"), replace, funcnameinc++);

    lua_setglobal(L, ("cache"));

    Environment->make_global(L, ("getreg"), getreg, funcnameinc++);
    Environment->make_global(L, ("getregistry"), getreg, funcnameinc++);
    Environment->make_global(L, ("compareinstances"), compareinstances, funcnameinc++);
}
} // namespace Cache
