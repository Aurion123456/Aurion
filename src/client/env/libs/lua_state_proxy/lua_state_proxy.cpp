#include "client/env/libs/lua_state_proxy/lua_state_proxy.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/actor/actor.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"
#include "core/scheduler/scheduler.hpp"

#include <lgc.h>
#include <lmem.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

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

static lua_State* CanonicalState(lua_State* state)
{
    if (state && state->global && state->global->mainthread)
        return state->global->mainthread;
    return state;
}

static std::mutex g_ProxyIdMutex;
static std::unordered_map<lua_State*, int> g_ProxyIdByState;

static int ProxyIdForState(lua_State* state)
{
    lua_State* key = CanonicalState(state);
    std::lock_guard<std::mutex> lock(g_ProxyIdMutex);
    auto it = g_ProxyIdByState.find(key);
    if (it != g_ProxyIdByState.end())
        return it->second;
    const int id = g_NextId.fetch_add(1, std::memory_order_relaxed);
    g_ProxyIdByState.emplace(key, id);
    return id;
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
    pd->id = ProxyIdForState(target);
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

// Portable deep copy used to hand Lua values between independent VMs.
struct PortableValue
{
    enum class Kind
    {
        Nil,
        Bool,
        Number,
        String,
        Vector,
        Buffer,
        LightUserdata,
        Table,
    };

    Kind kind = Kind::Nil;
    bool boolValue = false;
    double numberValue = 0.0;
    float vectorValue[3] = {0, 0, 0};
    std::string stringValue;
    std::vector<unsigned char> bufferValue;
    void* lightValue = nullptr;
    std::vector<std::pair<PortableValue, PortableValue>> tableValue;
};

static PortableValue CapturePortableValue(lua_State* L, int idx, int depth, std::unordered_set<const void*>& seen)
{
    PortableValue out;
    idx = lua_absindex(L, idx);
    switch (lua_type(L, idx))
    {
    case LUA_TNIL:
        out.kind = PortableValue::Kind::Nil;
        break;
    case LUA_TBOOLEAN:
        out.kind = PortableValue::Kind::Bool;
        out.boolValue = lua_toboolean(L, idx) != 0;
        break;
    case LUA_TNUMBER:
        out.kind = PortableValue::Kind::Number;
        out.numberValue = lua_tonumber(L, idx);
        break;
    case LUA_TSTRING:
    {
        out.kind = PortableValue::Kind::String;
        size_t len = 0;
        const char* str = lua_tolstring(L, idx, &len);
        out.stringValue.assign(str ? str : "", len);
        break;
    }
    case LUA_TVECTOR:
    {
        out.kind = PortableValue::Kind::Vector;
        const float* v = lua_tovector(L, idx);
        if (v)
        {
            out.vectorValue[0] = v[0];
            out.vectorValue[1] = v[1];
            out.vectorValue[2] = v[2];
        }
        break;
    }
    case LUA_TBUFFER:
    {
        out.kind = PortableValue::Kind::Buffer;
        size_t len = 0;
        const void* data = lua_tobuffer(L, idx, &len);
        if (data && len > 0 && len <= (16u << 20))
        {
            out.bufferValue.resize(len);
            std::memcpy(out.bufferValue.data(), data, len);
        }
        break;
    }
    case LUA_TLIGHTUSERDATA:
        out.kind = PortableValue::Kind::LightUserdata;
        out.lightValue = lua_touserdata(L, idx);
        break;
    case LUA_TTABLE:
    {
        if (depth >= 16)
            break;
        const void* ptr = lua_topointer(L, idx);
        if (!ptr || !seen.insert(ptr).second)
            break;
        out.kind = PortableValue::Kind::Table;
        lua_pushnil(L);
        int entries = 0;
        while (lua_next(L, idx) != 0 && entries < 4096)
        {
            PortableValue key = CapturePortableValue(L, -2, depth + 1, seen);
            PortableValue value = CapturePortableValue(L, -1, depth + 1, seen);
            out.tableValue.emplace_back(std::move(key), std::move(value));
            lua_pop(L, 1);
            ++entries;
        }
        // A bounded walk can leave the key on the stack when the entry cap trips.
        lua_settop(L, lua_gettop(L) - 1);
        seen.erase(ptr);
        break;
    }
    default:
        break;
    }
    return out;
}

static void PushPortableValue(lua_State* L, const PortableValue& value)
{
    switch (value.kind)
    {
    case PortableValue::Kind::Nil:
        lua_pushnil(L);
        break;
    case PortableValue::Kind::Bool:
        lua_pushboolean(L, value.boolValue ? 1 : 0);
        break;
    case PortableValue::Kind::Number:
        lua_pushnumber(L, value.numberValue);
        break;
    case PortableValue::Kind::String:
        lua_pushlstring(L, value.stringValue.data(), value.stringValue.size());
        break;
    case PortableValue::Kind::Vector:
        lua_pushvector(L, value.vectorValue[0], value.vectorValue[1], value.vectorValue[2]);
        break;
    case PortableValue::Kind::Buffer:
    {
        void* dst = lua_newbuffer(L, value.bufferValue.size());
        if (dst && !value.bufferValue.empty())
            std::memcpy(dst, value.bufferValue.data(), value.bufferValue.size());
        break;
    }
    case PortableValue::Kind::LightUserdata:
        lua_pushlightuserdata(L, value.lightValue);
        break;
    case PortableValue::Kind::Table:
        lua_createtable(L, 0, static_cast<int>(value.tableValue.size()));
        for (const auto& pair : value.tableValue)
        {
            PushPortableValue(L, pair.first);
            PushPortableValue(L, pair.second);
            lua_settable(L, -3);
        }
        break;
    }
}

static std::mutex g_EventMutex;
static std::atomic<uint64_t> g_NextEventConnection{1};
struct EventSubscriber
{
    uint64_t id = 0;
    lua_State* owner = nullptr;
    int callbackRef = LUA_NOREF;
    int connectionRef = LUA_NOREF;
    bool connected = true;
    bool once = false;
};
static std::vector<EventSubscriber> g_EventSubscribers;

static const char* kProxyEventKey = "LuaStateProxy_EventBus";

static void InvokeEventCallback(lua_State* target, int callbackRef, const std::vector<PortableValue>& args)
{
    if (!target || callbackRef == LUA_NOREF)
        return;
    const int top = lua_gettop(target);
    if (!lua_checkstack(target, static_cast<int>(args.size()) + 4))
        return;
    lua_getref(target, callbackRef);
    if (!lua_isfunction(target, -1))
    {
        lua_settop(target, top);
        return;
    }
    for (const auto& arg : args)
        PushPortableValue(target, arg);
    if (lua_pcall(target, static_cast<int>(args.size()), 0, 0) != LUA_OK)
        lua_pop(target, 1);
    lua_settop(target, top);
}

static int EventDisconnect(lua_State* L)
{
    const uint64_t id = static_cast<uint64_t>(lua_tointeger(L, lua_upvalueindex(1)));
    {
        std::lock_guard<std::mutex> lock(g_EventMutex);
        for (auto& sub : g_EventSubscribers)
        {
            if (sub.id == id)
            {
                sub.connected = false;
                break;
            }
        }
    }
    lua_pushvalue(L, lua_upvalueindex(2));
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, ("Connected"));
    lua_pop(L, 1);
    return 0;
}

