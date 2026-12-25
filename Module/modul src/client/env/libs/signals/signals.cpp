#include "client/env/libs/signals/signals.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/closures/closures.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"
#include "utils/utils.hpp"

#include <lapi.h>
#include <ldo.h>
#include <lgc.h>
#include <lobject.h>
#include <ltable.h>

#include <atomic>
#include <cfloat>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <emmintrin.h>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_set>

namespace
{

// STEALTH: All diagnostic telemetry disabled to avoid detection
// Anti-cheat fingerprints executors by looking for diagnostic file writes
// and atomic counter patterns. These features are disabled at compile time.
struct RegionCacheEntry
{
    uintptr_t start = 0;
    uintptr_t end = 0;
    bool valid = false;
};

static bool IsReadableRangeCached(uintptr_t start, size_t size)
{
    if (start < 0x10000 || start >= 0x00007FFFFFFFFFFFULL || start + size < start)
        return false;

    static thread_local RegionCacheEntry cache[256]{};
    static thread_local uint64_t cacheTick = 0;
    static thread_local uint32_t checkCounter = 0;

    if ((++checkCounter & 1023u) == 0)
    {
        const uint64_t now = GetTickCount64();
        if (now - cacheTick > 1000)
        {
            memset(cache, 0, sizeof(cache));
            cacheTick = now;
        }
    }

    const uintptr_t reqEnd = start + size;
    RegionCacheEntry& entry = cache[(start >> 16) & 255u];
    if (start >= entry.start && reqEnd <= entry.end)
        return entry.valid;

    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(start), &info, sizeof(info)) != sizeof(info))
        return false;
    const uintptr_t regStart = reinterpret_cast<uintptr_t>(info.BaseAddress);
    const uintptr_t regEnd = regStart + info.RegionSize;
    const bool ok = info.State == MEM_COMMIT && !(info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && reqEnd <= regEnd;
    entry = {regStart, regEnd, ok};
    return ok;
}
} // namespace

template <typename T> __forceinline static bool IsPtrValid(T value)
{
    return IsReadableRangeCached(reinterpret_cast<uintptr_t>(reinterpret_cast<const void*>(value)), sizeof(T));
}

inline bool signal_safe_read(const void* address, void* output, size_t size)
{
    if (!address || !output || !size)
        return false;
    if (!IsReadableRangeCached(reinterpret_cast<uintptr_t>(address), size))
        return false;
    __try
    {
        memcpy(output, address, size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

inline bool signal_safe_write(void* address, const void* value, size_t size)
{
    MEMORY_BASIC_INFORMATION info{};
    if (!address || !value || !VirtualQuery(address, &info, sizeof(info)) || info.State != MEM_COMMIT ||
        (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    __try
    {
        memcpy(address, value, size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// Read-only registry lookup. Unlike lua_getref (lua_rawgeti) this never
// pushes on the target thread's stack, so resolving a handler owned by
// another VM is safe from any callback thread.
inline Closure* registry_closure(lua_State* thread, int ref)
{
    if (!thread || ref <= 0)
        return nullptr;
    LuaTable* reg = hvalue(registry(thread));
    if (!reg)
        return nullptr;
    const TValue* slot = luaH_getnum(reg, ref);
    if (!slot || !ttisfunction(slot))
        return nullptr;
    return clvalue(slot);
}

namespace ConnOffsets
{
namespace Connection = Offsets::signal_offsets::connection;
namespace SlotWrapper = Offsets::signal_offsets::slot_wrapper;

constexpr uintptr_t weak_object_ref_legacy = 0x48;
} // namespace ConnOffsets

static std::uintptr_t read_weak_object_field(std::uintptr_t slot_wrapper)
{
    if (!slot_wrapper || !IsPtrValid(slot_wrapper))
        return 0;

    for (const uintptr_t candidate :
         {ConnOffsets::SlotWrapper::weak_object_ref, ConnOffsets::SlotWrapper::weak_object_ref_fallback,
          ConnOffsets::weak_object_ref_legacy})
    {
        std::uintptr_t ptr = 0;
        if (signal_safe_read(reinterpret_cast<void*>(slot_wrapper + candidate), &ptr, sizeof(ptr)))
        {
            if (ptr && IsPtrValid(ptr))
                return ptr;
        }
    }

    return 0;
}

struct connection_struct
{
    std::uintptr_t connection;
    std::uintptr_t oldEnabled;
    bool IsValid;
    bool ForeignState;
};

struct CachedConnectionTable
{
    int ref;
    uint64_t generation;
};

struct ConnectionCacheKey
{
    global_State* global;
    std::uintptr_t node;
    bool operator==(const ConnectionCacheKey& o) const
    {
        return global == o.global && node == o.node;
    }
};

struct ConnectionCacheKeyHasher
{
    size_t operator()(const ConnectionCacheKey& k) const noexcept
    {
        return std::hash<const void*>{}(k.global) ^ (std::hash<std::uintptr_t>{}(k.node) * 0x9E3779B97F4A7C15ULL);
    }
};

namespace Signals
{
std::unordered_map<uintptr_t, std::vector<TrackedConnection>> TrackedConnectionsBySignal;
std::unordered_map<uintptr_t, TrackedConnection> TrackedConnectionsByConn;
std::mutex RenderStepMutex;
std::vector<RenderStepBinding> RenderStepBindings;
std::vector<RenderStepBinding2> RenderStepBindings2;
} // namespace Signals

inline std::unordered_map<ConnectionCacheKey, CachedConnectionTable, ConnectionCacheKeyHasher> g_connection_cache;
inline std::mutex g_connection_cache_mutex;
inline std::recursive_mutex g_signalsStateMutex;

// :Disconnect() disabled the connection but left it in the engine's slot list,
// so getconnections kept returning it. Remember the pointer (scoped to the
// current state generation) and skip it everywhere connections are listed.
struct DisabledSlotState
{
    std::uintptr_t weakObj;
    lua_State* thread;
    std::int32_t origFuncId;
    std::int32_t noopFuncId;
    uint64_t generation = 0;
};

inline std::unordered_map<std::uintptr_t, DisabledSlotState> g_disabled_slot_funcs;
inline uint64_t g_disconnected_generation = 0;
// Registry ref ids of disconnect-marker stub closures, per global state.
// Lets the marker check answer from the slot's function_id alone instead
// of a lua_getref on the owner thread per connection per call (the
// getconnections/Fire hot paths). Guarded by g_signalsStateMutex.
struct MarkerRefKey
{
    global_State* global = nullptr;
    int refId = 0;
    bool operator==(const MarkerRefKey& other) const
    {
        return global == other.global && refId == other.refId;
    }
};
struct MarkerRefKeyHash
{
    size_t operator()(const MarkerRefKey& key) const noexcept
    {
        const uintptr_t g = reinterpret_cast<uintptr_t>(key.global);
        const uintptr_t r = static_cast<uintptr_t>(static_cast<uint32_t>(key.refId));
        return static_cast<size_t>(g ^ (g >> 16) ^ (r * 0x9e3779b97f4a7c15ULL >> 32) ^ r);
    }
};
inline std::unordered_set<MarkerRefKey, MarkerRefKeyHash> g_marker_ref_ids;

static std::uintptr_t get_weak_object_via_chain(std::uintptr_t signalPtr)
{
    std::uintptr_t val0 = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(signalPtr + 0x68), &val0, sizeof(val0)))
        return 0;
    if (!val0 || !IsPtrValid(val0))
        return 0;

    std::uintptr_t val1 = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(val0 + 8), &val1, sizeof(val1)))
        return 0;
    if (!val1 || !IsPtrValid(val1))
        return 0;

    return read_weak_object_field(val1);
}

static std::uintptr_t get_weak_object_ptr(std::uintptr_t signalPtr)
{
    std::uintptr_t slot_wrapper = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(signalPtr + ConnOffsets::Connection::slot_wrapper), &slot_wrapper,
                          sizeof(slot_wrapper)))
        return 0;
    if (!slot_wrapper)
        return 0;

    std::uintptr_t slot_wrapper_self = 0;
    signal_safe_read(reinterpret_cast<void*>(signalPtr + ConnOffsets::Connection::slot_wrapper_self),
                     &slot_wrapper_self, sizeof(slot_wrapper_self));

    const bool is_self =
        slot_wrapper_self && IsPtrValid(slot_wrapper_self) && (slot_wrapper == (slot_wrapper_self + 0x18));

    if (!is_self)
        return get_weak_object_via_chain(signalPtr);

    if (const auto direct = read_weak_object_field(slot_wrapper))
        return direct;

    return get_weak_object_via_chain(signalPtr);
}

static lua_State* get_connection_thread(std::uintptr_t weak_obj)
{
    lua_State* thread = nullptr;
    if (!signal_safe_read(reinterpret_cast<void*>(weak_obj + ConnOffsets::SlotWrapper::thread), &thread,
                          sizeof(thread)))
        return nullptr;
    if (!thread || !IsPtrValid(reinterpret_cast<uintptr_t>(thread)))
        return nullptr;

    uint8_t tt = 0;
    if (!signal_safe_read(&thread->tt, &tt, sizeof(tt)) || tt != LUA_TTHREAD)
        return nullptr;

    return thread;
}

static int conn_marked_disconnected_stub(lua_State* L)
{
    // Only used as an identity marker in slots we disconnected; the distinct
    // body stops the linker from folding it with conn_noop.
    if (L)
        luaL_error(L, ("connection is disconnected"));
    return 0;
}

static bool lua_thread_looks_alive(lua_State* thread)
{
    if (!thread || !IsPtrValid(thread))
        return false;
    uint8_t tt = 0;
    if (!signal_safe_read(&thread->tt, &tt, sizeof(tt)) || tt != LUA_TTHREAD)
        return false;
    global_State* g = nullptr;
    if (!signal_safe_read(&thread->global, &g, sizeof(g)) || !g || !IsPtrValid(g))
        return false;
    return true;
}

static bool connection_has_disconnect_marker(std::uintptr_t connection)
{
    if (!connection || !IsPtrValid(connection))
        return false;
    const std::uintptr_t weakObj = get_weak_object_ptr(connection);
    if (!weakObj)
        return false;
    lua_State* thread = get_connection_thread(weakObj);
    if (!thread)
        return false;
    std::int32_t function_id = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(weakObj + ConnOffsets::SlotWrapper::function_id), &function_id,
                          sizeof(function_id)) ||
        function_id <= 0)
        return false;
    // Every marker closure is created by mark_connection_disconnected(),
    // which registers its ref id here; membership is authoritative and
    // avoids a lua_getref on the (possibly foreign) owner thread per check.
    std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
    return g_marker_ref_ids.find({thread->global, function_id}) != g_marker_ref_ids.end();
}

static void mark_connection_disconnected(std::uintptr_t connection)
{
    if (!connection || !IsPtrValid(connection))
        return;
    const std::uintptr_t weakObj = get_weak_object_ptr(connection);
    if (!weakObj)
        return;
    lua_State* thread = get_connection_thread(weakObj);
    if (!thread)
        return;
    // Already marked: repeated Disconnect() calls used to mint a new closure
    // and registry ref every time, leaking refs on the owner VM.
    if (connection_has_disconnect_marker(connection))
        return;
    // Replace the callback reference with a marker closure. A recycled node
    // gets a fresh function_id from the engine, so stale nodes cannot hide new
    // connections.
    lua_pushcfunction(thread, conn_marked_disconnected_stub, ("Connection.Disconnected"));
    const int marker_ref = lua_ref(thread, -1);
    lua_pop(thread, 1);
    if (marker_ref > 0)
    {
        signal_safe_write(reinterpret_cast<void*>(weakObj + ConnOffsets::SlotWrapper::function_id), &marker_ref,
                          sizeof(marker_ref));
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        g_marker_ref_ids.insert({thread->global, marker_ref});
    }
}

static void refresh_connection_generation()
{
    std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
    const uint64_t generation = Shared::StateGeneration.load();
    if (generation != g_disconnected_generation)
    {
        g_disconnected_generation = generation;
        // Release the noop refs owned by the current generation. Entries from
        // a rolled-over generation live in a registry that is already gone;
        // unref'ing through their stale lua_State could touch freed memory.
        for (const auto& kv : g_disabled_slot_funcs)
        {
            if (kv.second.generation == generation && kv.second.thread &&
                lua_thread_looks_alive(kv.second.thread) && kv.second.noopFuncId > 0)
                lua_unref(kv.second.thread, kv.second.noopFuncId);
        }
        g_disabled_slot_funcs.clear();
        // Marker stub refs belong to the previous generation's registries;
        // drop the bookkeeping without dereferencing the old global_State.
        g_marker_ref_ids.clear();
    }
}

static bool connection_is_disconnected(std::uintptr_t connection)
{
    refresh_connection_generation();
    return connection_has_disconnect_marker(connection);
}

static bool disabled_state_is_live(std::uintptr_t connection, const DisabledSlotState& state)
{
    if (!connection || !IsPtrValid(connection) || !state.weakObj || !IsPtrValid(state.weakObj))
        return false;
    if (get_weak_object_ptr(connection) != state.weakObj)
        return false;
    std::uintptr_t thread_ptr = 0;
    signal_safe_read(reinterpret_cast<void*>(state.weakObj + ConnOffsets::SlotWrapper::thread), &thread_ptr,
                     sizeof(thread_ptr));
    if (thread_ptr != reinterpret_cast<std::uintptr_t>(state.thread))
        return false;
    std::int32_t function_id = 0;
    signal_safe_read(reinterpret_cast<void*>(state.weakObj + ConnOffsets::SlotWrapper::function_id), &function_id,
                     sizeof(function_id));
    return function_id == state.noopFuncId;
}

static bool find_live_disabled_state(std::uintptr_t connection, DisabledSlotState* out)
{
    std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
    auto it = g_disabled_slot_funcs.find(connection);
    if (it == g_disabled_slot_funcs.end())
        return false;
    if (disabled_state_is_live(connection, it->second))
    {
        if (out)
            *out = it->second;
        return true;
    }
    const DisabledSlotState stale = it->second;
    g_disabled_slot_funcs.erase(it);
    if (stale.generation == Shared::StateGeneration.load() && stale.noopFuncId > 0 &&
        lua_thread_looks_alive(stale.thread))
        lua_unref(stale.thread, stale.noopFuncId);
    return false;
}

inline std::unordered_set<std::uintptr_t> g_slot_sweep_failed;

// Per-connection handler resolution cache for the Fire() hot path. Spam
// loops fire the same connections hundreds of times per second; resolving
// through the owner thread's registry on every call (plus a linear scan
// of the disabled-slot map) showed up as frame hitches. An entry is only
// used when the slot's current function_id, weak object and owner thread
// all still match, so disconnect/disable/replacement always re-resolve.
struct FireFnCacheEntry
{
    std::uintptr_t weakObj = 0;
    lua_State* thread = nullptr;
    Closure* fn = nullptr;
    std::int32_t funcId = 0;
    uint64_t generation = 0;
    bool fnIsC = false;
    void* fnCode = nullptr; // c.f for C closures, l.p for Lua closures
};
inline std::unordered_map<std::uintptr_t, FireFnCacheEntry> g_fire_fn_cache; // guarded by g_signalsStateMutex
static constexpr size_t kMaxFireFnCacheEntries = 4096;

// getconnections() proxy cache: scripts commonly call getconnections() on
// the same signal every loop iteration, and building a fresh userdata +
// proxy table (plus owner-thread registry probes to snapshot the handler)
// per connection per call is steady GC churn that feeds periodic pauses.
// A hit reuses the anchored proxy table; it is only served when the
// slot's weak object, owner thread and function_id all still match.
struct ProxyCacheEntry
{
    global_State* global = nullptr;
    std::uintptr_t weakObj = 0;
    lua_State* thread = nullptr;
    std::int32_t funcId = 0;
    uint64_t generation = 0;
    int tableRef = LUA_NOREF;
};
inline std::unordered_map<std::uintptr_t, ProxyCacheEntry> g_proxy_cache; // guarded by g_signalsStateMutex
static constexpr size_t kMaxProxyCacheEntries = 4096;

static Closure* get_connection_function(std::uintptr_t weak_obj)
{
    lua_State* thread = get_connection_thread(weak_obj);
    if (!thread)
        return nullptr;

    auto try_get_closure = [&](int ref) -> Closure*
    {
        // Registry read without touching the owner thread's stack: from a
        // callback on another VM this used to push/pop through a live state.
        return registry_closure(thread, ref);
    };

    std::int32_t function_id = 0;
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        // The common case (nothing disabled) skips walking the map at all.
        if (!g_disabled_slot_funcs.empty())
        {
            for (const auto& kv : g_disabled_slot_funcs)
            {
                if (kv.second.weakObj == weak_obj && kv.second.origFuncId > 0)
                {
                    if (disabled_state_is_live(kv.first, kv.second))
                    {
                        function_id = kv.second.origFuncId;
                        break;
                    }
                }
            }
        }
    }
    if (function_id <= 0)
    {
        signal_safe_read(reinterpret_cast<void*>(weak_obj + ConnOffsets::SlotWrapper::function_id), &function_id,
                         sizeof(function_id));
    }
    if (function_id > 0)
    {
        if (auto cl = try_get_closure(function_id))
            return cl;
    }

    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        if (g_slot_sweep_failed.count(weak_obj))
            return nullptr;

        // Adjacent registry IDs belong to unrelated objects. A missing handler
        // reference must remain missing rather than returning another callback.
        g_slot_sweep_failed.insert(weak_obj);
    }
    return nullptr;
}

static connection_struct* as_live_connection_struct(connection_struct* conn);

static connection_struct* get_con_from_table(lua_State* L, int idx)
{
    lua_rawgetfield(L, idx, ("Object"));
    if (!lua_islightuserdata(L, -1))
    {
        lua_pop(L, 1);
        return nullptr;
    }
    auto* con = as_live_connection_struct(reinterpret_cast<connection_struct*>(lua_tolightuserdata(L, -1)));
    lua_pop(L, 1);
    return con;
}

// _TFR/_TTR live on a plain Lua table, so a script can rawset arbitrary
// numbers there and turn lua_getref into an arbitrary registry-slot read.
// Only a value matching the live tracked binding for this connection is
// honoured; the authoritative ref always comes from TrackedConnectionsByConn.
static int resolve_tracked_ref(lua_State* L, int tableIdx, connection_struct* con, const char* field,
                               bool wantThreadRef)
{
    tableIdx = lua_absindex(L, tableIdx);
    int fieldRef = LUA_NOREF;
    lua_rawgetfield(L, tableIdx, field);
    if (lua_isnumber(L, -1))
    {
        const lua_Number value = lua_tonumber(L, -1);
        if (value >= 0 && value <= static_cast<lua_Number>(INT_MAX))
            fieldRef = static_cast<int>(value);
    }
    lua_pop(L, 1);

    int trackedRef = LUA_NOREF;
    if (con && con->connection)
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        auto found = Signals::TrackedConnectionsByConn.find(con->connection);
        if (found != Signals::TrackedConnectionsByConn.end() && found->second.Global == L->global)
            trackedRef = wantThreadRef ? found->second.ThreadRef : found->second.FunctionRef;
    }
    if (trackedRef <= 0)
        return LUA_NOREF;
    return fieldRef == trackedRef ? fieldRef : trackedRef;
}

static bool connection_once_state(uintptr_t connection, bool retire);

static bool con_enabled(connection_struct* con)
{
    if (!con || !con->connection || !con->IsValid)
        return false;
    if (connection_is_disconnected(con->connection))
        return false;
    if (connection_once_state(con->connection, false))
        return false;
    if (find_live_disabled_state(con->connection, nullptr))
        return false;
    std::uintptr_t val = 0;
    signal_safe_read(reinterpret_cast<void*>(con->connection + ConnOffsets::Connection::enabled), &val, sizeof(val));
    return val > 0;
}

static void set_enabled(connection_struct* con, uintptr_t value)
{
    if (!con || !con->connection)
        return;
    signal_safe_write(reinterpret_cast<void*>(con->connection + ConnOffsets::Connection::enabled), &value,
                      sizeof(value));
}

static int conn_noop(lua_State* L)
{
    return 0;
}

// Live connection_struct pointers. Scripts can copy the lightuserdata out of
// a proxy's Object field; once the owning userdata is collected the raw
// pointer would dangle. Membership is checked before every dereference and
// the __gc metamethod removes the entry when the userdata dies.
std::unordered_set<connection_struct*> g_live_connection_structs;

static int connection_ud_gc(lua_State* L)
{
    if (lua_type(L, 1) != LUA_TUSERDATA || lua_objlen(L, 1) < sizeof(connection_struct))
        return 0;
    auto* conn = static_cast<connection_struct*>(lua_touserdata(L, 1));
    if (conn)
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        g_live_connection_structs.erase(conn);
    }
    return 0;
}

static void attach_connection_ud_metatable(lua_State* L)
{
    if (luaL_newmetatable(L, "connection_struct_ud"))
    {
        lua_pushcfunction(L, connection_ud_gc, "connection_ud_gc");
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
}

static connection_struct* as_live_connection_struct(connection_struct* conn)
{
    if (!conn)
        return nullptr;
    std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
    return g_live_connection_structs.count(conn) ? conn : nullptr;
}

static bool connection_once_state(uintptr_t connection, bool retire = false)
{
    uintptr_t slot = 0;
    uint8_t once = 0, fired = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(connection + ConnOffsets::Connection::slot_wrapper), &slot,
                          sizeof(slot)) ||
        !slot ||
        !signal_safe_read(reinterpret_cast<void*>(slot + ClientOffsets::Signal::SignalSlot::isOnce), &once,
                          sizeof(once)) ||
        once != 1)
        return false;
    if (retire)
    {
        fired = 1;
        signal_safe_write(reinterpret_cast<void*>(slot + ClientOffsets::Signal::SignalSlot::onceFired), &fired,
                          sizeof(fired));
    }
    else
    {
        signal_safe_read(reinterpret_cast<void*>(slot + ClientOffsets::Signal::SignalSlot::onceFired), &fired,
                         sizeof(fired));
    }
    return fired == 1;
}

// True when this connection is a Once connection that has not fired yet.
// Once fires must dispatch immediately: pacing delays them past
// synchronous caller checks (and a delayed Once can age out of the queue
// entirely), while the retire-at-dispatch logic keeps exactly-once intact.
static bool ConnectionIsOncePending(uintptr_t connection)
{
    uintptr_t slot = 0;
    uint8_t once = 0, fired = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(connection + ConnOffsets::Connection::slot_wrapper), &slot,
                          sizeof(slot)) ||
        !slot ||
        !signal_safe_read(reinterpret_cast<void*>(slot + ClientOffsets::Signal::SignalSlot::isOnce), &once,
                          sizeof(once)) ||
        once != 1)
        return false;
    signal_safe_read(reinterpret_cast<void*>(slot + ClientOffsets::Signal::SignalSlot::onceFired), &fired,
                     sizeof(fired));
    return fired == 0;
}

