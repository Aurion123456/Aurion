#include "client/env/libs/lua_state_proxy/lua_state_proxy.hpp"

#include "client/env/env.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"
#include "core/scheduler/scheduler.hpp"

#include <lgc.h>
#include <lmem.h>

#include <cstring>

namespace LuaStateProxy
{
int L_Proxy_Execute(lua_State* L);
int L_Proxy_GetActors(lua_State* L);
} // namespace LuaStateProxy

namespace LuaStateProxy
{
std::atomic<int> g_NextId{1};
const char* kProxyMeta = ("LuaStateProxy");
constexpr uint64_t kProxyMagic = 0x50524F58594D4147ULL;
constexpr const char* kProxyEventsKey = "LuaStateProxy_Events";
} // namespace LuaStateProxy

namespace LuaStateProxy
{
static bool IsUsableLuaState(lua_State* state)
{
    if (!state)
        return false;
    __try
    {
        return state->tt == LUA_TTHREAD && state->global != nullptr && state->global->mainthread != nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static int ProxyGc(lua_State* L);

static ProxyData* GetProxy(lua_State* L, int idx)
{
    if (lua_type(L, idx) != LUA_TUSERDATA || lua_objlen(L, idx) < sizeof(ProxyData))
        return nullptr;
    void* ud = lua_touserdata(L, idx);
    if (!ud)
        return nullptr;

    if (!lua_getmetatable(L, idx))
        return nullptr;
    lua_pushstring(L, kProxyMeta);
    lua_rawget(L, LUA_REGISTRYINDEX);
    const bool ok = lua_rawequal(L, -1, -2) != 0;
    lua_pop(L, 2);
    if (!ok)
        return nullptr;

    auto* pd = static_cast<ProxyData*>(ud);
    if (pd->magic != kProxyMagic || !pd->state)
        return nullptr;
    return pd;
}

static void EnsureMeta(lua_State* L)
{
    lua_pushstring(L, kProxyMeta);
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    lua_pop(L, 1);

    lua_newtable(L);

    lua_pushcfunction(L, L_Proxy_Index, ("__index"));
    lua_setfield(L, -2, ("__index"));

    lua_pushcfunction(L, ProxyGc, ("__gc"));
    lua_setfield(L, -2, ("__gc"));

    lua_pushstring(L, ("LuaStateProxy"));
    lua_setfield(L, -2, ("__type"));
    lua_pushstring(L, ("The metatable is locked"));
    lua_setfield(L, -2, ("__metatable"));

    lua_pushstring(L, kProxyMeta);
    lua_pushvalue(L, -2);
    lua_rawset(L, LUA_REGISTRYINDEX);
    lua_pop(L, 1);
}

static int ProxyGc(lua_State* L)
{
    if (lua_type(L, 1) != LUA_TUSERDATA || lua_objlen(L, 1) < sizeof(ProxyData))
        return 0;
    auto* pd = static_cast<ProxyData*>(lua_touserdata(L, 1));
    if (!pd || pd->magic != kProxyMagic)
        return 0;
    pd->magic = 0;

    lua_pushstring(L, kProxyEventsKey);
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_istable(L, -1) && !lua_getreadonly(L, -1))
    {
        lua_pushlightuserdata(L, pd);
        lua_pushnil(L);
        lua_rawset(L, -3);
    }
    lua_pop(L, 1);

    pd->state = nullptr;
    return 0;
}

static void PushProxy(lua_State* L, lua_State* target, bool isActor)
{
    if (!target)
    {
        lua_pushnil(L);
        return;
    }

    EnsureMeta(L);

    ProxyData* pd = static_cast<ProxyData*>(lua_newuserdata(L, sizeof(ProxyData)));
    pd->state = target;
    pd->id = g_NextId.fetch_add(1, std::memory_order_relaxed);
    pd->isActorState = isActor;
    pd->magic = kProxyMagic;

    lua_pushstring(L, kProxyMeta);
    lua_rawget(L, LUA_REGISTRYINDEX);
    lua_setmetatable(L, -2);
}

void PushProxyForState(lua_State* L, lua_State* target, bool isActor)
{
    PushProxy(L, target, isActor);
}

// Get or create a Signal Event for a proxy. Pushes Event on stack.
static void GetProxyEvent(lua_State* L, int proxyIdx)
{
    if (!lua_checkstack(L, 8))
    {
        lua_pushnil(L);
        return;
    }

    void* ud = lua_touserdata(L, proxyIdx);
    if (!ud)
    {
        lua_pushnil(L);
        return;
    }

    // Look up in registry without invoking any registry metamethod.
    lua_pushstring(L, kProxyEventsKey);
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushstring(L, kProxyEventsKey);
        lua_pushvalue(L, -2);
        lua_rawset(L, LUA_REGISTRYINDEX);
    }

    lua_pushlightuserdata(L, ud);
    lua_rawget(L, -2);

    if (!lua_isnil(L, -1))
    {
        lua_remove(L, -2);
        return;
    }
    lua_pop(L, 1); // pop nil

    // Create new Signal
    lua_getglobal(L, ("Signal"));
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_pop(L, 1);
        lua_pushnil(L);
        return;
    }
    lua_rawgetfield(L, -1, ("new"));
    lua_remove(L, -2); // remove Signal table
    if (lua_isfunction(L, -1))
    {
        if (lua_pcall(L, 0, 1, 0) == LUA_OK)
        {
            // Store in events table (stack: eventsTable, newSignal)
            lua_pushlightuserdata(L, ud);
            lua_pushvalue(L, -2);
            lua_rawset(L, -4);
            lua_remove(L, -2); // remove events table
            return;
        }
        lua_pop(L, 1); // pop error object
    }
    else
    {
        lua_pop(L, 1); // pop non-function
    }
    lua_pop(L, 1); // pop events table
    lua_pushnil(L);
}
} // namespace LuaStateProxy

