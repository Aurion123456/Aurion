#include "client/env/libs/lua_state_proxy/lua_state_proxy.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/actor/actor.hpp"
#include "client/env/libs/reflection/reflection.hpp"
#include "core/execution/execution.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"
#include "core/scheduler/scheduler.hpp"

#include <Windows.h>

#include <lapi.h>
#include <lgc.h>
#include <lmem.h>
#include <lstate.h>
#include <lualib.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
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

namespace
{
std::mutex g_stateIdMutex;
std::unordered_map<global_State*, int> g_stateIds;

std::mutex g_liveGlobalMutex;
struct LiveGlobalRecord
{
    lua_State* mainthread = nullptr;
    bool isActor = false;
    uintptr_t actorPtr = 0;
};
constexpr size_t kMaxLiveGlobals = 4096;
std::unordered_map<global_State*, LiveGlobalRecord> g_liveGlobals;

bool IsReadableAddress(uintptr_t address)
{
    if (address < 0x10000 || address > 0x7FFFFFFFFFFF)
        return false;
    __try
    {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)))
            return false;
        if (info.State != MEM_COMMIT)
            return false;
        if (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))
            return false;
        const DWORD protect = info.Protect & 0xFF;
        if (protect == PAGE_NOACCESS || protect == PAGE_EXECUTE)
            return false;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool IsReadableRange(uintptr_t address, size_t size)
{
    if (size == 0 || address > UINTPTR_MAX - (size - 1))
        return false;
    return IsReadableAddress(address) && IsReadableAddress(address + size - 1);
}