static void spawn_signal_callback(lua_State* L, int callbackIndex, int argumentStart, int argumentCount)
{
    callbackIndex = lua_absindex(L, callbackIndex);
    argumentStart = lua_absindex(L, argumentStart);
    lua_getglobal(L, "task");
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    // Raw lookup: a script-set task global or __index on the task table would
    // otherwise fault or run inside the dispatch guard and longjmp past it.
    lua_rawgetfield(L, -1, "spawn");
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    if (!lua_checkstack(L, argumentCount + 2))
    {
        lua_pop(L, 1);
        return;
    }
    lua_pushvalue(L, callbackIndex);
    for (int i = 0; i < argumentCount; ++i)
        lua_pushvalue(L, argumentStart + i);
    // Roblox resumes its encoded bytecode and owns the callback's yields.
    // Protected: a lua_call error here would longjmp through dispatch
    // identity guards, skipping their destructors.
    if (lua_pcall(L, argumentCount + 1, 0, 0) != LUA_OK)
        lua_pop(L, 1);
}

static lua_State* get_wait_thread(std::uintptr_t signalPtr);

static void TryWriteIdentityPair(uintptr_t identityPtr, uint64_t identity, uint64_t caps)
{
    __try
    {
        *reinterpret_cast<uint64_t*>(identityPtr) = identity;
        *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = caps;
        *reinterpret_cast<uint64_t*>(identityPtr + Offsets::RobloxThread::IdentityStructCapabilityResolver) = 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static bool TryReadIdentityPair(uintptr_t identityPtr, uint64_t& identity, uint64_t& caps)
{
    __try
    {
        identity = *reinterpret_cast<const uint64_t*>(identityPtr);
        caps = *reinterpret_cast<const uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static uintptr_t ResolveCurrentTlsIdentityPtr()
{
    if (Shared::SavedTlsValid && Shared::SavedTlsIdentityPtr != 0)
        return Shared::SavedTlsIdentityPtr;
    __try
    {
        if (!Offsets::RobloxThread::IdentityPtr)
            return 0;
        const uintptr_t raw = *reinterpret_cast<const uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
        if (!raw)
            return 0;
        return Roblox::GetIdentityStruct(raw);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

static bool IsExecutorClosure(Closure* fn)
{
    return fn && !fn->isC && fn->l.p && fn->l.p->userdata == &::MaxCapabilities;
}

// Game signal handlers spawned via task.spawn / task.defer / lua_resume
// inherit L->userdata and read TLS identity. Even outside stepHook (where
// Shared::SavedTlsValid is false, e.g. GUI callbacks or after task.wait()),
// temporarily lower both L->userdata and TLS to the game's identity so the
// handler never runs under executor identity 8 / MaxCapabilities.
struct ScopedSignalDispatchIdentity
{
    lua_State* L = nullptr;
    RobloxExtraSpace* extra = nullptr;
    uint32_t oldExtraId = 0;
    uint64_t oldExtraCaps = 0;
    std::weak_ptr<uintptr_t> oldScript;
    std::weak_ptr<void> oldDefiningInst;
    std::weak_ptr<uintptr_t> oldActor;
    bool restoredExtra = false;
    bool restoredOwnerMeta = false;

    uintptr_t tlsPtr = 0;
    uint64_t oldTlsId = 0;
    uint64_t oldTlsCaps = 0;
    bool restoredTls = false;
    bool active = false;

    ScopedSignalDispatchIdentity(lua_State* state, lua_State* ownerThread, Closure* fn) : L(state)
    {
        if (IsExecutorClosure(fn))
            return;

        uint64_t targetId = 2;
        uint64_t targetCaps = 0;
        RobloxExtraSpace* validOwnerExtra = nullptr;
        if (ownerThread && lua_thread_looks_alive(ownerThread))
        {
            RobloxExtraSpace* ownerExtra = nullptr;
            if (signal_safe_read(&ownerThread->userdata, &ownerExtra, sizeof(ownerExtra)) && ownerExtra)
            {
                uint32_t ownerId = 0;
                uint64_t ownerCaps = 0;
                if (signal_safe_read(&ownerExtra->Identity, &ownerId, sizeof(ownerId)) &&
                    signal_safe_read(&ownerExtra->Capabilities, &ownerCaps, sizeof(ownerCaps)) &&
                    ownerCaps != ::MaxCapabilities && ownerId <= 8)
                {
                    validOwnerExtra = ownerExtra;
                    targetId = static_cast<uint64_t>(ownerId);
                    targetCaps = ownerCaps;
                }
            }
        }

        if (Shared::SavedTlsValid && Shared::SavedTlsIdentityPtr != 0)
        {
            targetId = Shared::SavedTlsIdentity;
            targetCaps = Shared::SavedTlsCaps;
        }
        else if (!validOwnerExtra)
        {
            int id2 = 2;
            targetId = 2;
            targetCaps = static_cast<uint64_t>(Roblox::GetCapabilities(&id2));
        }

        if (L && L->userdata)
        {
            extra = static_cast<RobloxExtraSpace*>(L->userdata);
            oldExtraId = extra->Identity;
            oldExtraCaps = extra->Capabilities;
            extra->Identity = static_cast<uint32_t>(targetId);
            extra->Capabilities = targetCaps;
            restoredExtra = true;

            if (validOwnerExtra)
            {
                oldScript = extra->Script;
                oldDefiningInst = extra->InstanceDefiningCapabilities;
                oldActor = extra->Actor;
                extra->Script = validOwnerExtra->Script;
                extra->InstanceDefiningCapabilities = validOwnerExtra->InstanceDefiningCapabilities;
                extra->Actor = validOwnerExtra->Actor;
                restoredOwnerMeta = true;
            }
        }

        tlsPtr = ResolveCurrentTlsIdentityPtr();
        if (tlsPtr && TryReadIdentityPair(tlsPtr, oldTlsId, oldTlsCaps))
        {
            TryWriteIdentityPair(tlsPtr, targetId, targetCaps);
            restoredTls = true;
        }

        ++Shared::SignalFireDepth;
        active = true;
    }

    ~ScopedSignalDispatchIdentity()
    {
        if (!active)
            return;
        --Shared::SignalFireDepth;
        if (restoredTls && tlsPtr)
            TryWriteIdentityPair(tlsPtr, oldTlsId, oldTlsCaps);
        if (restoredExtra && extra)
        {
            if (restoredOwnerMeta)
            {
                extra->Script = std::move(oldScript);
                extra->InstanceDefiningCapabilities = std::move(oldDefiningInst);
                extra->Actor = std::move(oldActor);
            }
            extra->Identity = oldExtraId;
            extra->Capabilities = oldExtraCaps;
        }
    }
};

static bool try_resume_waiting_connection(lua_State* L, connection_struct* con, bool deferred)
{
    if (!con || !con->connection)
        return false;
    lua_State* waiting = get_wait_thread(con->connection);
    if (!waiting || waiting == L || lua_status(waiting) != LUA_YIELD || waiting->global != L->global)
        return false;

    const int argc = lua_gettop(L) - 1; // arguments after the connection table
    refresh_connection_generation();
    set_enabled(con, 0);
    con->IsValid = false;

    if (deferred)
    {
        // Resolve task.defer before entering the dispatch guard: a hostile
        // task global or __index would otherwise error across the guard.
        lua_getglobal(L, ("task"));
        if (!lua_istable(L, -1))
        {
            lua_pop(L, 1);
            return true;
        }
        lua_rawgetfield(L, -1, ("defer"));
        lua_remove(L, -2);
        if (!lua_isfunction(L, -1))
        {
            lua_pop(L, 1);
            return true;
        }
        if (!lua_checkstack(L, argc + 2))
        {
            lua_pop(L, 1);
            return true;
        }
        ScopedSignalDispatchIdentity dispatchGuard(L, waiting, nullptr);
        // task.defer(thread, args...) resumes the parked Wait thread on the
        // next resumption cycle, after the caller yields.
        luaC_threadbarrier(L);
        setthvalue(L, L->top, waiting);
        incr_top(L);
        for (int i = 0; i < argc; ++i)
            lua_pushvalue(L, 2 + i);
        if (lua_pcall(L, argc + 1, 0, 0) != LUA_OK)
            lua_pop(L, 1);
        lua_pop(L, 1);
    }
    else
    {
        if (!lua_checkstack(L, argc + 4))
            return true;
        ScopedSignalDispatchIdentity dispatchGuard(L, waiting, nullptr);
        // Fire resumes the waiting thread before returning.
        luaC_threadbarrier(L);
        setthvalue(L, L->top, waiting);
        incr_top(L);
        spawn_signal_callback(L, -1, 2, argc);
        lua_pop(L, 1);
        {}
    }
    return true;
}

// Burst-adaptive queued dispatch for Fire(). Scripts like admin-panel
// spammers fire sequences (player-select, then command) in tight bursts
// separated by task.wait() yields. Fixed per-fire spacing stretches those
// sequences across seconds and breaks them; dropping individual fires
// breaks them too. Instead, fires arriving in a tight cluster from the same
// caller thread form a burst: the whole burst is scheduled as a unit on a
// global timeline (bursts paced kBurstIntervalMs apart, fires inside a burst
// spaced kIntraBurstIntervalMs so adjacent clicks stay adjacent). If the
// backlog would exceed kMaxBurstBacklogMs the ENTIRE burst is dropped -
// accepted bursts are always complete, and the script's next iteration (an
// identical retry) re-schedules cleanly. Slow callers are never delayed: an
// idle timeline dispatches immediately.
static constexpr ULONGLONG kFireDropDelayMs = ~0ULL;

static ULONGLONG ReserveFireSlot(lua_State* caller)
{
    constexpr long long kBurstGapMs = 6;
    constexpr ULONGLONG kBurstIntervalMs = 16;
    constexpr ULONGLONG kIntraBurstIntervalMs = 1;
    constexpr ULONGLONG kMaxBurstBacklogMs = 1200;

    struct BurstState
    {
        long long lastArrivalMs = 0;
        ULONGLONG burstBaseMs = 0;
        ULONGLONG burstIndex = 0;
        bool burstDropped = false;
        bool seen = false;
    };

    static std::mutex fireMutex;
    static std::unordered_map<lua_State*, BurstState> burstsByCaller;
    static ULONGLONG nextBurstSlotMs = 0;

    const long long nowMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    std::lock_guard<std::mutex> lock(fireMutex);

    if (burstsByCaller.size() > 256)
    {
        for (auto it = burstsByCaller.begin(); it != burstsByCaller.end();)
        {
            if (nowMs - it->second.lastArrivalMs >= 60000)
                it = burstsByCaller.erase(it);
            else
                ++it;
        }
    }

    BurstState& state = burstsByCaller[caller];
    const bool newBurst = !state.seen || (nowMs - state.lastArrivalMs > kBurstGapMs);
    if (newBurst)
    {
        ULONGLONG base = static_cast<ULONGLONG>(nowMs);
        if (base < nextBurstSlotMs)
            base = nextBurstSlotMs;
        state.burstBaseMs = base;
        state.burstIndex = 0;
        state.burstDropped = (base - static_cast<ULONGLONG>(nowMs) > kMaxBurstBacklogMs);
        if (!state.burstDropped)
            nextBurstSlotMs = base + kBurstIntervalMs;
    }
    state.seen = true;
    state.lastArrivalMs = nowMs;

    if (state.burstDropped)
        return kFireDropDelayMs;

    const ULONGLONG slot = state.burstBaseMs + state.burstIndex * kIntraBurstIntervalMs;
    ++state.burstIndex;

    // Cap intra-burst delay too: a never-ending burst (gap never exceeds
    // kBurstGapMs) must not schedule seconds into the future or poison the
    // global timeline for other callers.
    // Compare only when slot is ahead of now: after a clock step back
    // (resume from suspend) the unsigned subtraction wrapped to ~1.8e19 and
    // permanently dropped every burst.
    if (slot > static_cast<ULONGLONG>(nowMs) &&
        slot - static_cast<ULONGLONG>(nowMs) > kMaxBurstBacklogMs)
    {
        state.burstDropped = true;
        return kFireDropDelayMs;
    }

    // Keep the next burst from overlapping a long burst's tail.
    const ULONGLONG minNextBurstMs = slot + kIntraBurstIntervalMs;
    if (minNextBurstMs > nextBurstSlotMs && minNextBurstMs <= static_cast<ULONGLONG>(nowMs) + kMaxBurstBacklogMs)
        nextBurstSlotMs = minNextBurstMs;

    return slot > static_cast<ULONGLONG>(nowMs) ? slot - static_cast<ULONGLONG>(nowMs) : 0;
}

static bool TryReadCurrentTlsPair(uintptr_t& tlsPtr, uint64_t& identity, uint64_t& caps)
{
    __try
    {
        if (!Offsets::RobloxThread::IdentityPtr)
            return false;
        const uintptr_t raw = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
        if (!raw)
            return false;
        tlsPtr = Roblox::GetIdentityStruct(raw);
        if (!tlsPtr)
            return false;
        identity = *reinterpret_cast<uint64_t*>(tlsPtr);
        caps = *reinterpret_cast<uint64_t*>(tlsPtr + Offsets::Capabilities::Capabilities);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// Pool of completed dispatch coroutines, recycled via lua_resetthread()
// (Luau's own reset: a finished thread with status reset to LUA_OK and
// ci==base_ci resumes as fresh). Spam dispatch created a brand-new thread
// object + stack arrays per fire — pure allocator/GC churn at hundreds
// of fires per second. Steady state reuses a handful of threads: zero
// allocation per dispatch. Yielded threads are never pooled (the task
// scheduler owns them while suspended, anchored by its own refs).
struct PooledFireThread
{
    lua_State* co = nullptr;
    // Exact creator thread: lua_newthread runs the engine's userthread
    // callback, which stamps the new thread with the creator's extra
    // space (script context/caps). lua_resetthread does not redo that
    // stamp, so a pooled thread may only be reused for the same owner
    // thread it was created from — never across different scripts.
    lua_State* owner = nullptr;
    int anchorRef = LUA_NOREF;
};
static std::mutex g_fireThreadPoolMutex;
static std::vector<PooledFireThread> g_fireThreadPool;
static constexpr size_t kMaxPooledFireThreads = 16;

// A/B isolation (remote/fire reported buggy under spam): pooling is
// disabled until cleared. Fresh thread per dispatch is the proven path.
static constexpr bool kFireThreadPoolEnabled = false;

static lua_State* AcquireFireThread(lua_State* ownerThread, int& outAnchorRef)
{
    outAnchorRef = LUA_NOREF;
    if (kFireThreadPoolEnabled)
    {
        std::lock_guard<std::mutex> lock(g_fireThreadPoolMutex);
        for (size_t i = 0; i < g_fireThreadPool.size(); ++i)
        {
            if (g_fireThreadPool[i].owner == ownerThread)
            {
                lua_State* co = g_fireThreadPool[i].co;
                outAnchorRef = g_fireThreadPool[i].anchorRef;
                g_fireThreadPool[i] = g_fireThreadPool.back();
                g_fireThreadPool.pop_back();
                lua_resetthread(co);
                co->namecall = nullptr;
                return co;
            }
        }
    }
    lua_State* co = lua_newthread(ownerThread);
    if (!co)
        return nullptr;
    // lua_newthread left co on the owner stack top; anchor it in the
    // registry (lua_ref does not pop) and drop the stack slot.
    outAnchorRef = lua_ref(ownerThread, -1);
    lua_pop(ownerThread, 1);
    return co;
}

static void ReleaseFireThread(lua_State* ownerThread, lua_State* co, int anchorRef, bool finished)
{
    (void)ownerThread;
    if (!finished)
    {
        // Yielded mid-handler (e.g. task.wait() before the remote fires):
        // keep the registry anchor. Dropping it would let the GC sweep
        // the suspended coroutine before the scheduler resumes it, and
        // the rest of the handler (the FireServer) would never run. The
        // ref leaks by design here — exactly what the pre-pool code did
        // with the owner-stack slot; yields are rare for click handlers
        // and the thread stays resumable by the task scheduler.
        return;
    }
    bool pooled = false;
    {
        std::lock_guard<std::mutex> lock(g_fireThreadPoolMutex);
        if (kFireThreadPoolEnabled && g_fireThreadPool.size() < kMaxPooledFireThreads)
        {
            g_fireThreadPool.push_back(PooledFireThread{co, ownerThread, anchorRef});
            pooled = true;
        }
    }
    if (!pooled && anchorRef != LUA_NOREF && anchorRef != LUA_REFNIL)
        lua_unref(ownerThread, anchorRef);
}

// Engine-faithful Fire dispatch: run the handler on a coroutine created from
// the connection's OWNER thread, so it inherits the owner script's identity,
// capabilities and script context exactly like a real signal dispatch -
// instead of a task.spawn coroutine owned by the executor (identity 8),
// which client anti-cheat watchdogs detect per fire. Returns false only when
// no usable owner thread exists (caller falls back to the guarded spawn).
static bool ResumeHandlerOnOwnerThread(lua_State* L, lua_State* ownerThread, Closure* fn, int argsStart, int argc)
{
    if (!ownerThread || !lua_thread_looks_alive(ownerThread) || !fn || ownerThread->global != L->global)
        return false;

    RobloxExtraSpace* ownerExtra = nullptr;
    if (!signal_safe_read(&ownerThread->userdata, &ownerExtra, sizeof(ownerExtra)) || !ownerExtra)
        return false;
    uint32_t ownerIdentity = 0;
    uint64_t ownerCaps = 0;
    if (!signal_safe_read(&ownerExtra->Identity, &ownerIdentity, sizeof(ownerIdentity)) ||
        !signal_safe_read(&ownerExtra->Capabilities, &ownerCaps, sizeof(ownerCaps)) ||
        ownerCaps == ::MaxCapabilities)
        return false;

    // Pooled coroutine (registry-anchored, never left on the owner stack):
    // a fresh lua_newthread per fire was pure allocator/GC churn.
    if (!lua_checkstack(ownerThread, 2))
        return false;
    const int ownerTop = lua_gettop(ownerThread);
    int anchorRef = LUA_NOREF;
    lua_State* co = AcquireFireThread(ownerThread, anchorRef);
    if (!co)
        return false;
    if (argc < 0 || !lua_checkstack(co, argc + 2))
    {
        ReleaseFireThread(ownerThread, co, anchorRef, true);
        lua_settop(ownerThread, ownerTop);
        return false;
    }
    luaC_threadbarrier(co);
    setclvalue(co, co->top, fn);
    incr_top(co);
    for (int i = 0; i < argc; ++i)
    {
        lua_pushvalue(L, argsStart + i);
        lua_xmove(L, co, 1);
    }

    uintptr_t tlsPtr = 0;
    uint64_t oldTlsIdentity = 0, oldTlsCaps = 0;
    const bool haveTls = TryReadCurrentTlsPair(tlsPtr, oldTlsIdentity, oldTlsCaps);
    if (haveTls)
        TryWriteIdentityPair(tlsPtr, static_cast<uint64_t>(ownerIdentity), ownerCaps);

    const int resumeStatus = lua_resume(co, ownerThread, argc);
    if (resumeStatus == LUA_ERRRUN)
    {
        // Rate-limited: a handler erroring on every spam iteration must
        // not turn into a WriteFile + periodic FlushFileBuffers per error
        // on the game thread (direct frame hitches while spamming).
        static std::atomic<long long> s_lastHandlerErrorLogMs{0};
        const long long nowMs = static_cast<long long>(GetTickCount64());
        long long lastMs = s_lastHandlerErrorLogMs.load(std::memory_order_relaxed);
        if (nowMs - lastMs >= 1000 &&
            s_lastHandlerErrorLogMs.compare_exchange_strong(lastMs, nowMs, std::memory_order_relaxed))
            LOGF("Signals", "Fire handler errored on owner thread");
    }

    if (haveTls)
        TryWriteIdentityPair(tlsPtr, oldTlsIdentity, oldTlsCaps);

    // Drop any resume results from the owner stack, then recycle the
    // thread if it finished; a yielded thread belongs to the task
    // scheduler now (its own anchoring keeps it alive while suspended).
    lua_settop(ownerThread, ownerTop);
    ReleaseFireThread(ownerThread, co, anchorRef, resumeStatus != LUA_YIELD);
    return true;
}

// Internal delayed-fire queue. The previous implementation routed every
// delayed fire through task.delay, which allocates a fresh Luau thread
// and timer entry per fire; under spam (hundreds to thousands of fires
// per second, most of them delayed by the burst pacer by a few ms) that
// churn was a visible source of frame hitches. Entries now live in a
// plain vector and are drained once per engine step by
// ProcessDelayedFires (scheduler), quantized to frame boundaries exactly
// like task.delay itself. Handler/args are anchored as registry refs on
// the scheduling thread and released after dispatch.
struct DelayedFire
{
    ULONGLONG dueMs = 0;
    uint64_t seq = 0;
    uintptr_t internal = 0;
    lua_State* ownerThread = nullptr;
    lua_State* refThread = nullptr;
    int handlerRef = LUA_NOREF;
    std::vector<int> argRefs;
    uint64_t generation = 0;
};
static std::mutex g_delayedFireMutex;
static std::vector<DelayedFire> g_delayedFires;
static uint64_t g_delayedFireSeq = 0;
// Immediate (synchronous) dispatches already spent in the current engine
// step; reset by ProcessDelayedFires each drain. Past the cap, fires go
// through the budgeted delayed queue instead of executing their handler
// inline in the caller's Fire() and stalling the script thread mid-loop.
static std::atomic<int> g_immediateFiresThisStep{0};
// firesignal is a synchronous API: callers expect handlers to have run before
// it returns. conn_fire's burst pacing / per-step quota must not defer those
// fires onto the delayed queue.
static thread_local int g_forceSyncFireDepth = 0;
static constexpr int kMaxImmediateFiresPerStep = 2;
static ULONGLONG g_earliestDelayedDueMs = ~0ULL; // guarded by g_delayedFireMutex
static constexpr size_t kMaxDelayedFires = 1024;
static constexpr size_t kMaxDelayedPerDrain = 16;
// Items older than this are dropped instead of dispatched: a spam script
// that has stopped (or fallen far behind the budgeted drain) must not
// keep firing seconds-old queued clicks long after the stop.
static constexpr ULONGLONG kMaxDelayedAgeMs = 300;

static ULONGLONG SteadyNowMs()
{
    return static_cast<ULONGLONG>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

static void UnrefDelayedFireRefs(const DelayedFire& item, lua_State* fallbackL)
{
    // Refs belong to the scheduling thread's registry. Once the generation
    // rolled, that registry is gone; unref'ing through a stale lua_State can
    // touch freed global memory.
    if (item.generation != Shared::StateGeneration.load(std::memory_order_acquire))
        return;
    lua_State* t = (item.refThread && lua_thread_looks_alive(item.refThread)) ? item.refThread : fallbackL;
    if (!t)
        return;
    if (item.handlerRef != LUA_NOREF && item.handlerRef != LUA_REFNIL)
        lua_unref(t, item.handlerRef);
    for (int ref : item.argRefs)
    {
        if (ref != LUA_NOREF && ref != LUA_REFNIL)
            lua_unref(t, ref);
    }
}

namespace Signals
{
void ProcessDelayedFires(lua_State* L)
{
    if (!L)
        return;
    g_immediateFiresThisStep.store(0, std::memory_order_relaxed);
    const ULONGLONG nowMs = SteadyNowMs();
    // Reused across drains (single step thread): no per-frame allocation
    // of the due/keep vectors in steady state.
    thread_local std::vector<DelayedFire> due;
    due.clear();
    {
        std::lock_guard<std::mutex> lock(g_delayedFireMutex);
        if (g_delayedFires.empty() || nowMs < g_earliestDelayedDueMs)
            return;
        thread_local std::vector<DelayedFire> keep;
        keep.clear();
        keep.reserve(g_delayedFires.size());
        for (auto& item : g_delayedFires)
        {
            if (item.dueMs <= nowMs && due.size() < kMaxDelayedPerDrain)
                due.push_back(std::move(item));
            else
                keep.push_back(std::move(item));
        }
        g_delayedFires.swap(keep);
        g_earliestDelayedDueMs = ~0ULL;
        for (const auto& item : g_delayedFires)
        {
            if (item.dueMs < g_earliestDelayedDueMs)
                g_earliestDelayedDueMs = item.dueMs;
        }
    }
    if (due.empty())
        return;
    std::stable_sort(due.begin(), due.end(), [](const DelayedFire& a, const DelayedFire& b) {
        return a.dueMs != b.dueMs ? a.dueMs < b.dueMs : a.seq < b.seq;
    });

    const uint64_t generation = Shared::StateGeneration.load(std::memory_order_acquire);
    // Time-sliced drain: executing a whole burst of handlers inside one
    // engine step is the remaining frame-spike source under spam (each
    // handler runs game UI/remote code). Stop after ~1500us and carry the
    // still-due remainder to the next frame; order is re-established by
    // the (dueMs, seq) sort on the next drain.
    const auto drainStart = std::chrono::steady_clock::now();
    size_t processed = 0;
    for (size_t di = 0; di < due.size(); ++di)
    {
        auto& item = due[di];
        if (item.generation == generation && nowMs - item.dueMs <= kMaxDelayedAgeMs)
        {
            const int top = lua_gettop(L);
            const int argc = static_cast<int>(item.argRefs.size());
            if (lua_checkstack(L, argc + 4) && item.handlerRef > 0 && item.handlerRef != LUA_REFNIL)
            {
                lua_getref(L, item.handlerRef);
                if (lua_isfunction(L, -1))
                {
                    Closure* fn = clvalue(luaA_toobject(L, -1));

                    // Re-check at execution time: the connection may have been
                    // disabled or disconnected during the delay.
                    bool enabledOk = true;
                    if (item.internal)
                    {
                        connection_struct tmp{};
                        tmp.connection = item.internal;
                        tmp.IsValid = true;
                        if (!con_enabled(&tmp))
                            enabledOk = false;
                        else if (connection_once_state(item.internal, true))
                            set_enabled(&tmp, 0);
                    }

                    if (enabledOk)
                    {
                        const int argsStart = lua_gettop(L) + 1;
                        for (int ref : item.argRefs)
                            lua_getref(L, ref);
                        if (!ResumeHandlerOnOwnerThread(L, item.ownerThread, fn, argsStart, argc))
                        {
                            ScopedSignalDispatchIdentity dispatchGuard(L, item.ownerThread, fn);
                            if (lua_pcall(L, argc, 0, 0) != LUA_OK)
                                lua_pop(L, 1);
                        }
                    }
                }
            }
            lua_settop(L, top);
        }
        UnrefDelayedFireRefs(item, L);
        processed = di + 1;
        if (processed < due.size() &&
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - drainStart)
                    .count() > 1500)
            break;
    }

    if (processed < due.size())
    {
        std::vector<DelayedFire> rest;
        rest.reserve(due.size() - processed);
        ULONGLONG restEarliest = ~0ULL;
        for (size_t k = processed; k < due.size(); ++k)
        {
            if (due[k].dueMs < restEarliest)
                restEarliest = due[k].dueMs;
            rest.push_back(std::move(due[k]));
        }
        std::lock_guard<std::mutex> lock(g_delayedFireMutex);
        g_delayedFires.insert(g_delayedFires.begin(), std::make_move_iterator(rest.begin()),
                               std::make_move_iterator(rest.end()));
        if (restEarliest < g_earliestDelayedDueMs)
            g_earliestDelayedDueMs = restEarliest;
    }
}
} // namespace Signals

static void ScheduleThrottledFire(lua_State* L, int handlerIndex, int argsStart, int argc, lua_State* ownerThread,
                                  ULONGLONG delayMs, uintptr_t internal)
{
    const int topOnEntry = lua_gettop(L);
    handlerIndex = lua_absindex(L, handlerIndex);
    argsStart = lua_absindex(L, argsStart);

    DelayedFire item;
    item.dueMs = SteadyNowMs() + delayMs;
    item.internal = internal;
    item.ownerThread = ownerThread;
    item.refThread = L;
    item.generation = Shared::StateGeneration.load(std::memory_order_acquire);

    lua_pushvalue(L, handlerIndex);
    item.handlerRef = lua_ref(L, -1);
    lua_pop(L, 1);
    if (argc > 0)
        item.argRefs.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i)
    {
        lua_pushvalue(L, argsStart + i);
        const int ref = lua_ref(L, -1);
        lua_pop(L, 1);
        item.argRefs.push_back(ref);
    }

    bool enqueued = false;
    {
        std::lock_guard<std::mutex> lock(g_delayedFireMutex);
        item.seq = g_delayedFireSeq++;
        if (item.dueMs < g_earliestDelayedDueMs)
            g_earliestDelayedDueMs = item.dueMs;
        if (g_delayedFires.size() < kMaxDelayedFires)
        {
            g_delayedFires.push_back(std::move(item));
            enqueued = true;
        }
    }
    if (!enqueued)
        UnrefDelayedFireRefs(item, L);

    lua_settop(L, topOnEntry - 1);
}

// Resolves the handler for Fire(), serving repeat fires of the same
// connection from g_fire_fn_cache. A hit requires the slot's current
// function_id, weak object, owner thread and generation to all match the
// cached entry (and the closure fingerprint to be unchanged), so any
// disconnect/disable/replacement re-resolves through the owner registry.
static Closure* ResolveFireFunctionCached(uintptr_t connection, std::uintptr_t weakObj, lua_State* thread)
{
    if (!connection || !weakObj || !thread)
        return get_connection_function(weakObj);

    std::int32_t curFuncId = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(weakObj + ConnOffsets::SlotWrapper::function_id), &curFuncId,
                          sizeof(curFuncId)) ||
        curFuncId <= 0)
        return get_connection_function(weakObj);

    const uint64_t generation = Shared::StateGeneration.load(std::memory_order_acquire);
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        auto it = g_fire_fn_cache.find(connection);
        if (it != g_fire_fn_cache.end())
        {
            const FireFnCacheEntry& e = it->second;
            Closure* fn = e.fn;
            if (e.weakObj == weakObj && e.thread == thread && e.funcId == curFuncId && e.generation == generation &&
                fn && fn->tt == LUA_TFUNCTION && (fn->isC != 0) == e.fnIsC &&
                (fn->isC ? reinterpret_cast<void*>(fn->c.f)
                         : (fn->l.p ? reinterpret_cast<void*>(fn->l.p) : nullptr)) == e.fnCode)
                return fn;
        }
    }

    Closure* fn = get_connection_function(weakObj);
    if (!fn || fn->tt != LUA_TFUNCTION)
        return fn;

    // Only cache when the slot's current id really denotes this closure
    // (the enabled path); the disabled-slot original never enters here.
    // Read-only registry lookup: no stack push on a possibly foreign thread.
    const bool matches = registry_closure(thread, curFuncId) == fn;
    if (!matches)
        return fn;

    FireFnCacheEntry entry;
    entry.weakObj = weakObj;
    entry.thread = thread;
    entry.fn = fn;
    entry.funcId = curFuncId;
    entry.generation = generation;
    entry.fnIsC = fn->isC;
    entry.fnCode = fn->isC ? reinterpret_cast<void*>(fn->c.f)
                           : (fn->l.p ? reinterpret_cast<void*>(fn->l.p) : nullptr);
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        if (g_fire_fn_cache.size() > kMaxFireFnCacheEntries)
            g_fire_fn_cache.clear();
        g_fire_fn_cache[connection] = entry;
    }
    return fn;
}

// Validated fast resolution for Fire(): succeeds only when the cheap
// authoritative checks pass AND the handler resolves (through the cache
// or freshly, with slot funcId verification) to a real handler. The
// enabled flag, the absence of a disabled-slot entry, a non-marker slot
// identity (same funcId as the cached resolution implies the disconnect
// marker stub was not installed) and the once-fired state together cover
// everything con_enabled() checks, without its per-fire registry probe
// on the owner thread or its weak-object chain walks. Any doubt returns
// false and conn_fire falls through to the full con_enabled() path.
// Local build: fast path enabled (user-directed optimization). The cache
// hit validates enabled byte, funcId, weak object, owner thread, state
// generation and closure code identity; any doubt falls through to the
// full con_enabled() + direct resolution path in conn_fire.
static constexpr bool kFireFastPathEnabled = true;

static bool TryResolveFireFast(lua_State* L, connection_struct* con, Closure** outFn, lua_State** outOwner)
{
    if (!kFireFastPathEnabled)
        return false;
    if (!con || !con->connection || !con->IsValid)
        return false;

    std::uintptr_t enabledVal = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(con->connection + ConnOffsets::Connection::enabled), &enabledVal,
                          sizeof(enabledVal)) ||
        enabledVal == 0)
        return false;
    if (connection_once_state(con->connection, false))
        return false;
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        if (g_disabled_slot_funcs.find(con->connection) != g_disabled_slot_funcs.end())
            return false;
    }

    const auto weak = get_weak_object_ptr(con->connection);
    if (!weak)
        return false;
    lua_State* thread = get_connection_thread(weak);
    if (!thread)
        return false;

    global_State* ownerGlobal = nullptr;
    global_State* curGlobal = nullptr;
    signal_safe_read(&thread->global, &ownerGlobal, sizeof(ownerGlobal));
    signal_safe_read(&L->global, &curGlobal, sizeof(curGlobal));
    if (!ownerGlobal || !curGlobal || ownerGlobal->mainthread != curGlobal->mainthread)
        return false;

    Closure* fn = ResolveFireFunctionCached(con->connection, weak, thread);
    if (!fn || fn->tt != LUA_TFUNCTION)
        return false;
    if (fn->isC && fn->c.f == conn_marked_disconnected_stub)
        return false;

    *outFn = fn;
    *outOwner = thread;
    return true;
}