namespace LuaStateProxy
{
int L_Proxy_Index(lua_State* L)
{
    ProxyData* pd = GetProxy(L, 1);
    if (!pd)
    {
        luaL_error(L, ("invalid LuaStateProxy"));
        return 0;
    }

    size_t keyLen = 0;
    const char* key = luaL_checklstring(L, 2, &keyLen);
    const auto keyIs = [key, keyLen](const char* literal) -> bool
    {
        const size_t literalLen = strlen(literal);
        return keyLen == literalLen && memcmp(key, literal, literalLen) == 0;
    };

    if (keyIs("Id"))
    {
        lua_pushinteger(L, pd->id);
        return 1;
    }

    if (keyIs("IsActorState"))
    {
        lua_pushboolean(L, pd->isActorState ? 1 : 0);
        return 1;
    }

    if (keyIs("Execute"))
    {
        lua_pushvalue(L, 1);
        lua_pushcclosure(L, L_Proxy_Execute, "Execute", 1);
        return 1;
    }

    if (keyIs("GetActors"))
    {
        lua_pushvalue(L, 1);
        lua_pushcclosure(L, L_Proxy_GetActors, "GetActors", 1);
        return 1;
    }

    if (keyIs("Event"))
    {
        GetProxyEvent(L, 1);
        return 1;
    }

    lua_pushnil(L);
    return 1;
}
} // namespace LuaStateProxy