bool ReadThreadState(lua_State* state, global_State*& outGlobal, lua_State*& outMain)
{
    outGlobal = nullptr;
    outMain = nullptr;
    if (!state || !IsReadableRange(reinterpret_cast<uintptr_t>(state), sizeof(lua_State)))
        return false;
    global_State* global = nullptr;
    __try
    {
        if (state->tt != LUA_TTHREAD)
            return false;
        global = state->global;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
    if (!global || !IsReadableRange(reinterpret_cast<uintptr_t>(global), sizeof(global_State)))
        return false;
    lua_State* mainThread = nullptr;
    __try
    {
        mainThread = global->mainthread;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
    if (!mainThread || !IsReadableRange(reinterpret_cast<uintptr_t>(mainThread), sizeof(lua_State)))
        return false;
    __try
    {
        if (mainThread->tt != LUA_TTHREAD || mainThread->global != global)
            return false;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
    outGlobal = global;
    outMain = mainThread;
    return true;
}

bool IsRegisteredLiveGlobal(global_State* global, lua_State* mainThread)
{
    if (!global || !mainThread)
        return false;
    std::lock_guard<std::mutex> lock(g_liveGlobalMutex);
    auto it = g_liveGlobals.find(global);
    return it != g_liveGlobals.end() && it->second.mainthread == mainThread;
}

void RegisterLiveGlobal(global_State* global, lua_State* mainThread, bool isActor, uintptr_t actorPtr)
{
    if (!global || !mainThread)
        return;
    std::lock_guard<std::mutex> lock(g_liveGlobalMutex);
    auto it = g_liveGlobals.find(global);
    if (it == g_liveGlobals.end())
    {
        if (g_liveGlobals.size() >= kMaxLiveGlobals)
            return;
        it = g_liveGlobals.emplace(global, LiveGlobalRecord{}).first;
    }
    it->second.mainthread = mainThread;
    it->second.isActor = it->second.isActor || isActor;
    if (actorPtr)
        it->second.actorPtr = actorPtr;
}

bool IsSharedOwnerGlobal(global_State* global)
{
    if (!global)
        return false;
    global_State* exploitGlobal = nullptr;
    lua_State* exploitMain = nullptr;
    if (Shared::ExploitThread && ReadThreadState(Shared::ExploitThread, exploitGlobal, exploitMain) &&
        exploitGlobal == global)
        return true;
    global_State* robloxGlobal = nullptr;
    lua_State* robloxMain = nullptr;
    if (Shared::RobloxState && ReadThreadState(Shared::RobloxState, robloxGlobal, robloxMain) &&
        robloxGlobal == global)
        return true;
    return false;
}

// Validates a proxy target before any call touches it as a lua_State. Checks
// the pointer range, the thread tag, the owner global's mainthread link, and
// either the live-global registry or an authoritative owner (shared exploit/
// Roblox state, current caller, or a registered actor state).
bool IsLiveThreadState(lua_State* state, bool isActor, uintptr_t actorPtr, bool allowCurrentCaller)
{
    global_State* global = nullptr;
    lua_State* mainThread = nullptr;
    if (!ReadThreadState(state, global, mainThread))
        return false;
    if (IsRegisteredLiveGlobal(global, mainThread))
        return true;
    if (IsSharedOwnerGlobal(global))
    {
        RegisterLiveGlobal(global, mainThread, isActor, actorPtr);
        return true;
    }
    if (allowCurrentCaller)
    {
        RegisterLiveGlobal(global, mainThread, isActor, actorPtr);
        return true;
    }
    if (isActor)
    {
        uintptr_t mappedActor = 0;
        if (Actor::GetActorPtrByState(state, mappedActor) && mappedActor &&
            (actorPtr == 0 || mappedActor == actorPtr) && IsReadableAddress(mappedActor))
        {
            RegisterLiveGlobal(global, mainThread, true, mappedActor);
            return true;
        }
    }
    return false;
}

struct ProxyValue
{
    enum class Type
    {
        Nil,
        Boolean,
        Number,
        String,
        Vector,
        Table,
        Instance,
    };

    Type type = Type::Nil;
    bool boolValue = false;
    double numberValue = 0.0;
    float vectorValue[3] = {0.f, 0.f, 0.f};
    std::string stringValue;
    std::vector<std::pair<ProxyValue, ProxyValue>> tableValue;
    void* instanceValue = nullptr;
};

bool CaptureValue(lua_State* L, int idx, ProxyValue& out, int depth, int& budget)
{
    out = ProxyValue{};
    if (depth > 32 || --budget < 0)
        return false;
    idx = lua_absindex(L, idx);
    const int type = lua_type(L, idx);
    switch (type)
    {
    case LUA_TNIL:
        out.type = ProxyValue::Type::Nil;
        return true;
    case LUA_TBOOLEAN:
        out.type = ProxyValue::Type::Boolean;
        out.boolValue = lua_toboolean(L, idx) != 0;
        return true;
    case LUA_TNUMBER:
        out.type = ProxyValue::Type::Number;
        out.numberValue = lua_tonumber(L, idx);
        return true;
    case LUA_TSTRING:
    {
        size_t len = 0;
        const char* data = lua_tolstring(L, idx, &len);
        out.type = ProxyValue::Type::String;
        out.stringValue.assign(data ? data : "", len);
        return true;
    }
    case LUA_TVECTOR:
    {
        const float* v = lua_tovector(L, idx);
        out.type = ProxyValue::Type::Vector;
        if (v)
        {
            out.vectorValue[0] = v[0];
            out.vectorValue[1] = v[1];
            out.vectorValue[2] = v[2];
        }
        return true;
    }
    case LUA_TTABLE:
    {
        out.type = ProxyValue::Type::Table;
        lua_checkstack(L, 4);
        lua_pushnil(L);
        while (lua_next(L, idx) != 0)
        {
            ProxyValue key;
            ProxyValue value;
            const bool keyOk = CaptureValue(L, -2, key, depth + 1, budget);
            const bool valueOk = CaptureValue(L, -1, value, depth + 1, budget);
            if (keyOk && key.type != ProxyValue::Type::Nil)
                out.tableValue.emplace_back(std::move(key), valueOk ? std::move(value) : ProxyValue{});
            lua_pop(L, 1);
            if (budget <= 0)
                break;
        }
        return true;
    }
    case LUA_TUSERDATA:
    {
        const char* tn = luaL_typename(L, idx);
        if (tn && std::strcmp(tn, "Instance") == 0 && lua_objlen(L, idx) >= sizeof(uintptr_t))
        {
            void* ud = lua_touserdata(L, idx);
            if (ud)
            {
                out.type = ProxyValue::Type::Instance;
                out.instanceValue = ud;
                return true;
            }
        }
        out.type = ProxyValue::Type::Nil;
        return true;
    }
    default:
        out.type = ProxyValue::Type::Nil;
        return true;
    }
}

void PushValue(lua_State* L, const ProxyValue& value, int depth = 0)
{
    if (depth > 32)
    {
        lua_pushnil(L);
        return;
    }
    switch (value.type)
    {
    case ProxyValue::Type::Nil:
        lua_pushnil(L);
        break;
    case ProxyValue::Type::Boolean:
        lua_pushboolean(L, value.boolValue ? 1 : 0);
        break;
    case ProxyValue::Type::Number:
        lua_pushnumber(L, value.numberValue);
        break;
    case ProxyValue::Type::String:
        lua_pushlstring(L, value.stringValue.data(), value.stringValue.size());
        break;
    case ProxyValue::Type::Vector:
        lua_pushvector(L, value.vectorValue[0], value.vectorValue[1], value.vectorValue[2]);
        break;
    case ProxyValue::Type::Instance:
        if (value.instanceValue)
            Roblox::Void2(L, value.instanceValue);
        else
            lua_pushnil(L);
        break;
    case ProxyValue::Type::Table:
    {
        lua_checkstack(L, 4);
        lua_createtable(L, 0, static_cast<int>(value.tableValue.size()));
        for (const auto& entry : value.tableValue)
        {
            PushValue(L, entry.first, depth + 1);
            PushValue(L, entry.second, depth + 1);
            lua_rawset(L, -3);
        }
        break;
    }
    }
}

int StateIdFor(lua_State* target)
{
    global_State* global = nullptr;
    lua_State* mainThread = nullptr;
    if (!ReadThreadState(target, global, mainThread) || !global)
        return g_NextId.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_stateIdMutex);
    auto it = g_stateIds.find(global);
    if (it != g_stateIds.end())
        return it->second;
    const int id = g_NextId.fetch_add(1, std::memory_order_relaxed);
    g_stateIds.emplace(global, id);
    return id;
}

struct ProxyEventTarget
{
    global_State* global = nullptr;
    lua_State* vmMain = nullptr;
    int signalRef = LUA_NOREF;
    int fireRef = LUA_NOREF;
};

std::mutex g_eventMutex;
std::vector<ProxyEventTarget> g_eventTargets;

void FireEventTarget(lua_State* vm, int signalRef, int fireRef, const std::vector<ProxyValue>& args)
{
    if (!vm || signalRef == LUA_NOREF || fireRef == LUA_NOREF)
        return;
    if (!IsLiveThreadState(vm, false, 0, false))
        return;
    const int top = lua_gettop(vm);
    lua_checkstack(vm, static_cast<int>(args.size()) + 8);
    lua_getref(vm, fireRef);
    if (!lua_isfunction(vm, -1))
    {
        lua_settop(vm, top);
        return;
    }
    lua_getref(vm, signalRef);
    if (!lua_istable(vm, -1))
    {
        lua_settop(vm, top);
        return;
    }
    for (const ProxyValue& value : args)
        PushValue(vm, value);
    if (lua_pcall(vm, static_cast<int>(args.size()) + 1, 0, 0) != LUA_OK)
        lua_pop(vm, 1);
    lua_settop(vm, top);
}

void FireEventTargetSafe(lua_State* vm, int signalRef, int fireRef, const std::vector<ProxyValue>* args)
{
    __try
    {
        FireEventTarget(vm, signalRef, fireRef, *args);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

int ProxyEvent_Fire(lua_State* L)
{
    const int top = lua_gettop(L);
    int start = 1;
    if (top >= 1 && lua_rawequal(L, 1, lua_upvalueindex(1)))
        start = 2;

    auto args = std::make_shared<std::vector<ProxyValue>>();
    if (top >= start)
        args->reserve(static_cast<size_t>(top - start + 1));
    int budget = 100000;
    for (int i = start; i <= top; ++i)
    {
        ProxyValue value;
        CaptureValue(L, i, value, 0, budget);
        args->push_back(std::move(value));
    }

    std::vector<ProxyEventTarget> targets;
    {
        std::lock_guard<std::mutex> lock(g_eventMutex);
        targets = g_eventTargets;
    }

    for (const ProxyEventTarget& target : targets)
    {
        if (!target.vmMain || target.signalRef == LUA_NOREF || target.fireRef == LUA_NOREF)
            continue;
        if (target.global == L->global)
        {
            FireEventTarget(target.vmMain, target.signalRef, target.fireRef, *args);
        }
        else
        {
            std::lock_guard<std::mutex> qlock(Shared::YieldQueueMutex);
            Shared::YieldQueue.emplace(
                [target, args]() { FireEventTargetSafe(target.vmMain, target.signalRef, target.fireRef, args.get()); });
        }
    }
    return 0;
}
} // namespace

static ProxyData* GetProxy(lua_State* L, int idx)
{
    if (!lua_isuserdata(L, idx))
        return nullptr;
    void* ud = lua_touserdata(L, idx);
    if (!ud)
        return nullptr;

    if (!lua_getmetatable(L, idx))
        return nullptr;
    luaL_getmetatable(L, kProxyMeta);
    bool ok = lua_rawequal(L, -1, -2) != 0;
    lua_pop(L, 2);
    return ok ? static_cast<ProxyData*>(ud) : nullptr;
}

static void EnsureMeta(lua_State* L)
{
    luaL_getmetatable(L, kProxyMeta);
    if (!lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    lua_pop(L, 1);

    luaL_newmetatable(L, kProxyMeta);

    lua_pushcfunction(L, L_Proxy_Index, ("__index"));
    lua_setfield(L, -2, ("__index"));

    lua_pushstring(L, ("LuaStateProxy"));
    lua_setfield(L, -2, ("__type"));
    lua_pushstring(L, ("The metatable is locked"));
    lua_setfield(L, -2, ("__metatable"));

    lua_pop(L, 1);
}

static void PushProxy(lua_State* L, lua_State* target, bool isActor, uintptr_t actorPtr = 0)
{
    if (!L)
        return;
    EnsureMeta(L);
    if (!IsLiveThreadState(target, isActor, actorPtr, target == L))
    {
        lua_pushnil(L);
        return;
    }

    ProxyData* pd = static_cast<ProxyData*>(lua_newuserdata(L, sizeof(ProxyData)));
    pd->state = target;
    pd->id = StateIdFor(target);
    pd->isActorState = isActor;
    pd->actorPtr = actorPtr;

    luaL_getmetatable(L, kProxyMeta);
    lua_setmetatable(L, -2);
}

void PushProxyForState(lua_State* L, lua_State* target, bool isActor, uintptr_t actorPtr)
{
    PushProxy(L, target, isActor, actorPtr);
}

// Get or create a Signal Event for a proxy. Pushes Event on stack.
static void GetProxyEvent(lua_State* L, int proxyIdx)
{
    void* ud = lua_touserdata(L, proxyIdx);

    lua_getfield(L, LUA_REGISTRYINDEX, ("LuaStateProxy_Events"));
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, ("LuaStateProxy_Events"));
    }
    const int eventsIdx = lua_gettop(L);

    lua_pushlightuserdata(L, ud);
    lua_rawget(L, eventsIdx);
    if (!lua_isnil(L, -1))
    {
        lua_remove(L, eventsIdx);
        return;
    }
    lua_pop(L, 1); // pop nil

    lua_getglobal(L, ("Signal"));
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_pop(L, 1);
        lua_pushnil(L);
        return;
    }
    lua_getfield(L, -1, ("new"));
    lua_remove(L, -2); // remove Signal table, leave new function
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 2); // new function + events table
        lua_pushnil(L);
        return;
    }
    if (lua_pcall(L, 0, 1, 0) != LUA_OK || !lua_istable(L, -1))
    {
        lua_pop(L, 1); // failed result / non-table
        lua_pop(L, 1); // events table
        lua_pushnil(L);
        return;
    }
    const int signalIdx = lua_gettop(L);

    // Store in the proxy-event cache before taking refs so failures cannot leak.
    lua_pushlightuserdata(L, ud);
    lua_pushvalue(L, signalIdx);
    lua_rawset(L, eventsIdx);

    int fireRef = LUA_NOREF;
    lua_getglobal(L, ("Signal"));
    if (lua_istable(L, -1))
    {
        lua_getfield(L, -1, ("Fire"));
        if (lua_isfunction(L, -1))
            fireRef = lua_ref(L, -1);
    }
    lua_pop(L, 2); // Fire/nil and Signal table

    const int signalRef = lua_ref(L, signalIdx);
    // Replace Signal.Fire on this proxy event with the cross-state broadcast.
    lua_pushvalue(L, signalIdx);
    lua_pushcclosure(L, ProxyEvent_Fire, "LuaStateProxy.Event.Fire", 1);
    lua_setfield(L, signalIdx, ("Fire"));

    global_State* currentGlobal = nullptr;
    lua_State* currentMain = nullptr;
    if (ReadThreadState(L, currentGlobal, currentMain))
    {
        RegisterLiveGlobal(currentGlobal, currentMain, false, 0);
        lua_State* vmMain = currentMain ? currentMain : L;
        std::lock_guard<std::mutex> lock(g_eventMutex);
        g_eventTargets.push_back(ProxyEventTarget{currentGlobal, vmMain, signalRef, fireRef});
    }

    lua_remove(L, eventsIdx);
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

    const char* key = luaL_checkstring(L, 2);

    if (strcmp(key, ("Id")) == 0)
    {
        lua_pushinteger(L, pd->id);
        return 1;
    }

    if (strcmp(key, ("IsActorState")) == 0)
    {
        lua_pushboolean(L, pd->isActorState ? 1 : 0);
        return 1;
    }

    if (strcmp(key, ("Execute")) == 0)
    {
        lua_pushvalue(L, 1);
        lua_pushcclosure(L, L_Proxy_Execute, nullptr, 1);
        return 1;
    }

    if (strcmp(key, ("GetActors")) == 0)
    {
        lua_pushvalue(L, 1);
        lua_pushcclosure(L, L_Proxy_GetActors, nullptr, 1);
        return 1;
    }

    if (strcmp(key, ("Event")) == 0)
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
static bool IsReadableThreadState(lua_State* state)
{
    global_State* global = nullptr;
    lua_State* mainThread = nullptr;
    return ReadThreadState(state, global, mainThread);
}