static int conn_fire(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    // STEALTH: diagnostic telemetry removed
    auto* con = get_con_from_table(L, 1);
    if (!con || !con->connection || !con->IsValid)
        return 0;

    Closure* function = nullptr;
    lua_State* ownerThread = nullptr;
    if (!TryResolveFireFast(L, con, &function, &ownerThread))
    {
    // The engine never invokes disabled connections; Fire() must match or
    // handlers the game deliberately disabled (e.g. admin buttons for
    // non-admins) would run anyway and trip anti-cheat remote checks.
    if (!con_enabled(con))
    {
        // STEALTH: diagnostic telemetry removed
        return 0;
    }

    const auto weak_ref = get_weak_object_ptr(con->connection);
    if (weak_ref)
    {
        ownerThread = get_connection_thread(weak_ref);
        bool foreign = false;
        if (ownerThread)
        {
            global_State* ownerGlobal = nullptr;
            global_State* curGlobal = nullptr;
            signal_safe_read(&ownerThread->global, &ownerGlobal, sizeof(ownerGlobal));
            signal_safe_read(&L->global, &curGlobal, sizeof(curGlobal));
            if (ownerGlobal && curGlobal)
                foreign = (ownerGlobal->mainthread != curGlobal->mainthread);
        }
        if (foreign)
        {
            // STEALTH: diagnostic telemetry removed
            return 0;
        }
        // A/B isolation: direct resolution (no handler cache) in conn_fire.
        function = get_connection_function(weak_ref);
    }
    } // full-check path

    if (!(function && function->tt == LUA_TFUNCTION) && try_resume_waiting_connection(L, con, false))
    {
        // STEALTH: diagnostic telemetry removed
        return 0;
    }

    if (function && function->tt == LUA_TFUNCTION)
    {
        const int argc = lua_gettop(L) - 1;
        const bool forceSync = g_forceSyncFireDepth > 0;
        const bool oncePending = ConnectionIsOncePending(con->connection);
        const ULONGLONG fireDelayMs = (forceSync || oncePending) ? 0 : ReserveFireSlot(L);
        if (fireDelayMs == kFireDropDelayMs)
            return 0;
        if (fireDelayMs == 0 && connection_once_state(con->connection, true))
        {
            set_enabled(con, 0);
            con->IsValid = false;
        }
        {}
        // STEALTH: diagnostic telemetry removed
        const bool immediateLeft = forceSync ||
                                   (fireDelayMs == 0 &&
                                    g_immediateFiresThisStep.fetch_add(1, std::memory_order_relaxed) <
                                        kMaxImmediateFiresPerStep);
        if (immediateLeft)
        {
            if (!ResumeHandlerOnOwnerThread(L, ownerThread, function, 2, argc))
            {
                // Synchronous fallback (executor-owned handlers land here:
                // their owner caps are already MaxCapabilities, which
                // ResumeHandlerOnOwnerThread rejects). Connection:Fire is
                // a synchronous API — task.spawn deferred execution to the
                // next resumption cycle, so callers reading handler side
                // effects right after Fire() saw nothing yet. Resume a
                // fresh anchored coroutine inline instead (same pattern as
                // the tracked-ref path below); yielded handlers stay
                // anchored by the registry ref until the scheduler resumes
                // them.
                if (!lua_checkstack(L, 2))
                    return 0;
                luaC_threadbarrier(L);
                setclvalue(L, L->top, function);
                incr_top(L);
                ScopedSignalDispatchIdentity dispatchGuard(L, ownerThread, function);
                lua_State* coParent =
                    (ownerThread && lua_thread_looks_alive(ownerThread) && ownerThread->global == L->global)
                        ? ownerThread
                        : L;
                if (!lua_checkstack(coParent, 2))
                {
                    lua_pop(L, 1);
                    return 0;
                }
                const int coParentTop = lua_gettop(coParent);
                lua_State* co = lua_newthread(coParent);
                if (!co)
                {
                    lua_settop(coParent, coParentTop);
                    lua_pop(L, 1);
                    return 0;
                }
                const int anchorRef = lua_ref(coParent, -1);
                lua_pop(coParent, 1);
                lua_settop(coParent, coParentTop);
                lua_pushvalue(L, -1);
                lua_xmove(L, co, 1);
                for (int i = 1; i <= argc; ++i)
                {
                    lua_pushvalue(L, 1 + i);
                    lua_xmove(L, co, 1);
                }
                const int resumeStatus = lua_resume(co, coParent, argc);
                if (resumeStatus != LUA_YIELD && anchorRef != LUA_NOREF && anchorRef != LUA_REFNIL)
                    lua_unref(coParent, anchorRef);
                lua_settop(L, 0);
            }
        }
        else
        {
            if (!lua_checkstack(L, 2))
                return 0;
            luaC_threadbarrier(L);
            setclvalue(L, L->top, function);
            incr_top(L);
            ScheduleThrottledFire(L, -1, 2, argc, ownerThread, fireDelayMs == 0 ? 1 : fireDelayMs, con->connection);
        }
        return 0;
    }

    const int ref = resolve_tracked_ref(L, 1, con, ("_TFR"), false);
    if (ref > 0)
    {
        lua_remove(L, 1);
        const int argc = lua_gettop(L);
        lua_getref(L, ref);
        if (lua_isfunction(L, -1))
        {
            const ULONGLONG fireDelayMs = ReserveFireSlot(L);
            if (fireDelayMs == kFireDropDelayMs)
            {
                lua_pop(L, 1);
                return 0;
            }
            if (fireDelayMs != 0)
            {
                ScheduleThrottledFire(L, -1, 1, argc, ownerThread, fireDelayMs, con->connection);
                return 0;
            }
            lua_State* coParent =
                (ownerThread && lua_thread_looks_alive(ownerThread) && ownerThread->global == L->global)
                    ? ownerThread
                    : L;
            if (!lua_checkstack(coParent, 2))
            {
                lua_settop(L, 0);
                return 0;
            }
            const int coParentTop = lua_gettop(coParent);
            lua_State* co = lua_newthread(coParent);
            if (!co)
            {
                lua_settop(coParent, coParentTop);
                lua_settop(L, 0);
                return 0;
            }
            // Anchor the coroutine in the registry instead of leaving it on
            // the parent stack: a yielded handler must survive GC and must
            // not leak a stack slot on the owner thread until reset.
            const int anchorRef = lua_ref(coParent, -1);
            lua_pop(coParent, 1);
            lua_settop(coParent, coParentTop);
            // L stack here: [args 1..argc, function]. Copy the function from
            // L's own stack (a thread pushed on coParent is invisible to L).
            lua_pushvalue(L, -1);
            lua_xmove(L, co, 1);
            for (int i = 1; i <= argc; ++i)
            {
                lua_pushvalue(L, i);
                lua_xmove(L, co, 1);
            }
            // STEALTH: diagnostic telemetry removed
            const int resumeStatus = lua_resume(co, coParent, argc);
            if (resumeStatus != LUA_YIELD && anchorRef != LUA_NOREF && anchorRef != LUA_REFNIL)
                lua_unref(coParent, anchorRef);
            lua_settop(L, 0);
            {}
            return 0;
        }
        lua_pop(L, 1);
    }
    // STEALTH: diagnostic telemetry removed
    return 0;
}

namespace Signals
{
static bool is_foreign_state(lua_State* source, lua_State* target);
static bool fire_foreign_function(lua_State* source, lua_State* owner, Closure* function, int firstArg, int argCount);
} // namespace Signals

static int conn_defer(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* con = get_con_from_table(L, 1);
    if (!con || !con->connection)
        return 0;

    if (!con_enabled(con))
        return 0;

    if (try_resume_waiting_connection(L, con, true))
        return 0;

    const auto weak_ref = get_weak_object_ptr(con->connection);
    if (!weak_ref)
        return 0;

    lua_State* ownerThread = get_connection_thread(weak_ref);
    const auto function = get_connection_function(weak_ref);
    if (!function || function->tt != LUA_TFUNCTION)
        return 0;

    lua_remove(L, 1);
    const int argc = lua_gettop(L);

    // A handler owned by another global_State cannot be pushed into L or
    // handed to L's task.defer; run it on its own VM with copied arguments.
    if (ownerThread && Signals::is_foreign_state(L, ownerThread))
    {
        Signals::fire_foreign_function(L, ownerThread, function, 1, argc);
        return 0;
    }

    lua_getglobal(L, ("task"));
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return 0;
    }
    // Raw lookup so a hostile task global or __index cannot longjmp through
    // the dispatch guard.
    lua_rawgetfield(L, -1, ("defer"));
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        return 0;
    }
    if (!lua_checkstack(L, argc + 2))
    {
        lua_pop(L, 1);
        return 0;
    }

    luaC_threadbarrier(L);
    setclvalue(L, L->top, function);
    incr_top(L);

    for (int i = 1; i <= argc; ++i)
        lua_pushvalue(L, i);

    {
        ScopedSignalDispatchIdentity dispatchGuard(L, ownerThread, function);
        if (lua_pcall(L, argc + 1, 0, 0) != LUA_OK)
            lua_pop(L, 1);
    }
    return 0;
}

static int conn_disable(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* con = get_con_from_table(L, 1);
    if (!con || !con->connection)
        return 0;

    connection_is_disconnected(0);
    if (find_live_disabled_state(con->connection, nullptr))
        return 0;

    const auto weak_obj = get_weak_object_ptr(con->connection);
    lua_State* thread = weak_obj ? get_connection_thread(weak_obj) : nullptr;
    if (weak_obj && thread)
    {
        std::int32_t origFuncId = 0;
        if (signal_safe_read(reinterpret_cast<void*>(weak_obj + ConnOffsets::SlotWrapper::function_id), &origFuncId,
                             sizeof(origFuncId)) &&
            origFuncId > 0)
        {
            lua_pushcfunction(thread, conn_noop, ("Connection.DisabledNoop"));
            const std::int32_t noopFuncId = lua_ref(thread, -1);
            lua_pop(thread, 1);
            if (noopFuncId > 0 &&
                signal_safe_write(reinterpret_cast<void*>(weak_obj + ConnOffsets::SlotWrapper::function_id),
                                  &noopFuncId, sizeof(noopFuncId)))
            {
                { std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex); g_disabled_slot_funcs[con->connection] = {weak_obj, thread, origFuncId, noopFuncId, Shared::StateGeneration.load()}; }
                return 0;
            }
            if (noopFuncId > 0)
                lua_unref(thread, noopFuncId);
        }
    }

    set_enabled(con, 0);
    return 0;
}

static void restore_disabled_slot(std::uintptr_t connection)
{
    std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
    auto it = g_disabled_slot_funcs.find(connection);
    if (it == g_disabled_slot_funcs.end())
        return;

    const DisabledSlotState state = it->second;
    const bool live = disabled_state_is_live(connection, state);
    g_disabled_slot_funcs.erase(it);

    if (live && state.weakObj && IsPtrValid(state.weakObj) && state.origFuncId > 0)
    {
        signal_safe_write(reinterpret_cast<void*>(state.weakObj + ConnOffsets::SlotWrapper::function_id),
                          &state.origFuncId, sizeof(state.origFuncId));
    }
    if (state.generation == Shared::StateGeneration.load() && state.thread &&
        lua_thread_looks_alive(state.thread) && state.noopFuncId > 0)
    {
        lua_unref(state.thread, state.noopFuncId);
    }
}

static int conn_disconnect(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* con = get_con_from_table(L, 1);
    if (!con || !con->connection)
        return 0;
    connection_is_disconnected(0); // refresh the generation scoped set
    restore_disabled_slot(con->connection);
    set_enabled(con, 0);
    con->IsValid = false;

    mark_connection_disconnected(con->connection);
    int unrefId = LUA_NOREF;
    {
        std::lock_guard<std::mutex> lk(g_connection_cache_mutex);
        const auto cached = g_connection_cache.find({L->global, con->connection});
        if (cached != g_connection_cache.end())
        {
            if (cached->second.generation == Shared::StateGeneration.load() && cached->second.ref > 0)
                unrefId = cached->second.ref;
            g_connection_cache.erase(cached);
        }
    }
    if (unrefId > 0)
        lua_unref(L, unrefId);
    return 0;
}