namespace LuaStateProxy
{
// Copy a value into another VM. Cross-global xmove is illegal in Luau
// (it requires both states to share a global), so values that have no
// portable representation become nil instead of corrupting the target VM.
static void PushPortableValue(lua_State* src, int idx, lua_State* dst)
{
    switch (lua_type(src, idx))
    {
    case LUA_TNIL:
        lua_pushnil(dst);
        break;
    case LUA_TBOOLEAN:
        lua_pushboolean(dst, lua_toboolean(src, idx));
        break;
    case LUA_TNUMBER:
        lua_pushnumber(dst, lua_tonumber(src, idx));
        break;
    case LUA_TSTRING:
    {
        size_t len = 0;
        const char* str = lua_tolstring(src, idx, &len);
        lua_pushlstring(dst, str ? str : "", len);
        break;
    }
    case LUA_TVECTOR:
    {
        const float* v = lua_tovector(src, idx);
        if (v)
            lua_pushvector(dst, v[0], v[1], v[2]);
        else
            lua_pushnil(dst);
        break;
    }
    case LUA_TLIGHTUSERDATA:
        lua_pushlightuserdata(dst, lua_touserdata(src, idx));
        break;
    default:
        lua_pushnil(dst);
        break;
    }
}

int L_Proxy_Execute(lua_State* L)
{
    ProxyData* pd = GetProxy(L, lua_upvalueindex(1));
    if (!pd || !IsUsableLuaState(pd->state))
    {
        luaL_error(L, ("Execute: invalid or nil state"));
        return 0;
    }

    size_t sourceLen = 0;
    const char* source = luaL_checklstring(L, 1, &sourceLen);
    lua_State* target = pd->state;
    const int nargs = lua_gettop(L) - 1;
    const int callerTop = lua_gettop(L);

    lua_State* thread = lua_newthread(target);
    if (!thread)
    {
        luaL_error(L, ("Execute: failed to create thread"));
        return 0;
    }

    // lua_ref expects a stack index; LUA_REGISTRYINDEX tripped api_check and
    // stored the registry table in the slot. Pop the thread after ref'ing it
    // so the target state's stack stays balanced on every Execute().
    int threadRef = lua_ref(target, -1);
    lua_pop(target, 1);

    if (luau_load(thread, ("=LuaStateProxy"), source, sourceLen, 0) != LUA_OK)
    {
        // Copy before unref: dropping the last reference can let GC collect
        // the thread and its error string while the pointer is still used.
        const char* err = lua_tostring(thread, -1);
        std::string message = err ? std::string("Execute: load error: ") + err : std::string("Execute: load error: unknown");
        lua_unref(target, threadRef);
        luaL_error(L, "%s", message.c_str());
        return 0;
    }

    if (L->global == thread->global)
    {
        for (int i = 2; i <= callerTop; i++)
        {
            lua_pushvalue(L, i);
            lua_xmove(L, thread, 1);
        }
    }
    else
    {
        for (int i = 2; i <= callerTop; i++)
            PushPortableValue(L, i, thread);
    }

    int result = lua_pcall(thread, nargs, 0, 0);

    if (result != LUA_OK)
    {
        const char* err = lua_tostring(thread, -1);
        std::string message = err ? err : "";
        lua_unref(target, threadRef);
        OutputDebugStringA(("[LuaStateProxy] Execute error: "));
        if (!message.empty())
            OutputDebugStringA(message.c_str());
        OutputDebugStringA(("\n"));
    }
    else
    {
        lua_unref(target, threadRef);
    }

    return 0;
}

int L_Proxy_GetActors(lua_State* L)
{
    ProxyData* pd = GetProxy(L, lua_upvalueindex(1));
    lua_newtable(L);
    if (!pd || !IsUsableLuaState(pd->state))
        return 1;

    lua_State* target = pd->state;
    if (!target->global->allgcopages)
        return 1;

    std::vector<lua_State*> actorThreads;
    for (lua_Page* page = target->global->allgcopages; page; page = luaM_getnextpage(page))
    {
        char* start;
        char* end;
        int busy;
        int block;
        luaM_getpagewalkinfo(page, &start, &end, &busy, &block);

        for (char* pos = start; pos != end; pos += block)
        {
            GCObject* gco = reinterpret_cast<GCObject*>(pos);
            if (isdead(target->global, gco))
                continue;
            if (gco->gch.tt != LUA_TTHREAD)
                continue;

            lua_State* thread = reinterpret_cast<lua_State*>(pos);
            if (!thread->userdata || thread->global != target->global)
                continue;
            if (thread == target->global->mainthread)
                continue;
            if (thread == Shared::ExploitThread)
                continue;

            actorThreads.push_back(thread);
        }
    }

    int count = 0;
    for (lua_State* thread : actorThreads)
    {
        if (!IsUsableLuaState(thread))
            continue;
        PushProxy(L, thread, true);
        lua_rawseti(L, -2, ++count);
    }

    return 1;
}
} // namespace LuaStateProxy