static int EventConnectCommon(lua_State* L, bool once)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!lua_isfunction(L, 2))
    {
        luaL_argerror(L, 2, ("function expected"));
        return 0;
    }

    const uint64_t id = g_NextEventConnection.fetch_add(1, std::memory_order_relaxed);
    const int callbackRef = lua_ref(L, 2);

    lua_newtable(L);
    const int connIdx = lua_gettop(L);
    lua_pushboolean(L, 1);
    lua_setfield(L, connIdx, ("Connected"));
    lua_pushinteger(L, static_cast<lua_Integer>(id));
    lua_pushvalue(L, connIdx);
    lua_pushcclosure(L, EventDisconnect, "Disconnect", 2);
    lua_setfield(L, connIdx, ("Disconnect"));
    const int connectionRef = lua_ref(L, connIdx);

    {
        std::lock_guard<std::mutex> lock(g_EventMutex);
        g_EventSubscribers.push_back(
            EventSubscriber{id, CanonicalState(L), callbackRef, connectionRef, true, once});
    }

    lua_pushvalue(L, connIdx);
    return 1;
}

static int EventConnect(lua_State* L)
{
    return EventConnectCommon(L, false);
}

static int EventOnce(lua_State* L)
{
    return EventConnectCommon(L, true);
}

static int EventDisconnectAll(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    std::lock_guard<std::mutex> lock(g_EventMutex);
    for (auto& sub : g_EventSubscribers)
        sub.connected = false;
    return 0;
}