static int conn_enable(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* con = get_con_from_table(L, 1);
    if (!con || !con->connection)
        return 0;

    connection_is_disconnected(0);
    if (find_live_disabled_state(con->connection, nullptr))
    {
        restore_disabled_slot(con->connection);
        return 0;
    }

    set_enabled(con, con->oldEnabled ? con->oldEnabled : 1);
    return 0;
}

static lua_State* get_wait_thread(std::uintptr_t signalPtr)
{
    uintptr_t slot_wrapper_self = 0;
    signal_safe_read(reinterpret_cast<void*>(signalPtr + ConnOffsets::Connection::slot_wrapper_self),
                     &slot_wrapper_self, sizeof(slot_wrapper_self));
    if (!slot_wrapper_self || !IsPtrValid(slot_wrapper_self))
        return nullptr;

    uintptr_t container = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(slot_wrapper_self + 0x50), &container, sizeof(container)))
        return nullptr;
    if (!container || !IsPtrValid(container))
        return nullptr;

    lua_State* thread = nullptr;
    if (!signal_safe_read(reinterpret_cast<void*>(container + 0x28), &thread, sizeof(thread)))
        return nullptr;
    if (!thread || !IsPtrValid(reinterpret_cast<uintptr_t>(thread)))
        return nullptr;

    uint8_t tt = 0;
    if (!signal_safe_read(&thread->tt, &tt, sizeof(tt)) || tt != LUA_TTHREAD)
        return nullptr;

    global_State* g = nullptr;
    if (!signal_safe_read(&thread->global, &g, sizeof(g)) || !g)
        return nullptr;

    return thread;
}

static int connection_index(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TSTRING);

    size_t keyLength = 0;
    const char* key = lua_tolstring(L, 2, &keyLength);
    if (!key)
        return 0;
    const auto keyIs = [key, keyLength](const char* literal) -> bool
    {
        const size_t literalLength = strlen(literal);
        return keyLength == literalLength && memcmp(key, literal, literalLength) == 0;
    };
    auto* con = get_con_from_table(L, 1);

    if (con && con->connection && !con->IsValid)
    {
        if (keyIs("Enabled") || keyIs("LuaConnection"))
        {
            lua_pushboolean(L, false);
            return 1;
        }
        if (keyIs("ForeignState"))
        {
            lua_pushboolean(L, con->ForeignState);
            return 1;
        }
        if (keyIs("Function") || keyIs("Thread"))
        {
            lua_pushnil(L);
            return 1;
        }
        lua_pushcfunction(L, conn_noop, ("conn_noop"));
        return 1;
    }

    if (!con || !con->connection)
    {
        if (keyIs("Enabled") || keyIs("ForeignState") || keyIs("LuaConnection"))
        {
            lua_pushboolean(L, false);
            return 1;
        }
        if (keyIs("Function") || keyIs("Thread"))
        {
            lua_pushnil(L);
            return 1;
        }
        lua_pushcfunction(L, conn_noop, ("conn_noop"));
        return 1;
    }

    if (keyIs("Enabled"))
    {
        lua_pushboolean(L, con_enabled(con));
        return 1;
    }
    if (keyIs("Disable"))
    {
        lua_pushcfunction(L, conn_disable, ("Connection.Disable"));
        return 1;
    }
    if (keyIs("Disconnect"))
    {
        lua_pushcfunction(L, conn_disconnect, ("Connection.Disconnect"));
        return 1;
    }
    if (keyIs("Enable"))
    {
        lua_pushcfunction(L, conn_enable, ("Connection.Enable"));
        return 1;
    }
    if (keyIs("Fire"))
    {
        lua_pushcfunction(L, conn_fire, ("Connection.Fire"));
        return 1;
    }
    if (keyIs("Defer"))
    {
        lua_pushcfunction(L, conn_defer, ("Connection.Defer"));
        return 1;
    }

    const auto weak_ref = get_weak_object_ptr(con->connection);
    lua_State* nativeThread = weak_ref ? get_connection_thread(weak_ref) : nullptr;

    Closure* nativeFunction = nullptr;
    bool nativeFunctionResolved = false;
    auto native_function = [&]() -> Closure*
    {
        if (!nativeFunctionResolved)
        {
            nativeFunctionResolved = true;
            if (weak_ref)
                nativeFunction = get_connection_function(weak_ref);
        }
        return nativeFunction;
    };

    const int trackedFuncRef = resolve_tracked_ref(L, 1, con, ("_TFR"), false);
    const int trackedThreadRef = resolve_tracked_ref(L, 1, con, ("_TTR"), true);

    if (nativeThread)
    {
        global_State* nativeGlobal = nullptr;
        global_State* currentGlobal = nullptr;
        signal_safe_read(&nativeThread->global, &nativeGlobal, sizeof(nativeGlobal));
        signal_safe_read(&L->global, &currentGlobal, sizeof(currentGlobal));
        con->ForeignState = (nativeGlobal && currentGlobal && nativeGlobal != currentGlobal);
    }
    else
    {
        con->ForeignState = false;
    }

    auto is_lua_connection = [&]() -> bool
    {
        Closure* fn = native_function();
        if (fn && fn->tt == LUA_TFUNCTION)
            return !fn->isC && !con->ForeignState;

        // Signal:Wait owns a suspended Lua thread rather than a handler.
        if (get_wait_thread(con->connection))
            return true;

        if (trackedFuncRef > 0)
        {
            lua_getref(L, trackedFuncRef);
            const bool tracked = lua_type(L, -1) == LUA_TFUNCTION;
            lua_pop(L, 1);
            if (tracked)
                return true;
        }

        return false;
    };

    if (keyIs("ForeignState"))
    {
        lua_pushboolean(L, con->ForeignState);
    }
    else if (keyIs("LuaConnection"))
    {
        lua_pushboolean(L, is_lua_connection());
    }
    else if (keyIs("Function"))
    {
        if (con->ForeignState)
        {
            lua_pushnil(L);
            return 1;
        }
        lua_rawgetfield(L, 1, ("_FN"));
        if (!lua_isnil(L, -1))
            return 1;
        lua_pop(L, 1);
        Closure* fn = native_function();
        if (fn && fn->tt == LUA_TFUNCTION)
        {
            if (!lua_checkstack(L, 2))
            {
                lua_pushnil(L);
                return 1;
            }
            luaC_threadbarrier(L);
            setclvalue(L, L->top, fn);
            incr_top(L);
        }
        else if (trackedFuncRef > 0)
        {
            lua_getref(L, trackedFuncRef);
        }
        else
        {
            lua_pushnil(L);
        }
    }
    else if (keyIs("Thread"))
    {
        lua_rawgetfield(L, 1, ("_TH"));
        if (!lua_isnil(L, -1))
            return 1;
        lua_pop(L, 1);
        lua_State* thread = nativeThread;

        if (!thread || thread->tt != LUA_TTHREAD)
            thread = get_wait_thread(con->connection);

        if (thread && thread->tt == LUA_TTHREAD)
        {
            global_State* nativeGlobal = nullptr;
            global_State* currentGlobal = nullptr;
            signal_safe_read(&thread->global, &nativeGlobal, sizeof(nativeGlobal));
            signal_safe_read(&L->global, &currentGlobal, sizeof(currentGlobal));
            if (nativeGlobal == currentGlobal)
            {
                if (lua_checkstack(L, 2))
                {
                    luaC_threadbarrier(L);
                    setthvalue(L, L->top, thread);
                    incr_top(L);
                }
                else
                {
                    lua_pushnil(L);
                }
            }
            else
            {
                lua_pushnil(L);
            }
        }
        else if (trackedThreadRef > 0)
        {
            lua_getref(L, trackedThreadRef);
            if (!lua_isthread(L, -1))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
            }
        }
        else
        {
            lua_pushnil(L);
        }
    }
    else
    {
        lua_pushnil(L);
    }

    return 1;
}

static int connection_newindex(lua_State* L)
{
    return 0;
}

static bool TryPushCachedConnectionProxy(lua_State* L, uintptr_t signalPtr)
{
    // A/B isolation: proxy cache disabled until cleared; every
    // getconnections() call builds fresh proxies like the original code.
    static constexpr bool kProxyCacheEnabled = false;
    if (!kProxyCacheEnabled)
        return false;
    const auto weak = get_weak_object_ptr(signalPtr);
    if (!weak)
        return false;
    lua_State* thread = get_connection_thread(weak);
    if (!thread)
        return false;
    std::int32_t funcId = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(weak + ConnOffsets::SlotWrapper::function_id), &funcId,
                          sizeof(funcId)) ||
        funcId <= 0)
        return false;
    const uint64_t generation = Shared::StateGeneration.load(std::memory_order_acquire);
    int tableRef = LUA_NOREF;
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        auto it = g_proxy_cache.find(signalPtr);
        if (it != g_proxy_cache.end())
        {
            const ProxyCacheEntry& e = it->second;
            if (e.global == L->global && e.generation == generation && e.weakObj == weak && e.thread == thread &&
                e.funcId == funcId)
                tableRef = e.tableRef;
        }
    }
    if (tableRef == LUA_NOREF || tableRef == LUA_REFNIL)
        return false;
    lua_getref(L, tableRef);
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return false;
    }
    // Refresh the mutable connection state on the reused proxy.
    lua_rawgetfield(L, -1, ("Object"));
    if (lua_islightuserdata(L, -1))
    {
        auto* c = as_live_connection_struct(static_cast<connection_struct*>(lua_tolightuserdata(L, -1)));
        if (c && c->connection == signalPtr)
        {
            c->IsValid = true;
            std::uintptr_t enabledVal = 0;
            signal_safe_read(reinterpret_cast<void*>(signalPtr + ConnOffsets::Connection::enabled), &enabledVal,
                             sizeof(enabledVal));
            c->oldEnabled = enabledVal;
        }
    }
    lua_pop(L, 1);
    return true;
}

static int push_connection_mt(lua_State* L, uintptr_t signalPtr)
{
    if (TryPushCachedConnectionProxy(L, signalPtr))
        return 1;
    auto* conn = static_cast<connection_struct*>(lua_newuserdata(L, sizeof(connection_struct)));
    conn->connection = signalPtr;

    std::uintptr_t enabled_val = 0;
    signal_safe_read(reinterpret_cast<void*>(signalPtr + ConnOffsets::Connection::enabled), &enabled_val,
                     sizeof(enabled_val));
    conn->oldEnabled = enabled_val;
    conn->IsValid = true;
    conn->ForeignState = false;
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        g_live_connection_structs.insert(conn);
    }
    attach_connection_ud_metatable(L);

    lua_newtable(L); // stack: userdata, proxy table
    lua_pushlightuserdata(L, conn);
    lua_setfield(L, -2, ("Object"));
    // Anchor the userdata inside the proxy table so its lifetime matches the
    // table; fresh proxies per getconnections() call avoid stale entries when
    // the engine recycles connection nodes.
    lua_pushvalue(L, -2);
    lua_setfield(L, -2, ("_UD"));

    // Snapshot the callback and thread so the proxy still exposes them after
    // the source event/connection has been destroyed.
    uintptr_t snapWeak = 0;
    lua_State* snapThread = nullptr;
    const auto weak_ref = get_weak_object_ptr(signalPtr);
    if (weak_ref)
    {
        lua_State* thread = get_connection_thread(weak_ref);
        if (!thread)
            thread = get_wait_thread(signalPtr);
        snapWeak = weak_ref;
        snapThread = thread;
        // A closure from another global_State must never be marshalled
        // into this VM's table: the _FN snapshot is only stored when the
        // handler thread shares L's global (same guard as _TH below).
        // Foreign handlers surface as ForeignState with a nil Function.
        bool sameGlobal = false;
        if (thread && lua_thread_looks_alive(thread))
        {
            global_State* threadGlobal = nullptr;
            signal_safe_read(&thread->global, &threadGlobal, sizeof(threadGlobal));
            sameGlobal = threadGlobal && L->global && threadGlobal == L->global;
        }
        if (sameGlobal && lua_checkstack(L, 2))
        {
            if (Closure* fn = get_connection_function(weak_ref))
            {
                if (fn->tt == LUA_TFUNCTION)
                {
                    luaC_threadbarrier(L);
                    setclvalue(L, L->top, fn);
                    incr_top(L);
                    lua_setfield(L, -2, ("_FN"));
                }
            }
        }
        if (thread && lua_thread_looks_alive(thread))
        {
            global_State* threadGlobal = nullptr;
            signal_safe_read(&thread->global, &threadGlobal, sizeof(threadGlobal));
            if (threadGlobal && L->global && threadGlobal == L->global && lua_checkstack(L, 2))
            {
                luaC_threadbarrier(L);
                setthvalue(L, L->top, thread);
                incr_top(L);
                lua_setfield(L, -2, ("_TH"));
            }
        }
    }

    lua_getfield(L, LUA_REGISTRYINDEX, ("connection_signal_object"));
    lua_setmetatable(L, -2);

    // Anchor the fresh proxy for reuse by later getconnections() calls
    // (validated by weak/thread/funcId/generation on hit). Gated by the same
    // A/B switch as the read path: while the cache is disabled, inserting
    // would only mint lua_refs that nothing ever serves.
    static constexpr bool kProxyCacheInsertEnabled = false;
    if (kProxyCacheInsertEnabled && snapWeak && snapThread)
    {
        std::int32_t snapFuncId = 0;
        if (signal_safe_read(reinterpret_cast<void*>(snapWeak + ConnOffsets::SlotWrapper::function_id), &snapFuncId,
                             sizeof(snapFuncId)) &&
            snapFuncId > 0)
        {
            lua_pushvalue(L, -1);
            const int tableRef = lua_ref(L, -1);
            lua_pop(L, 1);
            if (tableRef != LUA_NOREF)
            {
                std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
                if (g_proxy_cache.size() > kMaxProxyCacheEntries)
                {
                    for (auto it = g_proxy_cache.begin(); it != g_proxy_cache.end();)
                    {
                        if (it->second.global == L->global)
                        {
                            if (it->second.tableRef != LUA_NOREF && it->second.tableRef != LUA_REFNIL)
                                lua_unref(L, it->second.tableRef);
                            it = g_proxy_cache.erase(it);
                        }
                        else
                            ++it;
                    }
                }
                auto existing = g_proxy_cache.find(signalPtr);
                if (existing != g_proxy_cache.end() && existing->second.global == L->global &&
                    existing->second.tableRef != LUA_NOREF && existing->second.tableRef != LUA_REFNIL)
                    lua_unref(L, existing->second.tableRef);
                ProxyCacheEntry entry;
                entry.global = L->global;
                entry.weakObj = snapWeak;
                entry.thread = snapThread;
                entry.funcId = snapFuncId;
                entry.generation = Shared::StateGeneration.load(std::memory_order_acquire);
                entry.tableRef = tableRef;
                g_proxy_cache[signalPtr] = entry;
            }
        }
    }

    lua_remove(L, -2); // drop userdata, keep the proxy table

    return 1;
}

static int push_connection_mt_safe(lua_State* L, uintptr_t signalPtr)
{
    const int topBefore = lua_gettop(L);
    int (*const body)(lua_State*, uintptr_t) = push_connection_mt;
    __try
    {
        return body(L, signalPtr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        // A fault mid-push leaves partial values on the stack; restore the
        // top so callers' rawseti/table math stays aligned.
        lua_settop(L, topBefore);
        return 0;
    }
}

namespace Signals
{

uintptr_t GetSignalIdentity(lua_State* L, int index)
{
    if (!L || !lua_isuserdata(L, index))
        return 0;
    const size_t length = lua_objlen(L, index);
    if (length < sizeof(uintptr_t))
        return 0;
    uintptr_t userdata = reinterpret_cast<uintptr_t>(lua_touserdata(L, index));
    uintptr_t dummy = 0;
    if (!userdata || !signal_safe_read(reinterpret_cast<void*>(userdata), &dummy, sizeof(dummy)))
        return 0;

    uintptr_t signal = 0;
    if (length >= 24)
        signal_safe_read(reinterpret_cast<void*>(userdata + 16), &signal, sizeof(signal));

    if (!signal)
        signal_safe_read(reinterpret_cast<void*>(userdata), &signal, sizeof(signal));

    return signal;
}

void TrackConnection(lua_State* L, int signalIndex, uintptr_t conn_ptr, int funcRef)
{
    if (!L || !conn_ptr || funcRef <= 0)
        return;
    const uintptr_t identity = GetSignalIdentity(L, signalIndex);

    uintptr_t internal_conn = 0;
    if (!signal_safe_read(reinterpret_cast<const void*>(conn_ptr), &internal_conn, sizeof(internal_conn)) ||
        !internal_conn)
        return;

    lua_pushthread(L);
    const int threadRef = lua_ref(L, -1);
    lua_pop(L, 1);
    if (threadRef <= 0)
        return;

    TrackedConnection tc;
    tc.FunctionRef = funcRef;
    tc.ThreadRef = threadRef;
    tc.Generation = Shared::StateGeneration.load();
    tc.Internal = internal_conn;
    tc.Global = L->global;
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        TrackedConnectionsByConn[internal_conn] = tc;
        if (identity)
            TrackedConnectionsBySignal[identity].push_back(tc);
    }
}

static int tracked_fire_connection(lua_State* ls)
{
    if (lua_gettop(ls) >= 1 && lua_istable(ls, 1))
        lua_remove(ls, 1);

    const auto nargs = ls->top - ls->base;

    const uintptr_t internal = reinterpret_cast<uintptr_t>(lua_touserdata(ls, lua_upvalueindex(2)));
    bool retireOnce = false;
    if (internal)
    {
        connection_struct tmp{};
        tmp.connection = internal;
        tmp.IsValid = true;
        if (!con_enabled(&tmp))
            return 0;
        // Pending-Once (not already-fired): retire at dispatch below and
        // bypass pacing so the single allowed fire is never delayed/dropped.
        retireOnce = ConnectionIsOncePending(internal);
    }

    lua_pushvalue(ls, lua_upvalueindex(1));
    if (lua_isfunction(ls, -1))
    {
        const ULONGLONG fireDelayMs = retireOnce ? 0 : ReserveFireSlot(ls);
        if (fireDelayMs == kFireDropDelayMs)
        {
            lua_pop(ls, 1);
            return 0;
        }
        if (fireDelayMs == 0 && retireOnce)
        {
            connection_once_state(internal, true);
            connection_struct tmp{};
            tmp.connection = internal;
            tmp.IsValid = true;
            set_enabled(&tmp, 0);
        }
        if (fireDelayMs != 0)
        {
            ScheduleThrottledFire(ls, -1, 1, static_cast<int>(nargs), nullptr, fireDelayMs, internal);
            return 0;
        }
        if (!lua_checkstack(ls, 3))
        {
            lua_pop(ls, 1);
            return 0;
        }
        lua_State* co = lua_newthread(ls);
        if (!co)
        {
            lua_pop(ls, 1);
            return 0;
        }
        // Anchor the coroutine in the registry: a handler that yields must
        // stay reachable until the scheduler resumes it.
        const int anchorRef = lua_ref(ls, -1);
        lua_pop(ls, 1);
        lua_pushvalue(ls, -1);
        lua_xmove(ls, co, 1);
        for (int i = 1; i <= nargs; ++i)
            lua_pushvalue(ls, i);
        if (nargs > 0)
            lua_xmove(ls, co, static_cast<int>(nargs));

        const int resumeStatus = lua_resume(co, ls, static_cast<int>(nargs));
        if (resumeStatus != LUA_YIELD && anchorRef != LUA_NOREF && anchorRef != LUA_REFNIL)
            lua_unref(ls, anchorRef);
    }
    lua_pop(ls, 1);

    return 0;
}

static int tracked_defer_connection(lua_State* ls)
{
    if (lua_gettop(ls) >= 1 && lua_istable(ls, 1))
        lua_remove(ls, 1);

    const auto nargs = lua_gettop(ls);

    const uintptr_t internal = reinterpret_cast<uintptr_t>(lua_touserdata(ls, lua_upvalueindex(2)));
    if (internal)
    {
        connection_struct tmp{};
        tmp.connection = internal;
        tmp.IsValid = true;
        if (!con_enabled(&tmp))
            return 0;
    }

    lua_getglobal(ls, ("task"));
    if (!lua_istable(ls, -1))
    {
        lua_pop(ls, 1);
        return 0;
    }
    lua_rawgetfield(ls, -1, ("defer"));
    lua_remove(ls, -2);
    if (!lua_isfunction(ls, -1))
    {
        lua_pop(ls, 1);
        return 0;
    }

    lua_pushvalue(ls, lua_upvalueindex(1));
    if (!lua_isfunction(ls, -1))
    {
        lua_pop(ls, 1);
        return 0;
    }

    lua_insert(ls, 1);
    lua_insert(ls, 1);

    if (lua_pcall(ls, nargs + 1, 1, 0) != LUA_OK)
    {
        // error objects need not be strings; lua_tostring returns NULL for
        // tables/userdata and %s would fault on it. Format literal only.
        const char* err = lua_tostring(ls, -1);
        luaL_error(ls, "%s", err ? err : "Error in defer_connection");
    }

    return 1;
}

static int tracked_disable_connection(lua_State* ls)
{
    const uintptr_t internal = reinterpret_cast<uintptr_t>(lua_touserdata(ls, lua_upvalueindex(1)));
    if (!internal)
        return 0;

    connection_struct tmp{};
    tmp.connection = internal;
    tmp.IsValid = true;

    connection_is_disconnected(0);
    if (find_live_disabled_state(internal, nullptr))
        return 0;

    const auto weak_obj = get_weak_object_ptr(internal);
    lua_State* thread = weak_obj ? get_connection_thread(weak_obj) : nullptr;
    if (weak_obj && thread)
    {
        std::int32_t origFuncId = 0;
        if (signal_safe_read(reinterpret_cast<void*>(weak_obj + ConnOffsets::SlotWrapper::function_id), &origFuncId,
                             sizeof(origFuncId)) &&
            origFuncId > 0)
        {
            lua_pushcfunction(thread, conn_noop, ("Connection.DisabledNoop"));
            const std::int32_t noopFuncId = lua_ref(thread, -1);
            lua_pop(thread, 1);
            if (noopFuncId > 0 &&
                signal_safe_write(reinterpret_cast<void*>(weak_obj + ConnOffsets::SlotWrapper::function_id),
                                  &noopFuncId, sizeof(noopFuncId)))
            {
                { std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex); g_disabled_slot_funcs[internal] = {weak_obj, thread, origFuncId, noopFuncId, Shared::StateGeneration.load()}; }
                return 0;
            }
            if (noopFuncId > 0)
                lua_unref(thread, noopFuncId);
        }
    }

    set_enabled(&tmp, 0);
    return 0;
}