namespace LuaStateProxy
{
int L_ProxyNew(lua_State* L)
{
    if (!L || !L->userdata)
    {
        lua_pushnil(L);
        return 1;
    }

    PushProxy(L, L, false);
    return 1;
}

int L_GetLuaState(lua_State* L)
{
    if (lua_gettop(L) == 0 || lua_isnil(L, 1))
    {
        PushProxy(L, L, false);
        return 1;
    }

    if (lua_isuserdata(L, 1))
    {
        void* ud = lua_touserdata(L, 1);
        const uintptr_t actorPtr =
            (ud && lua_objlen(L, 1) >= sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(ud) : 0;
        const uintptr_t scriptContext = actorPtr ? task_scheduler::GetScriptContext(Shared::LastDataModel) : 0;
        lua_State* found = nullptr;
        if (scriptContext && actorPtr)
        {
            __try
            {
                found = task_scheduler::GetLuaState(scriptContext, 0, actorPtr);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                found = nullptr;
            }
        }
        bool usable = false;
        if (found)
        {
            usable = IsUsableLuaState(found) && found->global != L->global;
        }
        if (usable)
        {
            PushProxy(L, found, true);
            return 1;
        }
    }

    lua_pushnil(L);
    return 1;
}

int L_GetGameState(lua_State* L)
{
    if (!IsUsableLuaState(Shared::ExploitThread))
    {
        lua_pushnil(L);
        return 1;
    }

    lua_State* robloxState = Shared::ExploitThread->global->mainthread;
    if (!IsUsableLuaState(robloxState))
    {
        lua_pushnil(L);
        return 1;
    }

    PushProxy(L, robloxState, false);
    return 1;
}

int L_GetActorStates(lua_State* L)
{
    lua_newtable(L);

    if (!L->global->allgcopages)
        return 1;

    std::vector<lua_State*> actorThreads;
    for (lua_Page* page = L->global->allgcopages; page; page = luaM_getnextpage(page))
    {
        char* start;
        char* end;
        int busy;
        int block;
        luaM_getpagewalkinfo(page, &start, &end, &busy, &block);

        for (char* pos = start; pos != end; pos += block)
        {
            GCObject* gco = reinterpret_cast<GCObject*>(pos);
            if (isdead(L->global, gco))
                continue;
            if (gco->gch.tt != LUA_TTHREAD)
                continue;

            lua_State* thread = reinterpret_cast<lua_State*>(pos);
            if (!thread->userdata || thread->global != L->global)
                continue;
            if (thread == L->global->mainthread)
                continue;
            if (thread == Shared::ExploitThread)
                continue;

            actorThreads.push_back(thread);
        }
    }

    int count = 0;
    for (lua_State* thread : actorThreads)
    {
        if (!IsUsableLuaState(thread))
            continue;
        PushProxy(L, thread, true);
        lua_rawseti(L, -2, ++count);
    }

    return 1;
}
} // namespace LuaStateProxy

namespace LuaStateProxy
{
static int g_FuncNameInc = 0;

void register_lib(lua_State* L)
{
    g_FuncNameInc = 0;

    EnsureMeta(L);

    lua_newtable(L);
    lua_pushcfunction(L, L_ProxyNew, ("new"));
    lua_setfield(L, -2, ("new"));
    lua_setglobal(L, ("LuaStateProxy"));

    Environment->make_global(L, ("getluastate"), L_GetLuaState, g_FuncNameInc++);
    Environment->make_global(L, ("getgamestate"), L_GetGameState, g_FuncNameInc++);
    Environment->make_global(L, ("getactorstates"), L_GetActorStates, g_FuncNameInc++);
}
} // namespace LuaStateProxy