int L_Proxy_Execute(lua_State* L)
{
    ProxyData* pd = GetProxy(L, lua_upvalueindex(1));
    if (!pd || !pd->state ||
        !IsLiveThreadState(pd->state, pd->isActorState, pd->actorPtr, false) ||
        !IsReadableThreadState(pd->state))
    {
        luaL_error(L, ("Execute: invalid or nil state"));
        return 0;
    }

    lua_State* target = pd->state;
    global_State* targetGlobal = nullptr;
    lua_State* gameMain = nullptr;
    if (!ReadThreadState(target, targetGlobal, gameMain) || !gameMain)
    {
        luaL_error(L, ("Execute: invalid or nil state"));
        return 0;
    }
    global_State* robloxGlobal = nullptr;
    lua_State* robloxMain = nullptr;
    const bool isRobloxState =
        Shared::RobloxState && ReadThreadState(Shared::RobloxState, robloxGlobal, robloxMain) &&
        (target == Shared::RobloxState || targetGlobal == robloxGlobal);
    const bool isGameMainState = (target == gameMain) || isRobloxState;
    if (!pd->isActorState && isGameMainState)
    {
        luaL_error(L, ("Execute: game state is read-only"));
        return 0;
    }

    int sourceIdx = 1;
    if (GetProxy(L, 1))
        sourceIdx = 2;
    const char* source = luaL_checkstring(L, sourceIdx);
    const int argsStart = sourceIdx + 1;
    const int top = lua_gettop(L);
    const int nargs = top >= argsStart ? top - argsStart + 1 : 0;
    std::vector<ProxyValue> args;
    args.reserve(static_cast<size_t>(nargs > 0 ? nargs : 0));
    int budget = 100000;
    for (int i = argsStart; i <= top; ++i)
    {
        ProxyValue value;
        CaptureValue(L, i, value, 0, budget);
        args.push_back(std::move(value));
    }

    if (!IsLiveThreadState(target, pd->isActorState, pd->actorPtr, false))
    {
        luaL_error(L, ("Execute: invalid or nil state"));
        return 0;
    }
    lua_State* thread = lua_newthread(target);
    if (!thread)
    {
        luaL_error(L, ("Execute: failed to create thread"));
        return 0;
    }
    const int threadRef = lua_ref(target, -1);
    lua_pop(target, 1);
    if (threadRef <= 0)
    {
        luaL_error(L, ("Execute: failed to retain thread"));
        return 0;
    }

    if (pd->isActorState)
        Actor::PushActorExecEnv(target, thread);
    // Sandbox before granting Identity 8 / full capabilities: the thread must
    // never execute with elevated identity against the raw game globals.
    luaL_sandboxthread(thread);
    task_scheduler::SetThreadCapabilities(thread, 8, MaxCapabilities);

    const std::string bytecode = Execution::CompileScript(std::string(source));
    if (bytecode.empty() || luau_load(thread, ("=LuaStateProxy"), bytecode.data(), bytecode.size(), 0) != LUA_OK)
    {
        const char* err = lua_tostring(thread, -1);
        lua_settop(thread, 0);
        lua_unref(target, threadRef);
        luaL_error(L, ("Execute: load error: %s"), err ? err : ("unknown"));
        return 0;
    }

    if (Closure* cl = clvalue(luaA_toobject(thread, -1)))
    {
        if (cl && cl->l.p)
            task_scheduler::SetProtoCapabilities(cl->l.p, &MaxCapabilities);
    }

    lua_checkstack(thread, static_cast<int>(args.size()) + 4);
    for (const ProxyValue& value : args)
        PushValue(thread, value);

    const int result = lua_pcall(thread, static_cast<int>(args.size()), 0, 0);
    if (result != LUA_OK)
    {
        const char* err = lua_tostring(thread, -1);
        OutputDebugStringA(("[LuaStateProxy] Execute error: "));
        if (err)
            OutputDebugStringA(err);
        OutputDebugStringA(("\n"));
    }
    lua_settop(thread, 0);
    lua_unref(target, threadRef);
    return 0;
}