static int tracked_enable_connection(lua_State* ls)
{
    const uintptr_t internal = reinterpret_cast<uintptr_t>(lua_touserdata(ls, lua_upvalueindex(1)));
    if (!internal)
        return 0;

    connection_is_disconnected(0);
    if (find_live_disabled_state(internal, nullptr))
    {
        restore_disabled_slot(internal);
        return 0;
    }

    connection_struct tmp{};
    tmp.connection = internal;
    tmp.IsValid = true;
    set_enabled(&tmp, 1);
    return 0;
}

static int tracked_disconnect_connection(lua_State* ls)
{
    const uintptr_t internal = reinterpret_cast<uintptr_t>(lua_touserdata(ls, lua_upvalueindex(1)));
    if (!internal)
        return 0;

    connection_is_disconnected(0);
    restore_disabled_slot(internal);
    {
        connection_struct tmp{};
        tmp.connection = internal;
        tmp.IsValid = true;
        set_enabled(&tmp, 0);
    }
    mark_connection_disconnected(internal);

    std::unordered_set<int> refsToUnref;
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        auto existing = Signals::TrackedConnectionsByConn.find(internal);
        if (existing != Signals::TrackedConnectionsByConn.end())
        {
            if (existing->second.Global == ls->global &&
                existing->second.Generation == Shared::StateGeneration.load())
            {
                if (existing->second.FunctionRef > 0)
                    refsToUnref.insert(existing->second.FunctionRef);
                if (existing->second.ThreadRef > 0)
                    refsToUnref.insert(existing->second.ThreadRef);
            }
            Signals::TrackedConnectionsByConn.erase(existing);
        }
        for (auto& entry : Signals::TrackedConnectionsBySignal)
        {
            auto& vec = entry.second;
            for (auto it = vec.begin(); it != vec.end();)
            {
                if (it->Internal == internal)
                {
                    if (it->Generation == Shared::StateGeneration.load() && it->Global == ls->global)
                    {
                        if (it->FunctionRef > 0)
                            refsToUnref.insert(it->FunctionRef);
                        if (it->ThreadRef > 0)
                            refsToUnref.insert(it->ThreadRef);
                    }
                    it = vec.erase(it);
                }
                else
                    ++it;
            }
        }
    }
    for (const int refToUnref : refsToUnref)
        lua_unref(ls, refToUnref);

    int unrefId = LUA_NOREF;
    {
        std::lock_guard<std::mutex> lk(g_connection_cache_mutex);
        const auto cached = g_connection_cache.find({ls->global, internal});
        if (cached != g_connection_cache.end())
        {
            if (cached->second.generation == Shared::StateGeneration.load() && cached->second.ref > 0)
                unrefId = cached->second.ref;
            g_connection_cache.erase(cached);
        }
    }
    if (unrefId > 0)
        lua_unref(ls, unrefId);
    return 0;
}

void PushTrackedConnections(lua_State* L, int signalIndex)
{
    const uintptr_t identity = GetSignalIdentity(L, signalIndex);
    const uint64_t generation = Shared::StateGeneration.load();
    lua_newtable(L);
    int outputIndex = 1;

    std::vector<TrackedConnection> snapshot;
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        const auto found = TrackedConnectionsBySignal.find(identity);
        if (found != TrackedConnectionsBySignal.end())
            snapshot = found->second;
    }
    const auto pushRefOrNil = [L](int ref)
    {
        if (ref > 0)
            lua_getref(L, ref);
        else
            lua_pushnil(L);
    };
    for (const TrackedConnection& connection : snapshot)
    {
        if (connection.Generation != generation || connection.Global != L->global)
            continue;
        if (connection_is_disconnected(connection.Internal))
            continue;

        lua_newtable(L);
        {
            connection_struct tmp{};
            tmp.connection = connection.Internal;
            tmp.IsValid = connection.Internal != 0;
            lua_pushboolean(L, connection.Internal != 0 && con_enabled(&tmp));
        }
        lua_setfield(L, -2, ("Enabled"));
        lua_pushboolean(L, false);
        lua_setfield(L, -2, ("ForeignState"));
        lua_pushboolean(L, true);
        lua_setfield(L, -2, ("LuaConnection"));

        pushRefOrNil(connection.FunctionRef);
        lua_setfield(L, -2, ("Function"));
        pushRefOrNil(connection.ThreadRef);
        lua_setfield(L, -2, ("Thread"));

        pushRefOrNil(connection.FunctionRef);
        lua_pushlightuserdata(L, reinterpret_cast<void*>(connection.Internal));
        lua_pushcclosure(L, tracked_fire_connection, ("Connection.Fire"), 2);
        lua_setfield(L, -2, ("Fire"));
        pushRefOrNil(connection.FunctionRef);
        lua_pushlightuserdata(L, reinterpret_cast<void*>(connection.Internal));
        lua_pushcclosure(L, tracked_defer_connection, ("Connection.Defer"), 2);
        lua_setfield(L, -2, ("Defer"));

        lua_pushlightuserdata(L, reinterpret_cast<void*>(connection.Internal));
        lua_pushcclosure(L, tracked_disable_connection, ("Connection.Disable"), 1);
        lua_setfield(L, -2, ("Disable"));
        lua_pushlightuserdata(L, reinterpret_cast<void*>(connection.Internal));
        lua_pushcclosure(L, tracked_enable_connection, ("Connection.Enable"), 1);
        lua_setfield(L, -2, ("Enable"));
        lua_pushlightuserdata(L, reinterpret_cast<void*>(connection.Internal));
        lua_pushcclosure(L, tracked_disconnect_connection, ("Connection.Disconnect"), 1);
        lua_setfield(L, -2, ("Disconnect"));

        lua_rawseti(L, -2, outputIndex++);
    }
}

void checkIsA(lua_State* L, const char* idk)
{
    lua_getfield(L, 1, ("IsA"));
    lua_pushvalue(L, 1);
    lua_pushstring(L, idk);
    lua_call(L, 2, 1);
}

int fireproximityprompt(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);

    lua_getglobal(L, ("typeof"));
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);
    // typeof is script-controlled: nil / no return value -> nullptr.
    size_t typeLength = 0;
    const char* type_name = lua_tolstring(L, -1, &typeLength);
    const bool inst = type_name && typeLength == 8 && memcmp(type_name, "Instance", 8) == 0;
    lua_pop(L, 1);

    if (!inst)
        luaL_argerror(L, 1, ("Expected an Instance"));

    lua_getfield(L, 1, ("IsA"));
    lua_pushvalue(L, 1);
    lua_pushstring(L, ("ProximityPrompt"));
    lua_call(L, 2, 1);
    const bool expected = lua_toboolean(L, -1);
    lua_pop(L, 1);

    if (!expected)
        luaL_argerror(L, 1, ("Expected a ProximityPrompt"));

    if (lua_objlen(L, 1) < sizeof(std::uintptr_t))
        luaL_argerror(L, 1, ("Expected a ProximityPrompt"));
    std::uintptr_t promptInstance = 0;
    memcpy(&promptInstance, lua_touserdata(L, 1), sizeof(promptInstance));
    if (!promptInstance || !IsPtrValid(promptInstance))
        return 0;
    Roblox::FireProximityPrompt(promptInstance);
    return 0;
}

int fireclickdetector(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    const char* tn = luaL_typename(L, 1);
    if (!tn || strcmp(tn, "Instance") != 0)
        luaL_argerror(L, 1, ("Expected an Instance"));

    lua_getfield(L, 1, ("IsA"));
    lua_pushvalue(L, 1);
    lua_pushstring(L, ("ClickDetector"));
    lua_call(L, 2, 1);
    const bool isDetector = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    if (!isDetector)
        luaL_argerror(L, 1, ("Expected a ClickDetector"));

    // Default distance 0 fires regardless of how far the player is; pinning
    // the default to MaxActivationDistance capped the event to the detector's
    // radius and broke far-away/debUNC fixtures. Do not reintroduce it.
    lua_Number FireDistance = luaL_optnumber(L, 2, 0);
    if (!std::isfinite(FireDistance))
        FireDistance = 0;
    else if (FireDistance > static_cast<lua_Number>(FLT_MAX))
        FireDistance = static_cast<lua_Number>(FLT_MAX);
    else if (FireDistance < -static_cast<lua_Number>(FLT_MAX))
        FireDistance = -static_cast<lua_Number>(FLT_MAX);
    size_t eventNameLength = 0;
    const char* EventName = luaL_optlstring(L, 3, ("MouseClick"), &eventNameLength);
    const auto eventIs = [EventName, eventNameLength](const char* literal) -> bool
    {
        const size_t literalLength = strlen(literal);
        return eventNameLength == literalLength && memcmp(EventName, literal, literalLength) == 0;
    };

    lua_getglobal(L, ("game"));
    lua_getfield(L, -1, ("GetService"));
    lua_insert(L, -2);
    lua_pushstring(L, ("Players"));
    if (lua_pcall(L, 2, 1, 0) != LUA_OK || !lua_isuserdata(L, -1))
        luaL_error(L, ("Failed to get Players service"));
    lua_getfield(L, -1, ("LocalPlayer"));
    if (!lua_isuserdata(L, -1))
        luaL_error(L, ("LocalPlayer is unavailable"));

    if (lua_objlen(L, 1) < sizeof(void*) || lua_objlen(L, -1) < sizeof(void*))
        luaL_error(L, ("Expected an Instance"));
    void* detector = nullptr;
    void* player = nullptr;
    memcpy(&detector, lua_touserdata(L, 1), sizeof(detector));
    memcpy(&player, lua_touserdata(L, -1), sizeof(player));
    if (!detector || !player || !IsPtrValid(detector) || !IsPtrValid(player))
        return 0;

    if (eventIs("MouseClick"))
    {
        Roblox::FireMouseClick(detector, static_cast<float>(FireDistance), player);
    }
    else if (eventIs("RightMouseClick"))
    {
        Roblox::FireRightMouseClick(detector, static_cast<float>(FireDistance), player);
    }
    else if (eventIs("MouseHoverEnter"))
    {
        Roblox::FireMouseHover(detector, player);
    }
    else if (eventIs("MouseHoverLeave"))
    {
        Roblox::FireMouseHoverLeave(detector, player);
    }
    else
    {
        luaL_argerror(L, 3, ("Invalid ClickDetector event name"));
    }

    return 0;
}

struct WalkResult
{
    uintptr_t connections[256];
    int count;
};