static int EventFire(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    const int top = lua_gettop(L);
    std::vector<PortableValue> args;
    args.reserve(static_cast<size_t>(top > 1 ? top - 1 : 0));
    std::unordered_set<const void*> seen;
    for (int i = 2; i <= top; ++i)
        args.push_back(CapturePortableValue(L, i, 0, seen));

    std::vector<EventSubscriber> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_EventMutex);
        snapshot = g_EventSubscribers;
        for (auto& live : g_EventSubscribers)
        {
            if (live.connected && live.once)
                live.connected = false;
        }
    }

    for (const auto& sub : snapshot)
    {
        if (!sub.connected)
            continue;
        if (!sub.owner)
            continue;
        // The callback belongs to the subscriber's state; same-VM calls run
        // inline, other VMs are resumed on the scheduler thread.
        if (sub.owner->global && L->global && sub.owner->global == L->global)
        {
            // Skip subscribers that were disconnected by an earlier callback.
            bool stillConnected = true;
            if (sub.once)
                stillConnected = true;
            else
            {
                std::lock_guard<std::mutex> lock(g_EventMutex);
                for (const auto& live : g_EventSubscribers)
                {
                    if (live.id == sub.id)
                    {
                        stillConnected = live.connected;
                        break;
                    }
                }
            }
            if (!stillConnected)
                continue;
            InvokeEventCallback(L, sub.callbackRef, args);
        }
        else
        {
            std::shared_ptr<std::vector<PortableValue>> sharedArgs =
                std::make_shared<std::vector<PortableValue>>(args);
            lua_State* owner = sub.owner;
            const int callbackRef = sub.callbackRef;
            const uint64_t subId = sub.id;
            std::lock_guard<std::mutex> qlock(Shared::YieldQueueMutex);
            Shared::YieldQueue.emplace(
                [owner, callbackRef, sharedArgs, subId]()
                {
                    {
                        std::lock_guard<std::mutex> lock(g_EventMutex);
                        bool connected = false;
                        for (const auto& live : g_EventSubscribers)
                        {
                            if (live.id == subId)
                            {
                                connected = live.connected;
                                break;
                            }
                        }
                        if (!connected)
                            return;
                    }
                    InvokeEventCallback(owner, callbackRef, *sharedArgs);
                });
        }
    }
    return 0;
}

// LuaStateProxy.Event is a per-VM table backed by one cross-VM subscriber
// bus so a Fire from any proxy reaches listeners in every VM.
static void GetProxyEvent(lua_State* L, int proxyIdx)
{
    (void)proxyIdx;
    if (!lua_checkstack(L, 8))
    {
        lua_pushnil(L);
        return;
    }

    lua_pushstring(L, kProxyEventKey);
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_istable(L, -1))
        return;
    lua_pop(L, 1);

    lua_newtable(L);
    lua_pushcfunction(L, EventConnect, ("Connect"));
    lua_setfield(L, -2, ("Connect"));
    lua_pushcfunction(L, EventOnce, ("Once"));
    lua_setfield(L, -2, ("Once"));
    lua_pushcfunction(L, EventFire, ("Fire"));
    lua_setfield(L, -2, ("Fire"));
    lua_pushcfunction(L, EventDisconnectAll, ("DisconnectAll"));
    lua_setfield(L, -2, ("DisconnectAll"));
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kProxyEventKey);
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
        std::unordered_set<const void*> seen;
        for (int i = 2; i <= callerTop; i++)
        {
            PortableValue value = CapturePortableValue(L, i, 0, seen);
            PushPortableValue(thread, value);
        }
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

    int count = 0;
    for (lua_State* thread : Actor::GetActiveActorStates())
    {
        if (!IsUsableLuaState(thread) || thread == Shared::ExploitThread)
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

    int count = 0;
    for (lua_State* thread : Actor::GetActiveActorStates())
    {
        if (!IsUsableLuaState(thread) || thread == Shared::ExploitThread)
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