int L_Proxy_GetActors(lua_State* L)
{
    lua_newtable(L);
    const int resultIdx = lua_gettop(L);

    ProxyData* pd = GetProxy(L, lua_upvalueindex(1));
    if (!pd || !pd->isActorState || !pd->state)
        return 1;
    if (!IsLiveThreadState(pd->state, true, pd->actorPtr, false))
        return 1;

    uintptr_t actorPtr = pd->actorPtr;
    if (!actorPtr || !IsReadableAddress(actorPtr))
        Actor::GetActorPtrByState(pd->state, actorPtr);
    if (!actorPtr || !IsReadableAddress(actorPtr))
        return 1;

    if (Actor::PushActorInstance(L, actorPtr))
        lua_rawseti(L, resultIdx, 1);
    else
        lua_pop(L, 1);

    return 1;
}
} // namespace LuaStateProxy

namespace LuaStateProxy
{
int L_ProxyNew(lua_State* L)
{
    if (!L || !IsLiveThreadState(L, false, 0, true))
    {
        if (L)
            lua_pushnil(L);
        return 1;
    }

    global_State* currentGlobal = nullptr;
    lua_State* currentMain = nullptr;
    global_State* exploitGlobal = nullptr;
    lua_State* exploitMain = nullptr;
    const bool readCurrent = ReadThreadState(L, currentGlobal, currentMain);
    const bool readExploit =
        Shared::ExploitThread && ReadThreadState(Shared::ExploitThread, exploitGlobal, exploitMain);

    uintptr_t actorPtr = 0;
    bool isActor = Actor::GetActorPtrByState(L, actorPtr);
    if (!isActor && readCurrent && readExploit && currentGlobal != exploitGlobal)
        isActor = true;
    PushProxy(L, L, isActor, isActor ? actorPtr : 0);
    return 1;
}

static lua_State* SafeGetActorLuaState(uintptr_t scriptContext, uintptr_t actorPtr)
{
    lua_State* found = nullptr;
    __try
    {
        found = task_scheduler::GetLuaState(scriptContext, 0, actorPtr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        found = nullptr;
    }
    return found;
}

static bool IsUsableActorState(lua_State* found, lua_State* L, uintptr_t actorPtr)
{
    if (!found || !L)
        return false;
    global_State* foundGlobal = nullptr;
    lua_State* foundMain = nullptr;
    global_State* callerGlobal = nullptr;
    lua_State* callerMain = nullptr;
    if (!ReadThreadState(found, foundGlobal, foundMain) || !ReadThreadState(L, callerGlobal, callerMain))
        return false;
    if (foundGlobal == callerGlobal)
        return false;
    if (!IsRegisteredLiveGlobal(foundGlobal, foundMain) && !IsSharedOwnerGlobal(foundGlobal))
        RegisterLiveGlobal(foundGlobal, foundMain, true, actorPtr);
    return true;
}

int L_GetLuaState(lua_State* L)
{
    if (lua_gettop(L) == 0 || lua_isnil(L, 1))
    {
        if (!IsLiveThreadState(L, false, 0, true))
        {
            lua_pushnil(L);
            return 1;
        }
        global_State* currentGlobal = nullptr;
        lua_State* currentMain = nullptr;
        global_State* exploitGlobal = nullptr;
        lua_State* exploitMain = nullptr;
        const bool readCurrent = ReadThreadState(L, currentGlobal, currentMain);
        const bool readExploit =
            Shared::ExploitThread && ReadThreadState(Shared::ExploitThread, exploitGlobal, exploitMain);
        uintptr_t actorPtr = 0;
        bool isActor = Actor::GetActorPtrByState(L, actorPtr);
        if (!isActor && readCurrent && readExploit && currentGlobal != exploitGlobal)
            isActor = true;
        PushProxy(L, L, isActor, isActor ? actorPtr : 0);
        return 1;
    }

    if (lua_isuserdata(L, 1))
    {
        const char* tn = luaL_typename(L, 1);
        if (!tn || std::strcmp(tn, "Instance") != 0 || lua_objlen(L, 1) < sizeof(uintptr_t))
        {
            luaL_error(L, ("getluastate: Actor expected"));
            return 0;
        }
        void* ud = lua_touserdata(L, 1);
        if (!ud)
        {
            luaL_error(L, ("getluastate: Actor expected"));
            return 0;
        }
        uintptr_t actorPtr = 0;
        std::memcpy(&actorPtr, ud, sizeof(actorPtr));
        std::string className;
        if (!actorPtr || !Reflection::get_object_class_name(L, 1, className) || className != "Actor")
        {
            luaL_error(L, ("getluastate: Actor expected"));
            return 0;
        }
        const uintptr_t scriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);
        lua_State* found = nullptr;
        if (scriptContext && actorPtr)
            found = SafeGetActorLuaState(scriptContext, actorPtr);
        const bool usable = IsUsableActorState(found, L, actorPtr);
        if (usable)
        {
            Actor::RegisterActorState(actorPtr, found);
            PushProxy(L, found, true, actorPtr);
            return 1;
        }
    }

    lua_pushnil(L);
    return 1;
}

int L_GetGameState(lua_State* L)
{
    if (!Shared::ExploitThread)
    {
        lua_pushnil(L);
        return 1;
    }

    global_State* exploitGlobal = nullptr;
    lua_State* robloxState = nullptr;
    if (!ReadThreadState(Shared::ExploitThread, exploitGlobal, robloxState) || !robloxState)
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
    const int tableIdx = lua_gettop(L);
    int count = 0;

    std::vector<std::pair<uintptr_t, lua_State*>> states;
    Actor::CollectActorStates(states);
    for (const auto& entry : states)
    {
        lua_State* state = entry.second;
        global_State* stateGlobal = nullptr;
        lua_State* stateMain = nullptr;
        global_State* callerGlobal = nullptr;
        lua_State* callerMain = nullptr;
        if (!state || state == L || !ReadThreadState(state, stateGlobal, stateMain) ||
            !ReadThreadState(L, callerGlobal, callerMain) || stateGlobal == callerGlobal)
            continue;
        if (!IsLiveThreadState(state, true, entry.first, false))
            continue;
        PushProxy(L, state, true, entry.first);
        lua_rawseti(L, tableIdx, ++count);
    }

    return 1;
}

void ResetLibraryState()
{
    std::unordered_set<int> refs;
    lua_State* resetState = nullptr;
    global_State* resetGlobal = nullptr;
    lua_State* resetMain = nullptr;
    if (ReadThreadState(Shared::ExploitThread, resetGlobal, resetMain))
        resetState = Shared::ExploitThread;
    else if (ReadThreadState(Shared::RobloxState, resetGlobal, resetMain))
        resetState = Shared::RobloxState;
    else
    {
        resetGlobal = nullptr;
        resetMain = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(g_eventMutex);
        for (const auto& target : g_eventTargets)
        {
            if (!resetGlobal || target.global != resetGlobal)
                continue;
            if (target.signalRef > LUA_REFNIL)
                refs.insert(target.signalRef);
            if (target.fireRef > LUA_REFNIL)
                refs.insert(target.fireRef);
        }
        g_eventTargets.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_stateIdMutex);
        g_stateIds.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_liveGlobalMutex);
        g_liveGlobals.clear();
    }
    if (resetState && IsReadableThreadState(resetState))
        for (int ref : refs)
            lua_unref(resetState, ref);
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