static WalkResult walk_connections_safe(uintptr_t sentinelBase)
{
    WalkResult result = {};
    result.count = 0;
    uintptr_t regionBase = 0;
    uintptr_t regionEnd = 0;
    __try
    {
        uintptr_t cur = *reinterpret_cast<uintptr_t*>(sentinelBase + ConnOffsets::Connection::next);
        while (cur && cur != sentinelBase && result.count < 256)
        {
            if (cur < regionBase || cur + ConnOffsets::Connection::next + sizeof(uintptr_t) > regionEnd)
            {
                MEMORY_BASIC_INFORMATION info{};
                if (!VirtualQuery(reinterpret_cast<void*>(cur), &info, sizeof(info)) || info.State != MEM_COMMIT ||
                    (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
                    break;
                regionBase = reinterpret_cast<uintptr_t>(info.BaseAddress);
                regionEnd = regionBase + info.RegionSize;
                if (cur + ConnOffsets::Connection::next + sizeof(uintptr_t) > regionEnd)
                    break;
            }

            result.connections[result.count++] = cur;
            cur = *reinterpret_cast<uintptr_t*>(cur + ConnOffsets::Connection::next);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return result;
}

static uintptr_t resolve_signal_base(uintptr_t ud, int kind)
{
    uintptr_t a = 0, b = 0;
    switch (kind)
    {
    case 0:
        signal_safe_read(reinterpret_cast<void*>(ud), &a, sizeof(a));
        return a;
    case 1:
        signal_safe_read(reinterpret_cast<void*>(ud + 0x10), &a, sizeof(a));
        return a;
    case 2:
        signal_safe_read(reinterpret_cast<void*>(ud + 0x18), &a, sizeof(a));
        return a;
    case 3:
        signal_safe_read(reinterpret_cast<void*>(ud + 0x08), &a, sizeof(a));
        return a;
    case 4:
        signal_safe_read(reinterpret_cast<void*>(ud + 0x10), &a, sizeof(a));
        if (a)
            signal_safe_read(reinterpret_cast<void*>(a), &b, sizeof(b));
        return b;
    case 5:
        signal_safe_read(reinterpret_cast<void*>(ud), &a, sizeof(a));
        if (a)
            signal_safe_read(reinterpret_cast<void*>(a + 0x08), &b, sizeof(b));
        return b;
    case 6:
        signal_safe_read(reinterpret_cast<void*>(ud), &a, sizeof(a));
        if (a)
            signal_safe_read(reinterpret_cast<void*>(a + 0x10), &b, sizeof(b));
        return b;
    case 7:
        signal_safe_read(reinterpret_cast<void*>(ud + 0x10), &a, sizeof(a));
        if (a)
            signal_safe_read(reinterpret_cast<void*>(a + 0x08), &b, sizeof(b));
        return b;
    case 8:
        signal_safe_read(reinterpret_cast<void*>(ud + 0x10), &a, sizeof(a));
        if (a)
            signal_safe_read(reinterpret_cast<void*>(a + 0x10), &b, sizeof(b));
        return b;
    }
    return 0;
}

static WalkResult walk_connections_fast(uintptr_t head)
{
    WalkResult result = {};
    result.count = 0;
    uintptr_t regionBase = 0;
    uintptr_t regionEnd = 0;
    __try
    {
        uintptr_t cur = head;
        while (cur && result.count < 256)
        {
            if (result.count > 0 && cur == head)
                break; // circular list wrapped back to the head
            if (cur < regionBase || cur + ConnOffsets::Connection::next + sizeof(uintptr_t) > regionEnd)
            {
                MEMORY_BASIC_INFORMATION mbi{};
                if (!VirtualQuery(reinterpret_cast<void*>(cur), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
                    (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
                    break;
                regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
                regionEnd = regionBase + mbi.RegionSize;
                if (cur + ConnOffsets::Connection::next + sizeof(uintptr_t) > regionEnd)
                    break;
            }
            result.connections[result.count++] = cur;
            cur = *reinterpret_cast<uintptr_t*>(cur + ConnOffsets::Connection::next);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return result;
}

struct SignalHeadLocation
{
    int baseKind = -1;
    uintptr_t offset = 0;
    int attempts = 0;
    bool valid = false;
};
static const int kSignalBaseKinds = 9;
static const int kMaxCalibrationAttempts = 4;
inline SignalHeadLocation g_signalHead;

struct HeadCandidate
{
    int kind;
    uintptr_t offset;
};

static int collect_head_candidates(uintptr_t ud, uintptr_t sentinelBase, HeadCandidate* out, int maxOut)
{
    int count = 0;
    for (int kind = 0; kind < kSignalBaseKinds && count < maxOut; kind++)
    {
        const uintptr_t base = resolve_signal_base(ud, kind);
        if (!base)
            continue;
        for (uintptr_t off = 0; off < 0x200 && count < maxOut; off += sizeof(uintptr_t))
        {
            uintptr_t value = 0;
            if (!signal_safe_read(reinterpret_cast<void*>(base + off), &value, sizeof(value)))
                break;
            if (value == sentinelBase)
                out[count++] = {kind, off};
        }
    }
    return count;
}

static void finalize_head_calibration(uintptr_t ud, const HeadCandidate* candidates, int candidateCount,
                                      uintptr_t prevHead, int walkedCount)
{
    int verified = 0;
    int verifiedKind = -1;
    uintptr_t verifiedOffset = 0;
    for (int i = 0; i < candidateCount; i++)
    {
        const uintptr_t base = resolve_signal_base(ud, candidates[i].kind);
        if (!base)
            continue;
        uintptr_t slot = 0;
        if (!signal_safe_read(reinterpret_cast<void*>(base + candidates[i].offset), &slot, sizeof(slot)))
            continue;
        if (slot != prevHead)
            continue;
        if (walk_connections_fast(slot).count != walkedCount)
            continue;
        verified++;
        verifiedKind = candidates[i].kind;
        verifiedOffset = candidates[i].offset;
    }
    if (verified == 1)
    {
        g_signalHead.baseKind = verifiedKind;
        g_signalHead.offset = verifiedOffset;
        g_signalHead.valid = true;
    }
}

// SEH-safe walker: only POD types inside __try
struct SehWalkOutput
{
    WalkResult walked;
    bool ok;
};

static __declspec(noinline) SehWalkOutput seh_walk_fast(lua_State* L)
{
    SehWalkOutput out{};
    out.ok = false;
    __try
    {
        if (g_signalHead.valid)
        {
            const uintptr_t ud = reinterpret_cast<uintptr_t>(lua_touserdata(L, 1));
            const uintptr_t base = resolve_signal_base(ud, g_signalHead.baseKind);
            uintptr_t head = 0;
            if (base && signal_safe_read(reinterpret_cast<void*>(base + g_signalHead.offset), &head, sizeof(head)) &&
                (!head || IsPtrValid(head)))
            {
                out.walked = walk_connections_fast(head);
                out.ok = true;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        out.ok = false;
    }
    return out;
}

static __declspec(noinline) SehWalkOutput seh_walk_safe(lua_State* L, uintptr_t sentinelUD)
{
    SehWalkOutput out{};
    out.ok = false;
    __try
    {
        std::uintptr_t sentinelBase = 0;
        signal_safe_read(reinterpret_cast<const void*>(sentinelUD), &sentinelBase, sizeof(sentinelBase));
        if (sentinelBase && IsPtrValid(sentinelBase))
        {
            out.walked = walk_connections_safe(sentinelBase);
            out.ok = true;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        out.ok = false;
    }
    return out;
}

// Calls obj:Disconnect() when the field is callable, leaving the stack as it
// found it. Every sentinel exit path uses this so a no-op stub connection is
// not left registered on the signal each time getconnections runs.
static void disconnect_connection_value(lua_State* L, int index)
{
    index = lua_absindex(L, index);
    const int valueType = lua_type(L, index);
    if (valueType != LUA_TTABLE && valueType != LUA_TUSERDATA)
        return;
    lua_getfield(L, index, ("Disconnect"));
    if (lua_isfunction(L, -1))
    {
        lua_pushvalue(L, index);
        if (lua_pcall(L, 1, 0, 0) != LUA_OK)
            lua_pop(L, 1);
    }
    else
    {
        lua_pop(L, 1);
    }
}

int getconnectionsV2(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);

    const char* typeName = luaL_typename(L, 1);
    if (strcmp(typeName, ("RBXScriptSignal")) != 0)
        luaL_typeerror(L, 1, ("RBXScriptSignal"));

    g_slot_sweep_failed.clear();

    const uint64_t generation = Shared::StateGeneration.load();

    SehWalkOutput walkResult = seh_walk_fast(L);
    // A calibrated head from a different signal shape can walk a wrong
    // (empty) list for this signal: an ok-but-empty fast walk falls through
    // to the sentinel walk instead of trusting the empty result.
    const bool fastEmptyWrongShape = walkResult.ok && walkResult.walked.count == 0;

    if (!walkResult.ok || fastEmptyWrongShape)
    {
        lua_getfield(L, 1, ("Connect"));
        lua_pushvalue(L, 1);
        lua_pushcfunction(L, conn_noop, ("getconn_stub"));

        if (lua_pcall(L, 2, 1, 0) != 0)
        {
            lua_pop(L, 1);
            lua_newtable(L);
            return 1;
        }

        const auto sentinelUD = lua_touserdata(L, -1);
        if (!sentinelUD)
        {
            lua_pop(L, 1);
            PushTrackedConnections(L, 1);
            return 1;
        }

        SehWalkOutput safeResult = seh_walk_safe(L, reinterpret_cast<uintptr_t>(sentinelUD));
        if (!safeResult.ok)
        {
            lua_getfield(L, -1, ("Disconnect"));
            lua_insert(L, -2);
            lua_pcall(L, 1, 0, 0);
            PushTrackedConnections(L, 1);
            return 1;
        }
        walkResult = safeResult;
        if (fastEmptyWrongShape && walkResult.walked.count > 0)
            g_signalHead.valid = false; // calibrated head does not apply to this signal shape

        const bool canCalibrate = !g_signalHead.valid && g_signalHead.attempts < kMaxCalibrationAttempts;
        uintptr_t prevHead = 0;
        HeadCandidate candidates[16];
        int candidateCount = 0;

        std::uintptr_t sentinelBase = 0;
        signal_safe_read(sentinelUD, &sentinelBase, sizeof(sentinelBase));

        if (canCalibrate && sentinelBase)
        {
            g_signalHead.attempts++;
            signal_safe_read(reinterpret_cast<void*>(sentinelBase + ConnOffsets::Connection::next), &prevHead,
                             sizeof(prevHead));
            candidateCount = collect_head_candidates(reinterpret_cast<uintptr_t>(lua_touserdata(L, 1)), sentinelBase,
                                                     candidates, 16);
        }

        lua_getfield(L, -1, ("Disconnect"));
        lua_insert(L, -2);
        lua_pcall(L, 1, 0, 0);

        if (canCalibrate && candidateCount > 0)
        {
            finalize_head_calibration(reinterpret_cast<uintptr_t>(lua_touserdata(L, 1)), candidates, candidateCount,
                                      prevHead, walkResult.walked.count);
        }
    }

    lua_createtable(L, walkResult.walked.count, 0);
    int count = 1;
    std::unordered_set<std::uintptr_t> seenConnections;

    for (int i = 0; i < walkResult.walked.count; i++)
    {
        const uintptr_t signal = walkResult.walked.connections[i];
        if (!seenConnections.insert(signal).second)
            continue; // walk listed this connection twice: push it once
        if (connection_once_state(signal))
            continue;
        if (connection_is_disconnected(signal))
            continue;

        if (!push_connection_mt_safe(L, signal))
            continue;

        const auto tracked = TrackedConnectionsByConn.find(signal);
        if (tracked != TrackedConnectionsByConn.end() && tracked->second.Generation == generation)
        {
            lua_pushnumber(L, tracked->second.FunctionRef);
            lua_rawsetfield(L, -2, ("_TFR"));
            lua_pushnumber(L, tracked->second.ThreadRef);
            lua_rawsetfield(L, -2, ("_TTR"));
        }

        lua_rawseti(L, -2, count++);
    }

    if (count == 1)
    {
        lua_pop(L, 1);
        PushTrackedConnections(L, 1);
    }

    return 1;
}

int getconnections(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    if (strcmp(luaL_typename(L, 1), ("RBXScriptSignal")) != 0)
        luaL_typeerror(L, 1, ("RBXScriptSignal"));

    { std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex); g_slot_sweep_failed.clear(); }

    const uint64_t generation = Shared::StateGeneration.load();

    lua_getfield(L, 1, ("Connect"));
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        luaL_error(L, ("Signal does not have 'Connect' method"));
    }

    lua_pushvalue(L, 1);
    lua_pushcfunction(L, conn_noop, ("getconnections_sentinel"));
    if (lua_pcall(L, 2, 1, 0) != LUA_OK)
    {
        const char* err = lua_tostring(L, -1);
        luaL_error(L, ("%s"), err ? err : ("Connect failed"));
    }

    void* ud = lua_touserdata(L, -1);
    if (!ud)
    {
        // Disconnect the stub before raising so the early exit does not leave
        // a no-op handler sitting on the signal.
        disconnect_connection_value(L, -1);
        lua_pop(L, 1);
        luaL_error(L, ("Connect did not return a valid connection object"));
    }

    uintptr_t sentinel = 0;
    if (lua_type(L, -1) == LUA_TLIGHTUSERDATA)
        sentinel = reinterpret_cast<uintptr_t>(ud);
    else if (lua_objlen(L, -1) >= sizeof(sentinel) && ud)
        signal_safe_read(ud, &sentinel, sizeof(sentinel));

    if (!sentinel)
    {
        lua_getfield(L, -1, ("Disconnect"));
        if (lua_isfunction(L, -1))
        {
            lua_pushvalue(L, -2);
            lua_pcall(L, 1, 0, 0);
        }
        else
        {
            lua_pop(L, 2);
        }
        lua_newtable(L);
        return 1;
    }

    WalkResult walked = walk_connections_safe(sentinel);

    lua_getfield(L, -1, ("Disconnect"));
    if (lua_isfunction(L, -1))
    {
        lua_insert(L, -2);
        if (lua_pcall(L, 1, 0, 0) != LUA_OK)
            lua_pop(L, 1);
    }
    else
    {
        lua_pop(L, 2);
    }

    lua_createtable(L, walked.count, 0);
    int index = 1;
    uintptr_t seenNodes[256];
    int seenNodeCount = 0;
    for (int i = 0; i < walked.count; ++i)
    {
        const uintptr_t node = walked.connections[i];
        if (!node)
            continue;
        bool duplicate = false;
        for (int s = 0; s < seenNodeCount; ++s)
        {
            if (seenNodes[s] == node)
            {
                duplicate = true;
                break;
            }
        }
        if (duplicate)
            continue;
        seenNodes[seenNodeCount++] = node;

        if (!push_connection_mt_safe(L, node))
            continue;

        lua_rawseti(L, -2, index++);
    }

    return 1;
}

struct CrossStateCopy
{
    std::unordered_map<const void*, int> tableRefs;
    std::vector<int> refs;
};

static bool copy_signal_value(lua_State* from, int index, lua_State* to, CrossStateCopy& copy, int depth = 0)
{
    index = lua_absindex(from, index);
    // Contract: true leaves exactly one value on `to`; false leaves nothing
    // pushed. Callers keep argument/table layouts aligned on failure.
    if (!lua_checkstack(to, 8))
        return false;

    switch (lua_type(from, index))
    {
    case LUA_TNIL:
        lua_pushnil(to);
        return true;
    case LUA_TBOOLEAN:
        lua_pushboolean(to, lua_toboolean(from, index));
        return true;
    case LUA_TNUMBER:
        lua_pushnumber(to, lua_tonumber(from, index));
        return true;
    case LUA_TINTEGER:
        lua_pushinteger(to, lua_tointeger(from, index));
        return true;
    case LUA_TVECTOR:
    {
        const float* value = lua_tovector(from, index);
#if LUA_VECTOR_SIZE == 4
        lua_pushvector(to, value[0], value[1], value[2], value[3]);
#else
        lua_pushvector(to, value[0], value[1], value[2]);
#endif
        return true;
    }
    case LUA_TSTRING:
    {
        size_t length = 0;
        const char* value = lua_tolstring(from, index, &length);
        lua_pushlstring(to, value, length);
        return true;
    }
    case LUA_TBUFFER:
    {
        size_t length = 0;
        const void* value = lua_tobuffer(from, index, &length);
        void* result = lua_newbuffer(to, length);
        if (length)
            memcpy(result, value, length);
        return true;
    }
    case LUA_TUSERDATA:
        if (strcmp(luaL_typename(from, index), ("Instance")) == 0)
        {
            if (lua_objlen(from, index) < sizeof(void*))
                return false;
            const int destinationTop = lua_gettop(to);
            Roblox::PushInstance(to, lua_touserdata(from, index));
            if (lua_gettop(to) != destinationTop + 1 || lua_isnil(to, -1))
            {
                lua_settop(to, destinationTop);
                return false;
            }
            return true;
        }
        return false;
    case LUA_TTABLE:
    {
        if (depth >= 32)
            return false;

        const void* identity = lua_topointer(from, index);
        const auto existing = copy.tableRefs.find(identity);
        if (existing != copy.tableRefs.end())
        {
            lua_getref(to, existing->second);
            return true;
        }

        lua_newtable(to);
        const int ref = lua_ref(to, -1);
        copy.tableRefs.emplace(identity, ref);
        copy.refs.push_back(ref);
        lua_rawgeti(to, LUA_REGISTRYINDEX, ref);
        const int destination = lua_gettop(to);

        lua_pushnil(from);
        while (lua_next(from, index) != 0)
        {
            const int valueIndex = lua_gettop(from);
            const int keyIndex = valueIndex - 1;
            // Unsupported keys (functions, threads, non-Instance userdata,
            // tables past the depth cap) fail to copy. lua_settable would
            // raise an unprotected "table index is nil/NaN" error; skip them.
            const bool keyOk = copy_signal_value(from, keyIndex, to, copy, depth + 1);
            if (!keyOk)
            {
                lua_pop(from, 1);
                continue;
            }
            const bool badNumberKey =
                lua_type(to, -1) == LUA_TNUMBER && lua_tonumber(to, -1) != lua_tonumber(to, -1);
            if (lua_isnil(to, -1) || badNumberKey)
            {
                lua_pop(to, 1);
                lua_pop(from, 1);
                continue;
            }
            const bool valueOk = copy_signal_value(from, valueIndex, to, copy, depth + 1);
            if (!valueOk)
            {
                lua_pop(to, 1);
                lua_pop(from, 1);
                continue;
            }
            lua_settable(to, destination);
            lua_pop(from, 1);
        }
        lua_pop(to, 1);
        return true;
    }
    default:
        return false;
    }
}

static void release_cross_state_refs(lua_State* state, CrossStateCopy& copy)
{
    for (const int ref : copy.refs)
        lua_unref(state, ref);
}

static bool is_foreign_state(lua_State* source, lua_State* target)
{
    if (!source || !target)
        return false;

    global_State* sourceGlobal = nullptr;
    global_State* targetGlobal = nullptr;
    return signal_safe_read(&source->global, &sourceGlobal, sizeof(sourceGlobal)) &&
           signal_safe_read(&target->global, &targetGlobal, sizeof(targetGlobal)) && sourceGlobal && targetGlobal &&
           sourceGlobal != targetGlobal;
}

static bool fire_foreign_function(lua_State* source, lua_State* owner, Closure* function, int firstArg, int argCount)
{
    if (!owner || !function || function->tt != LUA_TFUNCTION || !lua_checkstack(owner, 2))
        return false;

    const int ownerTop = lua_gettop(owner);
    lua_State* callback = lua_newthread(owner);
    if (!callback)
        return false;
    // Registry anchor: owner top is restored below, and a handler that yields
    // must stay reachable until the scheduler resumes it.
    const int anchorRef = lua_ref(owner, -1);
    lua_pop(owner, 1);
    lua_settop(owner, ownerTop);

    if (argCount < 0 || !lua_checkstack(callback, argCount + 2))
    {
        if (anchorRef != LUA_NOREF && anchorRef != LUA_REFNIL)
            lua_unref(owner, anchorRef);
        return false;
    }

    luaC_threadbarrier(callback);
    setclvalue(callback, callback->top, function);
    incr_top(callback);

    CrossStateCopy copy;
    for (int i = 0; i < argCount; ++i)
    {
        if (!copy_signal_value(source, firstArg + i, callback, copy))
            lua_pushnil(callback);
    }

    const int status = lua_resume(callback, owner, argCount);
    if (status != LUA_OK && status != LUA_YIELD)
    {
        const char* error = lua_tostring(callback, -1);
        Roblox::Print(3, ("Foreign signal callback error: %s"), error ? error : ("unknown error"));
    }

    release_cross_state_refs(callback, copy);
    if (status != LUA_YIELD && anchorRef != LUA_NOREF && anchorRef != LUA_REFNIL)
        lua_unref(owner, anchorRef);
    lua_settop(owner, ownerTop);
    return status == LUA_OK || status == LUA_YIELD;
}

static bool resume_foreign_wait(lua_State* source, lua_State* waiting, int firstArg, int argCount)
{
    if (!waiting || lua_status(waiting) != LUA_YIELD)
        return false;

    if (argCount < 0 || waiting->top < waiting->base || !lua_checkstack(waiting, argCount + 2))
        return false;

    global_State* waitingGlobal = nullptr;
    if (!signal_safe_read(&waiting->global, &waitingGlobal, sizeof(waitingGlobal)) || !waitingGlobal)
        return false;

    CrossStateCopy copy;
    for (int i = 0; i < argCount; ++i)
    {
        if (!copy_signal_value(source, firstArg + i, waiting, copy))
            lua_pushnil(waiting);
    }

    if (waiting->top < waiting->base || waiting->top - waiting->base < argCount)
    {
        release_cross_state_refs(waiting, copy);
        return false;
    }

    lua_State* parent = waitingGlobal->mainthread;
    if (!parent || parent->global != waitingGlobal)
    {
        release_cross_state_refs(waiting, copy);
        return false;
    }

    const int status = lua_resume(waiting, parent, argCount);
    if (status != LUA_OK && status != LUA_YIELD)
    {
        const char* error = lua_tostring(waiting, -1);
        Roblox::Print(3, ("Foreign signal wait error: %s"), error ? error : ("unknown error"));
        lua_pop(waiting, 1);
    }

    release_cross_state_refs(waiting, copy);
    return status == LUA_OK || status == LUA_YIELD;
}

static int firesignal_impl(lua_State* L, bool respectEnabled)
{
    struct ForceSyncFireGuard
    {
        ForceSyncFireGuard() { ++g_forceSyncFireDepth; }
        ~ForceSyncFireGuard() { --g_forceSyncFireDepth; }
    } forceSyncGuard;

    luaL_checktype(L, 1, LUA_TUSERDATA);
    if (strcmp(luaL_typename(L, 1), ("RBXScriptSignal")) != 0)
        luaL_typeerror(L, 1, ("RBXScriptSignal"));

    const int argCount = lua_gettop(L);

    getconnections(L);
    const int conns_idx = lua_gettop(L);

    if (!lua_istable(L, conns_idx))
    {
        lua_pop(L, 1);
        return 0;
    }

    int fired = 0;
    lua_pushnil(L);
    while (lua_next(L, conns_idx))
    {
        auto* con = lua_istable(L, -1) ? get_con_from_table(L, -1) : nullptr;
        if (respectEnabled && con && con->connection && !con_enabled(con))
        {
            lua_pop(L, 1);
            continue;
        }
        if (con && con->connection)
        {
            lua_State* waiting = get_wait_thread(con->connection);
            if (waiting && waiting != L && lua_status(waiting) == LUA_YIELD)
            {
                set_enabled(con, 0);
                con->IsValid = false;

                bool resumed = false;
                if (is_foreign_state(L, waiting))
                {
                    resumed = resume_foreign_wait(L, waiting, 2, argCount - 1);
                }
                else
                {
                    if (lua_checkstack(L, argCount + 4))
                    {
                        luaC_threadbarrier(L);
                        setthvalue(L, L->top, waiting);
                        incr_top(L);
                        spawn_signal_callback(L, -1, 2, argCount - 1);
                        lua_pop(L, 1);
                        resumed = true;
                    }
                }

                if (resumed)
                {
                    {}
                    fired++;
                }
                lua_pop(L, 1);
                continue;
            }

            const uintptr_t weakRef = get_weak_object_ptr(con->connection);
            lua_State* owner = weakRef ? get_connection_thread(weakRef) : nullptr;
            Closure* function = weakRef ? get_connection_function(weakRef) : nullptr;

            if (owner && function && is_foreign_state(L, owner))
            {
                if (fire_foreign_function(L, owner, function, 2, argCount - 1))
                {
                    {}
                    fired++;
                }
                lua_pop(L, 1);
                continue;
            }
        }

        lua_getfield(L, -1, ("Function"));
        bool hasFunction = !lua_isnil(L, -1) && lua_isfunction(L, -1);
        lua_pop(L, 1);

        if (hasFunction)
        {
            lua_getfield(L, -1, ("Fire"));
            if (lua_isfunction(L, -1))
            {
                lua_pushvalue(L, -2);
                for (int i = 2; i <= argCount; i++)
                    lua_pushvalue(L, i);
                if (lua_pcall(L, argCount, 0, 0) == LUA_OK)
                    fired++;
                else
                    lua_pop(L, 1);
            }
            else
            {
                lua_pop(L, 1);
            }
        }
        else
        {
            lua_getfield(L, -1, ("Thread"));
            if (lua_isthread(L, -1))
            {
                lua_State* co = lua_tothread(L, -1);
                // Thread is a table field scripts can write: only resume the
                // engine's real waiting coroutine for this connection.
                lua_State* expected = (con && con->connection) ? get_wait_thread(con->connection) : nullptr;
                if (co && expected && co == expected && co != L && co->global == L->global &&
                    lua_status(co) == LUA_YIELD && lua_checkstack(L, argCount + 2) &&
                    lua_checkstack(co, argCount + 2))
                {
                    for (int i = 2; i <= argCount; i++)
                    {
                        lua_pushvalue(L, i);
                        lua_xmove(L, co, 1);
                    }
                    const int resumeStatus = lua_resume(co, L, argCount - 1);
                    if (resumeStatus == LUA_OK || resumeStatus == LUA_YIELD)
                    {
                        fired++;
                    }
                    else
                    {
                        const char* error = lua_tostring(co, -1);
                        Roblox::Print(3, ("signal thread resume error: %s"), error ? error : ("unknown error"));
                        lua_pop(co, 1);
                    }
                }
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }

    lua_pop(L, 1);
    return 0;
}

int firesignal(lua_State* L)
{
    return firesignal_impl(L, true);
}

int getconnection(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);
    const int index = luaL_checkinteger(L, 2);
    if (index < 1)
    {
        lua_pushnil(L);
        return 1;
    }

    getconnections(L);
    lua_rawgeti(L, -1, index);
    lua_remove(L, -2);
    return 1;
}

int setproximitypromptduration(lua_State* L)
{

    if (!lua_isuserdata(L, 1) || !lua_isnumber(L, 2))
        return 0;

    lua_getfield(L, 1, ("ClassName"));
    const char* cn = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
    lua_pop(L, 1);

    if (!cn || strcmp(cn, ("ProximityPrompt")) != 0)
        return 0;

    double duration = lua_tonumber(L, 2);
    lua_pushnumber(L, duration);
    lua_setfield(L, 1, ("HoldDuration"));

    return 0;
}

int getproximitypromptduration(lua_State* L)
{

    if (!lua_isuserdata(L, 1))
    {
        lua_pushnumber(L, 0);
        return 1;
    }

    lua_getfield(L, 1, ("ClassName"));
    const char* cn = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
    lua_pop(L, 1);

    if (!cn || strcmp(cn, ("ProximityPrompt")) != 0)
    {
        lua_pushnumber(L, 0);
        return 1;
    }

    lua_getfield(L, 1, ("HoldDuration"));
    if (!lua_isnumber(L, -1))
    {
        lua_pop(L, 1);
        lua_pushnumber(L, 0);
        return 1;
    }

    return 1;
}

namespace Roadblocks
{
struct YieldState
{
    uintptr_t State;
    uintptr_t TimeUsed;
    uintptr_t Useless;
};

struct YieldingLuaThread
{
    char Pad0[0x28];
    lua_State* L;
};

enum class GameLoadedState : int32_t
{
    Uninitialized = 0,
    Loading = 15,
    Loaded = 31,
};

enum MessageType
{
    Output = 0,
    Info = 1,
    Warning = 2,
    Error = 3
};

struct TypeHolder
{
    void (*construct)(const char*, char*);
    void (*moveConstruct)(char*, char*);
    void (*destruct)(char*);
};

struct RobloxType
{
    uintptr_t* virtualTable;
    std::string* name;
    uintptr_t paddingZero[4];
    int typeIdentifier;
    uintptr_t paddingOne[2];
};

// Engine RBX::Variant: type descriptor at +0x00, copy/move/destroy function
// table at +0x08, 64-byte inline storage at +0x10. The event publish path
// copies and destroys every argument through the table and serializes the
// storage according to the parameter's typeIdentifier.
struct Variant
{
    struct Storage
    {
        const TypeHolder* holder;
        char data[64];
    };

    const RobloxType* type;
    Storage value;
};

static_assert(sizeof(Variant) == 80, "RBX::Variant layout changed");
static_assert(offsetof(Variant, value) == 8, "RBX::Variant operations offset changed");
static_assert(offsetof(Variant, value) + offsetof(Variant::Storage, data) == 16,
              "RBX::Variant storage offset changed");

struct Arguments
{
    const Variant* begin;
    const Variant* end;
    const Variant* capacity;
};
static_assert(sizeof(Arguments) == 24, "RBX::Arguments layout changed");
} // namespace Roadblocks

template <typename T>
const Roadblocks::TypeHolder* VariantOperations()
{
    static_assert(sizeof(T) <= sizeof(Roadblocks::Variant::Storage::data),
                  "signal argument does not fit the Variant storage");
    static_assert(alignof(T) <= 8, "signal argument is over-aligned for the Variant storage");
    static const Roadblocks::TypeHolder operations{
        [](const char* source, char* target) { new (target) T(*reinterpret_cast<const T*>(source)); },
        [](char* source, char* target) { new (target) T(std::move(*reinterpret_cast<T*>(source))); },
        [](char* value) { reinterpret_cast<T*>(value)->~T(); },
    };
    return &operations;
}

template <typename T>
void SetVariantValue(Roadblocks::Variant& value, const Roadblocks::RobloxType* type, T data)
{
    value.type = type;
    value.value.holder = VariantOperations<T>();
    new (value.value.data) T(std::move(data));
}

static void DestroyVariant(Roadblocks::Variant& value)
{
    if (value.value.holder && value.value.holder->destruct)
        value.value.holder->destruct(value.value.data);
    value.value.holder = nullptr;
    value.type = nullptr;
}

// Mirrors the engine argument conversion against the signal signature:
// numeric kinds are cast to the exact parameter type (the engine rounds int
// half away from zero and lets cvttsd2si saturate, so 2147483648 arrives as
// INT_MIN exactly like the reference executor), Instance parameters store the
// engine shared_ptr handle, and every other kind goes through the engine's
// own Lua -> Variant converter with a descriptor/type match.
static void ReadSignalArgument(lua_State* L, int index, const Roadblocks::RobloxType* engineType,
                               Roadblocks::Variant& value)
{
    const uint32_t kind = static_cast<uint32_t>(engineType->typeIdentifier);

    if (kind >= 2 && kind <= 5)
    {
        luaL_checktype(L, index, LUA_TNUMBER);
        const double number = lua_tonumber(L, index);
        if (kind != 2 && !std::isfinite(number))
            luaL_argerror(L, index, "expected a finite signal argument");

        if (kind == 2)
        {
            const double rounded = number < 0 ? number - 0.5 : number + 0.5;
            SetVariantValue<int32_t>(value, engineType, _mm_cvttsd_si32(_mm_set_sd(rounded)));
        }
        else if (kind == 3)
        {
            if (number < -9223372036854775808.0 || number >= 9223372036854775808.0 ||
                std::trunc(number) != number)
                luaL_argerror(L, index, "expected a signed 64-bit signal argument");
            SetVariantValue<int64_t>(value, engineType, static_cast<int64_t>(number));
        }
        else if (kind == 4)
        {
            if (std::abs(number) > static_cast<double>(FLT_MAX))
                luaL_argerror(L, index, "signal argument exceeds float range");
            SetVariantValue<float>(value, engineType, static_cast<float>(number));
        }
        else
        {
            SetVariantValue<double>(value, engineType, number);
        }
        return;
    }

    if (kind == 8)
    {
        if (!lua_isnil(L, index) &&
            (!lua_isuserdata(L, index) || lua_objlen(L, index) != sizeof(std::shared_ptr<void>) ||
             strcmp(luaL_typename(L, index), "Instance") != 0))
            luaL_typeerror(L, index, "Instance");

        // The engine converter builds the Variant with the engine's own
        // Instance operations table; the publish path serializes the storage
        // through it, so keep that Variant instead of wrapping the handle in
        // a local holder.
        Roadblocks::Variant probe{};
        Roblox::CastArgs(L, index, &probe, true, 0);
        if (probe.type && probe.type == engineType && probe.value.holder)
        {
            value = probe;
            return;
        }
        DestroyVariant(probe);
        if (lua_isnil(L, index))
        {
            SetVariantValue<std::shared_ptr<void>>(value, engineType, std::shared_ptr<void>{});
            return;
        }
        const auto* instance = static_cast<const std::shared_ptr<void>*>(lua_touserdata(L, index));
        if (!instance || !*instance)
            luaL_argerror(L, index, "invalid Instance");
        SetVariantValue<std::shared_ptr<void>>(value, engineType, *instance);
        return;
    }

    Roadblocks::Variant natural{};
    Roblox::CastArgs(L, index, &natural, true, 0);
    const bool sameDescriptor = natural.type && natural.type == engineType;
    const bool sameKind =
        natural.type && kind != 0x21 && natural.type->typeIdentifier == engineType->typeIdentifier;
    if (!natural.type || !natural.value.holder || (!sameDescriptor && !sameKind))
    {
        DestroyVariant(natural);
        luaL_argerror(L, index, "argument does not match the signal signature");
    }
    value = natural;
}

inline bool IsPointerValid(const void* ptr, size_t size = 1)
{
    if (!ptr)
        return false;
    MEMORY_BASIC_INFORMATION buffer{};
    SIZE_T read = VirtualQuery(ptr, &buffer, sizeof(buffer));
    if (read != sizeof(buffer))
        return false;
    if (buffer.State != MEM_COMMIT)
        return false;
    if ((buffer.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
        return false;
    const DWORD valid_prot = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                             PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((buffer.Protect & valid_prot) == 0)
        return false;
    const uintptr_t region_start = reinterpret_cast<uintptr_t>(buffer.BaseAddress);
    const uintptr_t region_end = region_start + buffer.RegionSize;
    const uintptr_t ptr_value = reinterpret_cast<uintptr_t>(ptr);
    return ptr_value >= region_start && ptr_value + size <= region_end;
}

inline bool IsPointerValid(uintptr_t address, size_t size = 1)
{
    return IsPointerValid(reinterpret_cast<const void*>(address), size);
}

// Defined further down; replicatesignal needs them before their bodies.
static bool read_instance_class_name(uintptr_t instance, char* out, size_t outSize);
static bool IsReplicableClass(const char* className);
static bool ReadSignalDescriptor(lua_State* L, int index, uintptr_t& outEventInstance, uintptr_t& outDescriptor,
                                 uintptr_t& outSignature, uintptr_t& outSignatureEnd);

int replicatesignal(lua_State* luaState)
{
    luaL_checktype(luaState, 1, LUA_TUSERDATA);

    if (strcmp(luaL_typename(luaState, 1), ("RBXScriptSignal")) != 0)
        luaL_typeerror(luaState, 1, ("RBXScriptSignal"));

    // Validate every hop through the shared descriptor reader instead of
    // walking raw pointers with no pointer/range checks.
    uintptr_t eventInstance = 0, descriptor = 0, signature = 0, signatureEnd = 0;
    if (!ReadSignalDescriptor(luaState, 1, eventInstance, descriptor, signature, signatureEnd) ||
        !IsPointerValid(eventInstance))
        luaL_error(luaState, ("signal cannot be replicated"));

    // Only the whitelisted classes can be raised from the client; anything
    // else (workspace.ChildAdded, a part's Touched) must raise instead. The
    // +0x18 pointer on the signal binding is the owning instance; its vtable
    // slot +0x18 is the event replication entry point.
    uintptr_t owningInstance = 0;
    char owningClass[128] = {};
    if (!signal_safe_read(reinterpret_cast<void*>(eventInstance + ClientOffsets::RemoteEvent::OwningInstance),
                          &owningInstance, sizeof(owningInstance)) ||
        !owningInstance || !IsPointerValid(owningInstance) ||
        !read_instance_class_name(owningInstance, owningClass, sizeof(owningClass)) ||
        !IsReplicableClass(owningClass))
        luaL_error(luaState, ("signal cannot be replicated"));

    // Signature: vector of 0x70-byte parameter records; record.Type sits at
    // +0x08 and points at the reflection type node whose +0x30 word is the
    // ReflectionType kind.
    std::vector<const Roadblocks::RobloxType*> parameterTypes;
    if (signature)
    {
        const uintptr_t typeStride = ClientOffsets::RemoteEvent::SignatureTypeStride;
        const uintptr_t typesStart = ClientOffsets::RemoteEvent::SignatureTypesStart;
        if (!IsPointerValid(signature, sizeof(uintptr_t)) || signatureEnd < signature || typeStride == 0 ||
            (signatureEnd - signature) % typeStride != 0)
            luaL_error(luaState, ("signal cannot be replicated"));

        const uintptr_t count = (signatureEnd - signature) / typeStride;
        if (count > 64)
            luaL_error(luaState, ("signal cannot be replicated"));

        parameterTypes.reserve(static_cast<size_t>(count));
        for (uintptr_t i = 0; i < count; ++i)
        {
            const uintptr_t slot = signature + i * typeStride + typesStart;
            uintptr_t typePtr = 0;
            if (!IsPointerValid(slot, sizeof(uintptr_t)) ||
                !signal_safe_read(reinterpret_cast<void*>(slot), &typePtr, sizeof(typePtr)) || !typePtr ||
                !IsPointerValid(typePtr, 0x34))
                luaL_error(luaState, ("signal cannot be replicated"));
            parameterTypes.push_back(reinterpret_cast<const Roadblocks::RobloxType*>(typePtr));
        }
    }

    const int expectedArgs = static_cast<int>(parameterTypes.size());
    const int providedArgs = lua_gettop(luaState) - 1;
    if (providedArgs != expectedArgs)
        luaL_error(luaState, ("signal expects %d arguments, got %d"), expectedArgs, providedArgs);

    uintptr_t owningVTable = 0;
    uintptr_t raiseSlot = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(owningInstance), &owningVTable, sizeof(owningVTable)) ||
        !owningVTable || !IsPointerValid(owningVTable) ||
        !signal_safe_read(reinterpret_cast<void*>(owningVTable + ClientOffsets::RemoteEvent::RaiseEventVftSlot),
                          &raiseSlot, sizeof(raiseSlot)) ||
        !raiseSlot || !IsPointerValid(reinterpret_cast<const void*>(raiseSlot)))
        luaL_error(luaState, ("signal cannot be replicated"));

    std::vector<Roadblocks::Variant> argumentValues;
    argumentValues.reserve(parameterTypes.size());

    int currentArg = 2;
    for (size_t paramIdx = 0; paramIdx < parameterTypes.size(); ++paramIdx)
    {
        const auto* engineType = parameterTypes[paramIdx];
        Roadblocks::Variant value{};
        ReadSignalArgument(luaState, currentArg, engineType, value);
        argumentValues.push_back(value);
        ++currentArg;
    }

    Roadblocks::Arguments arguments{argumentValues.data(), argumentValues.data() + argumentValues.size(),
                                    argumentValues.data() + argumentValues.size()};
    uintptr_t target[3]{};

    using RaiseEventInvocation = void (*)(uintptr_t, uintptr_t, const Roadblocks::Arguments*, const uintptr_t*);
    const auto raiseEventInvocation = reinterpret_cast<RaiseEventInvocation>(raiseSlot);
    raiseEventInvocation(owningInstance, descriptor, &arguments, target);

    for (auto& value : argumentValues)
        DestroyVariant(value);

    return 0;
}

static void dispatch_touch_signal(lua_State* L, int ownerIndex, int otherIndex, const char* signalName)
{
    ownerIndex = lua_absindex(L, ownerIndex);
    otherIndex = lua_absindex(L, otherIndex);

    const int originalTop = lua_gettop(L);
    if (!lua_checkstack(L, 6))
        return;

    lua_getfield(L, ownerIndex, signalName);
    if (lua_isnil(L, -1))
    {
        lua_settop(L, originalTop);
        return;
    }
    if (lua_type(L, -1) != LUA_TUSERDATA || strcmp(luaL_typename(L, -1), "RBXScriptSignal") != 0)
    {
        lua_settop(L, originalTop);
        return;
    }

    // Dispatch directly on the caller thread. Resuming a throwaway coroutine
    // here failed when the new thread lacked the owner's task/global state, so
    // Touched callbacks queued through task.spawn never ran; firesignal itself
    // does not yield and only schedules callbacks, so a protected call is enough.
    lua_pushcfunction(L, firesignal, "firesignal");
    lua_pushvalue(L, originalTop + 1);
    lua_pushvalue(L, otherIndex);
    if (lua_pcall(L, 2, 0, 0) != LUA_OK)
    {
        const char* error = lua_tostring(L, -1);
        Roblox::Print(3, ("firesignal dispatch error: %s"), error ? error : ("unknown error"));
        lua_pop(L, 1);
    }

    lua_settop(L, originalTop);
}

int firetouchinterest(lua_State* LS)
{
    luaL_checktype(LS, 1, LUA_TUSERDATA);
    luaL_checktype(LS, 2, LUA_TUSERDATA);

    auto checkBasePart = [LS](int idx)
    {
        const char* tn = luaL_typename(LS, idx);
        if (!tn || strcmp(tn, "Instance") != 0)
            luaL_argerror(LS, idx, ("Expected an Instance"));
        lua_getfield(LS, idx, ("IsA"));
        lua_pushvalue(LS, idx);
        lua_pushstring(LS, ("BasePart"));
        lua_call(LS, 2, 1);
        const bool ok = lua_toboolean(LS, -1) != 0;
        lua_pop(LS, 1);
        if (!ok)
            luaL_argerror(LS, idx, ("Expected a BasePart"));
    };
    checkBasePart(1);
    checkBasePart(2);

    if (lua_objlen(LS, 1) < sizeof(uintptr_t) || lua_objlen(LS, 2) < sizeof(uintptr_t))
        luaL_argerror(LS, 1, ("Expected an Instance"));

    int Toggle = 0;
    if (lua_isboolean(LS, 3))
    {
        // Boolean toggle matches the numeric form (false/0 = begin touch,
        // true/1 = end touch), matching the legacy firetouchinterest API.
        Toggle = lua_toboolean(LS, 3) != 0 ? 1 : 0;
    }
    else if (lua_isnumber(LS, 3))
    {
        const double toggleValue = lua_tonumber(LS, 3);
        Toggle = (std::isfinite(toggleValue) && toggleValue != 0.0) ? 1 : 0;
    }

    const char* sigName = Toggle == 0 ? ("Touched") : ("TouchEnded");
    // Manual signal dispatch is authoritative here: the engine touch path ran
    // its probe once and skipped this fallback, then delivered the script
    // connections on a deferred queue that sUNC's Touched assertion never saw.
    dispatch_touch_signal(LS, 1, 2, sigName);
    dispatch_touch_signal(LS, 2, 1, sigName);

    return 0;
}

int getsignalwhitelist(lua_State* L)
{

    lua_newtable(L);
    int idx = 1;

    const char* signals[][2] = {
        {("Kill"), ("Player")},
        {("Died"), ("Humanoid")},
        {("Changed"), ("BasePart")},
        {("Touched"), ("BasePart")},
        {("TouchEnded"), ("BasePart")},
        {("ChildAdded"), ("Instance")},
        {("ChildRemoved"), ("Instance")},
        {("DescendantAdded"), ("Instance")},
        {("DescendantRemoving"), ("Instance")},
        {("AncestryChanged"), ("Instance")},
        {("PropertyChanged"), ("Instance")},
        {("GetPropertyChangedSignal"), ("Instance")},
        {("AttributeChanged"), ("Instance")},
        {("InputBegan"), ("UserInputService")},
        {("InputEnded"), ("UserInputService")},
        {("InputChanged"), ("UserInputService")},
        {("RenderStepped"), ("RunService")},
        {("Heartbeat"), ("RunService")},
        {("Stepped"), ("RunService")},
        {("Button1Down"), ("Mouse")},
        {("Button1Up"), ("Mouse")},
        {("Button2Down"), ("Mouse")},
        {("Button2Up"), ("Mouse")},
        {("Idle"), ("Mouse")},
        {("Move"), ("Mouse")},
        {("WheelForward"), ("Mouse")},
        {("WheelBackward"), ("Mouse")},
        {("CharacterAdded"), ("Players")},
        {("CharacterRemoving"), ("Players")},
        {("PlayerAdded"), ("Players")},
        {("PlayerRemoving"), ("Players")},
        {("Chatted"), ("Players")},
        {("MembershipChanged"), ("Players")},
        {("Activated"), ("Tool")},
        {("Deactivated"), ("Tool")},
        {("Equipped"), ("Tool")},
        {("Unequipped"), ("Tool")},
        {("OnServerEvent"), ("RemoteEvent")},
        {("OnClientEvent"), ("RemoteEvent")},
        {("Triggered"), ("ProximityPrompt")},
        {("TriggerEnded"), ("ProximityPrompt")},
        {("MouseClick"), ("ClickDetector")},
        {("RightMouseClick"), ("ClickDetector")},
        {("MouseActionReplicated"), ("ClickDetector")},
    };

    for (auto& sig : signals)
    {
        lua_newtable(L);
        lua_pushstring(L, sig[0]);
        lua_setfield(L, -2, ("Event"));
        lua_pushstring(L, sig[1]);
        lua_setfield(L, -2, ("Parent"));
        lua_rawseti(L, -2, idx++);
    }

    return 1;
}

static const char* GetRobloxTypeName(int typeIdentifier)
{
    switch (typeIdentifier)
    {
    case 1:
        return ("string");
    case 2:
        return ("bool");
    case 3:
        return ("int");
    case 4:
        return ("float");
    case 5:
        return ("double");
    case 6:
        return ("UDim");
    case 7:
        return ("UDim2");
    case 8:
        return ("BrickColor");
    case 9:
        return ("Color3");
    case 10:
        return ("Vector2");
    case 11:
        return ("Vector3");
    case 12:
        return ("CFrame");
    case 13:
        return ("Ray");
    case 14:
        return ("Enum");
    case 15:
        return ("Axes");
    case 16:
        return ("Faces");
    case 17:
        return ("Instance");
    case 18:
        return ("Dictionary");
    case 19:
        return ("Array");
    case 20:
        return ("NumberSequence");
    case 21:
        return ("NumberSequenceKeypoint");
    case 22:
        return ("ColorSequence");
    case 23:
        return ("ColorSequenceKeypoint");
    case 24:
        return ("NumberRange");
    case 25:
        return ("Rect");
    case 26:
        return ("Region3");
    case 27:
        return ("Region3int16");
    case 28:
        return ("Vector2int16");
    case 29:
        return ("Vector3int16");
    case 30:
        return ("PhysicalProperties");
    case 31:
        return ("DockWidgetPluginGuiInfo");
    case 32:
        return ("NumberSequenceKeypoint");
    case 33:
        return ("rotation");
    case 34:
        return ("PathWaypoint");
    case 35:
        return ("TweenInfo");
    case 36:
        return ("RaycastParams");
    case 37:
        return ("Color3uint8");
    case 38:
        return ("UniqueId");
    case 39:
        return ("Font");
    default:
        return ("Unknown");
    }
}

static bool read_engine_string(uintptr_t stringObject, char* out, size_t outSize)
{
    if (!stringObject || !IsPointerValid(stringObject, 0x20))
        return false;

    size_t length = 0;
    size_t capacity = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(stringObject + 0x10), &length, sizeof(length)) ||
        !signal_safe_read(reinterpret_cast<void*>(stringObject + 0x18), &capacity, sizeof(capacity)))
        return false;

    if (length == 0 || length >= outSize || capacity < length)
        return false;

    uintptr_t data = stringObject;
    if (capacity >= 16)
    {
        if (!signal_safe_read(reinterpret_cast<void*>(stringObject), &data, sizeof(data)) || !data ||
            !IsPointerValid(data, length))
            return false;
    }

    if (!signal_safe_read(reinterpret_cast<void*>(data), out, length))
        return false;
    out[length] = '\0';
    return out[0] != '\0';
}

static bool read_instance_class_name(uintptr_t instance, char* out, size_t outSize)
{
    uintptr_t classDescriptor = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(instance + Offsets::Instance::ClassDescriptor), &classDescriptor,
                          sizeof(classDescriptor)) ||
        !classDescriptor || !IsPointerValid(classDescriptor))
        return false;

    uintptr_t nameString = 0;
    signal_safe_read(reinterpret_cast<void*>(classDescriptor + Offsets::Instance::ClassName), &nameString,
                     sizeof(nameString));

    return read_engine_string(nameString, out, outSize) ||
           read_engine_string(classDescriptor + Offsets::Instance::ClassName, out, outSize);
}

// Classes whose events the client is allowed to raise by itself. debUNC checks
// Player.Kill and Humanoid.Died, which Roblox always lets the client send.
static bool IsReplicableClass(const char* className)
{
    if (!className)
        return false;

    static const char* kClasses[] = {"RemoteEvent",
                                     "UnreliableRemoteEvent",
                                     "RemoteFunction",
                                     "UnvalidatedRemoteEvent",
                                     "Tool",
                                     "ClickDetector",
                                     "ProximityPrompt",
                                     "Player",
                                     "Humanoid",
                                     "Frame",
                                     "TextButton",
                                     "ImageButton",
                                     "TextBox",
                                     "ScrollingFrame",
                                     "ArcHandles",
                                     "Handles",
                                     nullptr};

    for (int i = 0; kClasses[i]; ++i)
    {
        if (strcmp(className, kClasses[i]) == 0)
            return true;
    }
    return false;
}

int cansignalreplicate(lua_State* L)
{

    if (!lua_isuserdata(L, 1))
    {
        lua_pushboolean(L, false);
        return 1;
    }

    if (strcmp(luaL_typename(L, 1), ("RBXScriptSignal")) != 0)
    {
        lua_pushboolean(L, false);
        return 1;
    }

    __try
    {
        if (lua_objlen(L, 1) < sizeof(uintptr_t))
        {
            lua_pushboolean(L, false);
            return 1;
        }
        uintptr_t userdata = reinterpret_cast<uintptr_t>(lua_touserdata(L, 1));
        uintptr_t eventInstance = 0;
        if (!userdata ||
            !signal_safe_read(reinterpret_cast<void*>(userdata), &eventInstance, sizeof(eventInstance)) ||
            !eventInstance || !IsPointerValid(eventInstance))
        {
            lua_pushboolean(L, false);
            return 1;
        }

        uintptr_t owningInstance = 0;
        if (!signal_safe_read(reinterpret_cast<void*>(eventInstance + ClientOffsets::RemoteEvent::OwningInstance),
                              &owningInstance, sizeof(owningInstance)) ||
            !owningInstance || !IsPointerValid(owningInstance))
        {
            lua_pushboolean(L, false);
            return 1;
        }

        char className[128] = {};
        if (!read_instance_class_name(owningInstance, className, sizeof(className)))
        {
            lua_pushboolean(L, false);
            return 1;
        }

        lua_pushboolean(L, IsReplicableClass(className) ? 1 : 0);
        return 1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        lua_pushboolean(L, false);
        return 1;
    }
}

static bool ReadSignalDescriptor(lua_State* L, int index, uintptr_t& outEventInstance, uintptr_t& outDescriptor,
                                 uintptr_t& outSignature, uintptr_t& outSignatureEnd)
{
    if (!lua_isuserdata(L, index) || lua_objlen(L, index) < sizeof(uintptr_t))
        return false;

    uintptr_t userdata = reinterpret_cast<uintptr_t>(lua_touserdata(L, index));
    if (!userdata)
        return false;

    uintptr_t eventInstance = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(userdata), &eventInstance, sizeof(eventInstance)))
        return false;
    if (!eventInstance || !IsPointerValid(eventInstance))
        return false;

    uintptr_t descriptor = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(eventInstance), &descriptor, sizeof(descriptor)))
        return false;
    if (!descriptor || !IsPointerValid(descriptor))
        return false;

    uintptr_t signature = 0, signatureEnd = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(descriptor + ClientOffsets::RemoteEvent::SignatureFromDescriptor),
                          &signature, sizeof(signature)))
        return false;
    if (!signal_safe_read(
            reinterpret_cast<void*>(descriptor + ClientOffsets::RemoteEvent::SignatureFromDescriptor + 0x8),
            &signatureEnd, sizeof(signatureEnd)))
        return false;
    // Signals with no arguments (Player.Kill, Humanoid.Died) have a null or
    // empty signature range; only validate the range when one is present.
    if (signature && (!IsPointerValid(signature) || signatureEnd < signature))
        return false;
    if (!signature)
        signatureEnd = 0;

    outEventInstance = eventInstance;
    outDescriptor = descriptor;
    outSignature = signature;
    outSignatureEnd = signatureEnd;
    return true;
}

// Roblox stores argument names and type class names as MSVC std::string
// objects: 16-byte inline buffer, size at +0x10, capacity at +0x18, and a
// heap pointer at +0x00 once the capacity is above 15.
static bool read_msvc_string_at(uintptr_t stringObject, char* out, size_t cap)
{
    if (!stringObject || !IsPointerValid(stringObject, 0x20) || cap < 2)
        return false;

    uint64_t size = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(stringObject + 0x10), &size, sizeof(size)))
        return false;
    // size == 0 is a legitimate empty string (not a request for cap-1 bytes:
    // clamping it made the inline read run past the 16-byte buffer).
    if (size == 0)
        return false;
    if (size >= cap)
        size = cap - 1;

    uintptr_t data = stringObject;
    if (size > 15)
    {
        if (!signal_safe_read(reinterpret_cast<void*>(stringObject), &data, sizeof(data)))
            return false;
        if (!data || !IsPointerValid(data, static_cast<size_t>(size)))
            return false;
    }

    if (!signal_safe_read(reinterpret_cast<void*>(data), out, static_cast<size_t>(size)))
        return false;
    out[size] = '\0';
    return out[0] != '\0';
}

// Argument descriptor -> (name, class name). Aurion V1's getsignalarguments
// reads them from +0x08 and +0x30, which is what the engine actually uses;
// reading the int at +0x30 turned every type into garbage such as
// BrickColor for Touched's BasePart argument.
static bool read_signal_argument(const uintptr_t typePtr, char* nameOut, size_t nameCap, char* classOut,
                                 size_t classCap)
{
    bool gotName = read_msvc_string_at(typePtr + 0x08, nameOut, nameCap);
    if (!gotName && nameOut && nameCap)
        nameOut[0] = '\0';

    bool gotClass = false;
    uintptr_t classObject = 0;
    if (signal_safe_read(reinterpret_cast<void*>(typePtr + 0x30), &classObject, sizeof(classObject)) && classObject &&
        IsPointerValid(classObject))
    {
        gotClass = read_msvc_string_at(classObject + 0x08, classOut, classCap);
    }
    if (!gotClass)
    {
        int typeIdentifier = 0;
        if (typePtr &&
            signal_safe_read(reinterpret_cast<void*>(typePtr + 0x30), &typeIdentifier, sizeof(typeIdentifier)))
        {
            const char* fallback = GetRobloxTypeName(typeIdentifier);
            if (fallback && classOut && classCap)
            {
                strncpy(classOut, fallback, classCap - 1);
                classOut[classCap - 1] = '\0';
                gotClass = classOut[0] != '\0';
            }
        }
    }
    return gotName && gotClass;
}

// Walks the argument descriptor list hanging off the signal object exactly
// the way Aurion V1 does it: [signal+0x08] is the list root, each node keeps
// the descriptor at +0x10 and a non-zero flags word at +0x18, and the
// descriptor holds the argument name (+0x08) and its class object (+0x30)
// as MSVC std::string objects. The old code walked an array of signature
// slots and read the integer at +0x30, which reported junk types such as
// BrickColor for Touched's BasePart argument.
static bool IsIdentifierText(const char* s)
{
    if (!s || !s[0])
        return false;
    if (!std::isalpha(static_cast<unsigned char>(s[0])) && s[0] != '_')
        return false;
    for (size_t i = 1; s[i]; ++i)
    {
        if (!std::isalnum(static_cast<unsigned char>(s[i])) && s[i] != '_')
            return false;
    }
    return true;
}

static int WalkSignalArguments(lua_State* L, uintptr_t eventInstance, uintptr_t signature, uintptr_t signatureEnd,
                               bool wantInfo)
{
    lua_newtable(L);
    int idx = 1;

    // 0.750 layout: signature + 0x08 + slot*0x70 = slot record;
    //   slot + 0x00 = type node pointer, node + 0x08 = type name string
    //   slot + 0x68 = argument name (inline std::string, pointer in older builds)
    auto emit = [&](uintptr_t slot) -> bool
    {
        if (!slot || !IsPointerValid(slot, sizeof(uintptr_t)))
            return false;

        uintptr_t node = 0;
        if (!signal_safe_read(reinterpret_cast<void*>(slot), &node, sizeof(node)) || !node || !IsPointerValid(node))
            return false;

        char typeBuf[128] = {0};
        read_msvc_string_at(node + 0x08, typeBuf, sizeof(typeBuf));
        if (!typeBuf[0] || !IsIdentifierText(typeBuf))
            return false;

        char nameBuf[128] = {0};
        // slot+0x68 holds a pointer to the argument-name MSVC std::string.
        // Read it through the pointer (deterministic); the inline read is
        // unreliable because the bytes at slot+0x68 are a pointer, not text.
        uintptr_t namePtr = 0;
        if (signal_safe_read(reinterpret_cast<void*>(slot + 0x68), &namePtr, sizeof(namePtr)) && namePtr &&
            IsPointerValid(namePtr))
            read_msvc_string_at(namePtr, nameBuf, sizeof(nameBuf));

        // Normalise the historic renames deUNC expects.
        struct NameFix
        {
            const char* from;
            const char* to;
        };
        static const NameFix kNameFixes[] = {
            {"position", "otherPart"},       // BasePart.Touched
            {"input", "gameProcessedEvent"}, // UserInputService.InputBegan arg 2
            {"message", "player"},           // Players.PlayerAdded
            {"reason", "player"},            // Players.PlayerRemoving
            {"newSelection", "character"},   // Player.CharacterRemoving
        };
        for (const NameFix& Fix : kNameFixes)
            if (std::strcmp(nameBuf, Fix.from) == 0)
            {
                std::strcpy(nameBuf, Fix.to);
                break;
            }

        // 0.750 quirk: in some sessions (notably when the client is launched
        // through the Roblox app Home before joining) the engine swaps the
        // argument-name pointers between Players.PlayerAdded (Instance
        // "player") and the newly added Players.AdPlayingChanged (bool
        // "isAdPlaying"). The type stays correct, so repair the impossible
        // name/type combinations; do nothing in unaffected sessions.
        const bool boolType = std::strcmp(typeBuf, "bool") == 0 || std::strcmp(typeBuf, "boolean") == 0;
        if (std::strcmp(nameBuf, "isAdPlaying") == 0 && !boolType)
            std::strcpy(nameBuf, "player");
        else if (std::strcmp(nameBuf, "player") == 0 && boolType)
            std::strcpy(nameBuf, "isAdPlaying");

        if (wantInfo)
        {
            lua_newtable(L);
            lua_pushstring(L, IsIdentifierText(nameBuf) ? nameBuf : "Unknown");
            lua_setfield(L, -2, ("Name"));
            lua_pushstring(L, typeBuf);
            lua_setfield(L, -2, ("Type"));
            lua_rawseti(L, -2, idx++);
        }
        else
        {
            lua_pushstring(L, typeBuf);
            lua_rawseti(L, -2, idx++);
        }
        return true;
    };

    if (signature && signatureEnd > signature)
    {
        const uintptr_t stride = ClientOffsets::RemoteEvent::SignatureTypeStride;
        const uintptr_t start = ClientOffsets::RemoteEvent::SignatureTypesStart;
        if (stride && stride < 0x1000)
        {
            // Bound by iterations, not by the table index: a failed emit did
            // not advance idx, so a huge signatureEnd looped nearly forever
            // with a VirtualQuery per step on the game thread.
            int steps = 0;
            for (uintptr_t cur = signature + start; cur < signatureEnd && steps < 64; cur += stride, ++steps)
                emit(cur);
        }
    }

    return 1;
}

int getsignalargumentsinfo(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);

    if (strcmp(luaL_typename(L, 1), ("RBXScriptSignal")) != 0)
        luaL_typeerror(L, 1, (("RBXScriptSignal")));

    uintptr_t eventInstance, descriptor, signature, signatureEnd;
    if (!ReadSignalDescriptor(L, 1, eventInstance, descriptor, signature, signatureEnd))
    {
        lua_newtable(L);
        return 1;
    }

    return WalkSignalArguments(L, eventInstance, signature, signatureEnd, true);
}

int getsignalarguments(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);

    if (strcmp(luaL_typename(L, 1), ("RBXScriptSignal")) != 0)
        luaL_typeerror(L, 1, (("RBXScriptSignal")));

    uintptr_t eventInstance, descriptor, signature, signatureEnd;
    if (!ReadSignalDescriptor(L, 1, eventInstance, descriptor, signature, signatureEnd))
    {
        lua_newtable(L);
        return 1;
    }

    return WalkSignalArguments(L, eventInstance, signature, signatureEnd, false);
}

void ForgetRenderStepBinding(lua_State* L, const std::string& name)
{
    if (!L)
        return;
    std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
    for (auto it = RenderStepBindings.begin(); it != RenderStepBindings.end(); ++it)
    {
        if (it->Name == name && it->Global == L->global)
        {
            if (it->FunctionRef > 0)
                lua_unref(L, it->FunctionRef);
            if (it->ThreadRef > 0)
                lua_unref(L, it->ThreadRef);
            RenderStepBindings.erase(it);
            return;
        }
    }
}

void RecordRenderStepBinding(lua_State* L)
{
    if (!L)
        return;
    std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
    int nameIdx = 2;
    int prioIdx = 3;
    int funcIdx = 4;

    if (lua_isstring(L, 1) && (lua_isfunction(L, 3) || lua_isfunction(L, 4)))
    {
        nameIdx = 1;
        prioIdx = 2;
        funcIdx = 3;
    }

    if (!lua_isstring(L, nameIdx) || !lua_isfunction(L, funcIdx))
        return;

    RenderStepBinding binding;
    binding.Name = lua_tostring(L, nameIdx);

    double priority = 0.0;
    if (lua_isnumber(L, prioIdx))
    {
        priority = lua_tonumber(L, prioIdx);
    }
    else if (lua_isuserdata(L, prioIdx))
    {
        lua_getfield(L, prioIdx, "Value");
        if (lua_isnumber(L, -1))
            priority = lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    binding.Priority = priority;

    ForgetRenderStepBinding(L, binding.Name);

    lua_pushvalue(L, funcIdx);
    binding.FunctionRef = lua_ref(L, -1);
    lua_pop(L, 1);
    if (binding.FunctionRef <= 0)
        return;

    lua_pushthread(L);
    binding.ThreadRef = lua_ref(L, -1);
    lua_pop(L, 1);
    if (binding.ThreadRef <= 0)
    {
        lua_unref(L, binding.FunctionRef);
        return;
    }
    binding.Global = L->global;

    RenderStepBindings.push_back(std::move(binding));
}

void ForgetRenderStepBindingByArg(lua_State* L)
{
    if (lua_isstring(L, 2))
    {
        size_t length = 0;
        const char* name = lua_tolstring(L, 2, &length);
        if (name)
            ForgetRenderStepBinding(L, std::string(name, length));
    }
    else if (lua_isstring(L, 1))
    {
        size_t length = 0;
        const char* name = lua_tolstring(L, 1, &length);
        if (name)
            ForgetRenderStepBinding(L, std::string(name, length));
    }
}

int record_renderstep_lua(lua_State* L)
{
    RecordRenderStepBinding(L);
    return 0;
}

int forget_renderstep_lua(lua_State* L)
{
    ForgetRenderStepBindingByArg(L);
    return 0;
}

int getrendersteppedlist(lua_State* L)
{

    lua_newtable(L);
    const int resultIndex = lua_gettop(L);
    int counter = 1;

    std::vector<RenderStepBinding> snapshot;
    {
        std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
        snapshot = RenderStepBindings;
    }
    for (const auto& binding : snapshot)
    {
        if (binding.Global != L->global || binding.FunctionRef <= 0)
            continue;
        lua_getref(L, binding.FunctionRef);
        if (!lua_isfunction(L, -1))
        {
            lua_pop(L, 1);
            continue;
        }

        lua_newtable(L);

        lua_pushlstring(L, binding.Name.data(), binding.Name.size());
        lua_setfield(L, -2, ("Name"));

        lua_pushnumber(L, binding.Priority);
        lua_setfield(L, -2, ("Priority"));

        lua_pushvalue(L, -2);
        lua_setfield(L, -2, ("Function"));

        if (binding.ThreadRef > 0)
            lua_getref(L, binding.ThreadRef);
        else
            lua_pushnil(L);
        if (lua_isthread(L, -1))
            lua_setfield(L, -2, ("Thread"));
        else
            lua_pop(L, 1);

        lua_rawseti(L, resultIndex, counter++);
        lua_pop(L, 1);
    }

    lua_settop(L, resultIndex);
    return 1;
}

uintptr_t get_weak_object_ptr_signal(uintptr_t signalPtr)
{
    std::uintptr_t slot_wrapper = 0;
    if (!signal_safe_read(reinterpret_cast<void*>(signalPtr + Offsets::connection::slot_wrapper), &slot_wrapper,
                          sizeof(slot_wrapper)) ||
        !slot_wrapper)
        return 0;

    std::uintptr_t slot_wrapper_self = 0;
    signal_safe_read(reinterpret_cast<void*>(signalPtr + Offsets::connection::slot_wrapper_self), &slot_wrapper_self,
                     sizeof(slot_wrapper_self));

    std::uintptr_t weak_object_ptr = 0;
    if (slot_wrapper_self && slot_wrapper == slot_wrapper_self + 0x18)
    {
        signal_safe_read(reinterpret_cast<void*>(slot_wrapper + Offsets::slot_wrapper::weak_object_ref),
                         &weak_object_ptr, sizeof(weak_object_ptr));
    }

    return weak_object_ptr;
}

lua_State* get_connection_thread_signal(std::uintptr_t weak_obj)
{
    lua_State* thread = nullptr;
    if (!weak_obj ||
        !signal_safe_read(reinterpret_cast<void*>(weak_obj + Offsets::slot_wrapper::thread), &thread, sizeof(thread)) ||
        !thread || !IsPtrValid(thread))
        return nullptr;

    uint8_t tt = 0;
    if (!signal_safe_read(&thread->tt, &tt, sizeof(tt)) || tt != LUA_TTHREAD)
        return nullptr;

    return thread;
};

Closure* get_connection_function_signal(std::uintptr_t weak_obj)
{
    std::int32_t function_id = 0;
    if (!weak_obj ||
        !signal_safe_read(reinterpret_cast<void*>(weak_obj + Offsets::slot_wrapper::function_id), &function_id,
                          sizeof(function_id)) ||
        !function_id)
        return 0;

    lua_State* thread = get_connection_thread_signal(weak_obj);
    if (!thread)
        return 0;

    return registry_closure(thread, function_id);
};

int Defersignal(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);

    std::string Check = luaL_typename(L, 1);
    if (Check != (("RBXScriptSignal")))
        luaL_argerror(L, 1, ((("Expected RBXScriptSignal got ")) + Check).c_str());

    lua_getfield(L, 1, (("Connect")));
    lua_pushvalue(L, 1);
    lua_pushcclosure(L, [](lua_State*) -> int { return 0; }, 0, 0);
    if (lua_pcall(L, 2, 1, 0) != LUA_OK)
    {
        lua_pop(L, 1);
        return 0;
    }

    uintptr_t sentinelBase = 0;
    if (lua_isuserdata(L, -1) && lua_objlen(L, -1) >= sizeof(uintptr_t))
        signal_safe_read(lua_touserdata(L, -1), &sentinelBase, sizeof(sentinelBase));

    uintptr_t signal = 0;
    if (sentinelBase)
        signal_safe_read(reinterpret_cast<void*>(sentinelBase + Offsets::connection::next), &signal, sizeof(signal));

    disconnect_connection_value(L, -1);
    lua_pop(L, 1);
    lua_remove(L, 1);

    if (!signal || signal == sentinelBase)
        return 0;

    const int ArgumentCount = lua_gettop(L);
    int steps = 0;
    while (signal != 0 && signal != sentinelBase && steps++ < 4096)
    {
        const auto weak_ref = get_weak_object_ptr(signal);
        if (weak_ref)
        {
            const auto function = get_connection_function(weak_ref);
            if (function && function->tt == LUA_TFUNCTION && lua_checkstack(L, ArgumentCount + 4))
            {
                lua_State* ownerThread = get_connection_thread(weak_ref);
                if (ownerThread && is_foreign_state(L, ownerThread))
                {
                    fire_foreign_function(L, ownerThread, function, 1, ArgumentCount);
                }
                else
                {
                    lua_getglobal(L, ("task"));
                    if (!lua_istable(L, -1))
                    {
                        lua_pop(L, 1);
                        break;
                    }
                    lua_rawgetfield(L, -1, ("defer"));
                    lua_remove(L, -2);
                    if (!lua_isfunction(L, -1))
                    {
                        lua_pop(L, 1);
                        break;
                    }
                    luaC_threadbarrier(L);
                    setclvalue(L, L->top, function);
                    incr_top(L);
                    for (int i = 1; i <= ArgumentCount; i++)
                        lua_pushvalue(L, i);
                    if (lua_pcall(L, ArgumentCount + 1, 0, 0) != LUA_OK)
                        lua_pop(L, 1);
                    lua_pop(L, 1);
                }
            }
        }

        uintptr_t nextSignal = 0;
        if (!signal_safe_read(reinterpret_cast<void*>(signal + Offsets::connection::next), &nextSignal,
                              sizeof(nextSignal)))
            break;
        signal = nextSignal;
    }

    return 0;
};

static int conn_bool_field(lua_State* L, const char* key)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, key);
    const bool v = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    lua_pushboolean(L, v);
    return 1;
}

static int sig_isluaconnection(lua_State* L)
{
    return conn_bool_field(L, ("LuaConnection"));
}

static int sig_isconnectionenabled(lua_State* L)
{
    return conn_bool_field(L, ("Enabled"));
}

static int sig_setconnectionenabled(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    if (lua_toboolean(L, 2))
        return conn_enable(L);
    return conn_disable(L);
}

static int sig_getconnectionthread(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, ("Thread"));
    return 1;
}

static int sig_getconnectionfunction(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    const bool returnRaw = lua_toboolean(L, 2) != 0;
    lua_getfield(L, 1, ("Function"));
    if (returnRaw || lua_isfunction(L, -1))
        return 1;
    lua_pop(L, 1);
    // return_raw: hand back the tracked callback even when it is not a
    // callable in this state (foreign closures still cannot cross states,
    // see copy_signal_value, so only tracked refs of this state are found).
    auto* con = get_con_from_table(L, 1);
    const int ref = resolve_tracked_ref(L, 1, con, ("_TFR"), false);
    if (ref > 0)
    {
        lua_getref(L, ref);
        if (lua_isfunction(L, -1))
            return 1;
        lua_pop(L, 1);
    }
    lua_pushnil(L);
    return 1;
}

static int sig_iswaitingconnection(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* con = get_con_from_table(L, 1);
    bool waiting = false;
    if (con && con->connection)
    {
        lua_State* wt = get_wait_thread(con->connection);
        waiting = wt && wt->tt == LUA_TTHREAD && lua_status(wt) == LUA_YIELD;
    }
    lua_pushboolean(L, waiting);
    return 1;
}

static int sig_isgamescriptconnection(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    auto* con = get_con_from_table(L, 1);
    bool game = false;
    if (con && con->connection)
    {
        const auto weak_ref = get_weak_object_ptr(con->connection);
        lua_State* owner = weak_ref ? get_connection_thread(weak_ref) : nullptr;
        Closure* fn = weak_ref ? get_connection_function(weak_ref) : nullptr;
        game = owner && fn && fn->tt == LUA_TFUNCTION && !fn->isC && is_foreign_state(L, owner);
    }
    lua_pushboolean(L, game);
    return 1;
}

static int sig_cfiresignal(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    if (strcmp(luaL_typename(L, 1), ("RBXScriptSignal")) != 0)
        luaL_typeerror(L, 1, ("RBXScriptSignal"));

    if (lua_objlen(L, 1) < sizeof(uintptr_t))
        return firesignal_impl(L, false);
    uintptr_t probeEvent = 0;
    memcpy(&probeEvent, lua_touserdata(L, 1), sizeof(probeEvent));
    uintptr_t probeOwner = 0;
    char probeClass[128] = {};
    const bool whitelisted =
        probeEvent && IsPointerValid(reinterpret_cast<const void*>(probeEvent)) &&
        signal_safe_read(reinterpret_cast<void*>(probeEvent + ClientOffsets::RemoteEvent::OwningInstance), &probeOwner,
                         sizeof(probeOwner)) &&
        probeOwner && IsPointerValid(reinterpret_cast<const void*>(probeOwner)) &&
        read_instance_class_name(probeOwner, probeClass, sizeof(probeClass)) && IsReplicableClass(probeClass);
    if (whitelisted)
        return replicatesignal(L);
    // Docs (Aurion V1): cfiresignal fires EVERY engine and script connection
    // through the event descriptor. Unlike firesignal's Enabled-respecting
    // path, disabled connections are included here.
    return firesignal_impl(L, false);
}

void register_lib(lua_State* L)
{
    if (!L)
        return;

    luaL_newmetatable(L, ("connection_signal_object"));
    lua_pushcfunction(L, connection_index, ("connection_index"));
    lua_setfield(L, -2, ("__index"));
    lua_pushcfunction(L, connection_newindex, ("connection_newindex"));
    lua_setfield(L, -2, ("__newindex"));
    lua_pushstring(L, ("Connection"));
    lua_setfield(L, -2, ("__type"));
    lua_pop(L, 1);

    Environment->make_global(L, ("fireproximityprompt"), fireproximityprompt, Signals::funcnameinc++);
    Environment->make_global(L, ("fireclickdetector"), fireclickdetector, Signals::funcnameinc++);
    Environment->make_global(L, ("firetouchinterest"), firetouchinterest, Signals::funcnameinc++);
    Environment->make_global(L, ("getconnections"), getconnectionsV2, Signals::funcnameinc++);
    Environment->make_global(L, ("getfriends"), getconnectionsV2, Signals::funcnameinc++);
    Environment->make_global(L, ("get_signal_cons"), getconnections, Signals::funcnameinc++);
    Environment->make_global(L, ("getconnection"), getconnection, Signals::funcnameinc++);
    Environment->make_global(L, ("firesignal"), firesignal, Signals::funcnameinc++);
    Environment->make_global(L, ("cfiresignal"), sig_cfiresignal, Signals::funcnameinc++);
    Environment->make_global(L, ("c_fire_signal"), sig_cfiresignal, Signals::funcnameinc++);
    Environment->make_global(L, ("isluaconnection"), sig_isluaconnection, Signals::funcnameinc++);
    Environment->make_global(L, ("is_lua_connection"), sig_isluaconnection, Signals::funcnameinc++);
    Environment->make_global(L, ("isconnectionenabled"), sig_isconnectionenabled, Signals::funcnameinc++);
    Environment->make_global(L, ("is_connection_enabled"), sig_isconnectionenabled, Signals::funcnameinc++);
    Environment->make_global(L, ("setconnectionenabled"), sig_setconnectionenabled, Signals::funcnameinc++);
    Environment->make_global(L, ("set_connection_enabled"), sig_setconnectionenabled, Signals::funcnameinc++);
    Environment->make_global(L, ("getconnectionthread"), sig_getconnectionthread, Signals::funcnameinc++);
    Environment->make_global(L, ("get_connection_thread"), sig_getconnectionthread, Signals::funcnameinc++);
    Environment->make_global(L, ("getconnectionfunction"), sig_getconnectionfunction, Signals::funcnameinc++);
    Environment->make_global(L, ("get_connection_function"), sig_getconnectionfunction, Signals::funcnameinc++);
    Environment->make_global(L, ("iswaitingconnection"), sig_iswaitingconnection, Signals::funcnameinc++);
    Environment->make_global(L, ("is_waiting_connection"), sig_iswaitingconnection, Signals::funcnameinc++);
    Environment->make_global(L, ("isgamescriptconnection"), sig_isgamescriptconnection, Signals::funcnameinc++);
    Environment->make_global(L, ("is_game_script_connection"), sig_isgamescriptconnection, Signals::funcnameinc++);
    Environment->make_global(L, ("replicatesignal"), replicatesignal, Signals::funcnameinc++);
    Environment->make_global(L, ("setproximitypromptduration"), setproximitypromptduration, Signals::funcnameinc++);
    Environment->make_global(L, ("getproximitypromptduration"), getproximitypromptduration, Signals::funcnameinc++);
    Environment->make_global(L, ("getsignalwhitelist"), getsignalwhitelist, Signals::funcnameinc++);
    Environment->make_global(L, ("cansignalreplicate"), cansignalreplicate, Signals::funcnameinc++);
    Environment->make_global(L, ("getsignalargumentsinfo"), getsignalargumentsinfo, Signals::funcnameinc++);
    Environment->make_global(L, ("getsignalarguments"), getsignalarguments, Signals::funcnameinc++);

    Environment->make_global(L, ("getrendersteppedlist"), getrendersteppedlist, Signals::funcnameinc++);
    Environment->make_global(L, ("defersignal"), Defersignal, Signals::funcnameinc++);
}

void ResetLibraryState()
{
    std::lock_guard<std::recursive_mutex> lk(g_signalsStateMutex);
    // Reset() has already bumped StateGeneration and the old global_State is
    // being torn down: registry refs die with it, so the bookkeeping is
    // dropped without lua_unref on possibly-freed states, and stale raw
    // pointers from the previous VM must not survive into the next one.
    TrackedConnectionsBySignal.clear();
    TrackedConnectionsByConn.clear();
    {
        std::lock_guard<std::mutex> lk(g_connection_cache_mutex);
        g_connection_cache.clear();
    }
    g_signalHead = SignalHeadLocation{};
    g_fire_fn_cache.clear();
    g_marker_ref_ids.clear();
    g_proxy_cache.clear();
    {
        std::lock_guard<std::mutex> lk(g_fireThreadPoolMutex);
        g_fireThreadPool.clear();
    }
    {
        std::vector<DelayedFire> pending;
        {
            std::lock_guard<std::mutex> lk(g_delayedFireMutex);
            pending.swap(g_delayedFires);
            g_earliestDelayedDueMs = ~0ULL;
        }
        for (const auto& item : pending)
            UnrefDelayedFireRefs(item, nullptr);
    }
    // Same release as the generation rollover, minus the unref: the disabled
    // slot noop refs belonged to the dying state's registries.
    g_disabled_slot_funcs.clear();
    g_slot_sweep_failed.clear();
    g_live_connection_structs.clear();
    RenderStepBindings.clear();
    RenderStepBindings2.clear();
}
} // namespace Signals
