// Synchronous live-packet hook dispatch for raknet.
#include <atomic>
#include <memory>
#include <new>
#include <thread>

struct SyncPacket
{
    bool blocked = false;
    bool modified = false;
    bool outgoing = false;
    uint8_t id = 0;
    uint8_t itemId = 0;
    uint32_t originalSize = 0;
    PacketPriority priority = IMMEDIATE_PRIORITY;
    PacketReliability reliability = UNRELIABLE;
    char orderingChannel = 0;
    bool broadcast = false;
    uint32_t forceReceipt = 0;
    uint64_t systemIdentifier = 0;
    std::vector<uint8_t> data;
    std::vector<uint8_t> modifiedBytes;
};

static lua_State* g_hookLua = nullptr;
static std::thread::id g_hookLuaThreadId;
static thread_local bool t_inPacketDispatch = false;
static std::mutex g_syncMutex;
static std::vector<std::shared_ptr<SyncPacket>> g_syncQueue;
// Pending cross-thread hook dispatches. The network thread never waits on Lua,
// so a stalled Lua thread must not grow this without bound.
static constexpr size_t kMaxSyncQueue = 512;

// Mutable state shared with the Lua userdata during one dispatch. `alive` goes
// false the moment dispatch ends, so a packet the script kept can never write
// back into a SyncPacket that has already been destroyed.
struct LivePacketState
{
    bool alive = true;
    bool blocked = false;
    bool modified = false;
    std::vector<uint8_t> modifiedBytes;
};

struct LivePacketUD
{
    std::shared_ptr<LivePacketState> state;
    bool outgoing = false;
    uint8_t id = 0;
    uint8_t itemId = 0;
    uint32_t originalSize = 0;
    PacketPriority priority = IMMEDIATE_PRIORITY;
    PacketReliability reliability = UNRELIABLE;
    char orderingChannel = 0;
    bool broadcast = false;
    uint32_t forceReceipt = 0;
    uint64_t systemIdentifier = 0;
    // Owned snapshot of the packet bytes. Reads never touch SyncPacket storage.
    std::vector<uint8_t> bytes;
    // SetData applied to a packet kept past dispatch lives only here.
    std::vector<uint8_t> detachedBytes;
    bool detachedModified = false;
};

static int livepkt_index(lua_State* L);
static int livepkt_newindex(lua_State* L);
static int livepkt_gc(lua_State* L);

static void EnsureLivePacketMeta(lua_State* L)
{
    if (luaL_newmetatable(L, "RaknetLivePacket"))
    {
        lua_pushcfunction(L, livepkt_index, "RaknetLivePacket.__index");
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, livepkt_newindex, "RaknetLivePacket.__newindex");
        lua_setfield(L, -2, "__newindex");
        lua_pushcfunction(L, livepkt_gc, "RaknetLivePacket.__gc");
        lua_setfield(L, -2, "__gc");
        lua_pushstring(L, "RaknetPacket");
        lua_setfield(L, -2, "__type");
    }
    lua_pop(L, 1);
}

// Non-raising type check: the SDK header here has no luaL_testudata.
static LivePacketUD* checkLivePacket(lua_State* L, int idx)
{
    void* raw = lua_touserdata(L, idx);
    if (!raw)
        return nullptr;
    if (!lua_getmetatable(L, idx))
        return nullptr;
    luaL_getmetatable(L, "RaknetLivePacket");
    const bool match = lua_rawequal(L, -1, -2) != 0;
    lua_pop(L, 2);
    return match ? static_cast<LivePacketUD*>(raw) : nullptr;
}

static const std::vector<uint8_t>& LivePacketBytes(const LivePacketUD* ud)
{
    if (ud->state && ud->state->alive && ud->state->modified)
        return ud->state->modifiedBytes;
    if (ud->detachedModified)
        return ud->detachedBytes;
    return ud->bytes;
}

static bool LivePacketBlocked(const LivePacketUD* ud)
{
    return (ud->state && ud->state->alive) ? ud->state->blocked : false;
}

static bool LivePacketModified(const LivePacketUD* ud)
{
    if (ud->state && ud->state->alive && ud->state->modified)
        return true;
    return ud->detachedModified;
}

static void pushLivePacket(lua_State* L, const SyncPacket& packet, const std::shared_ptr<LivePacketState>& state)
{
    EnsureLivePacketMeta(L);
    void* raw = lua_newuserdata(L, sizeof(LivePacketUD));
    LivePacketUD* ud = new (raw) LivePacketUD();
    ud->state = state;
    ud->outgoing = packet.outgoing;
    ud->id = packet.id;
    ud->itemId = packet.itemId;
    ud->originalSize = packet.originalSize;
    ud->priority = packet.priority;
    ud->reliability = packet.reliability;
    ud->orderingChannel = packet.orderingChannel;
    ud->broadcast = packet.broadcast;
    ud->forceReceipt = packet.forceReceipt;
    ud->systemIdentifier = packet.systemIdentifier;
    ud->bytes = (packet.modified && !packet.modifiedBytes.empty()) ? packet.modifiedBytes : packet.data;
    luaL_getmetatable(L, "RaknetLivePacket");
    lua_setmetatable(L, -2);
}

static int livepkt_gc(lua_State* L)
{
    LivePacketUD* ud = checkLivePacket(L, 1);
    if (ud)
        ud->~LivePacketUD();
    return 0;
}

static int livepkt_block(lua_State* L)
{
    LivePacketUD* ud = checkLivePacket(L, 1);
    if (ud && ud->state && ud->state->alive)
        ud->state->blocked = true;
    return 0;
}

static bool ReadLivePacketDataArg(lua_State* L, int idx, std::vector<uint8_t>& out)
{
    out.clear();
    if (lua_isstring(L, idx))
    {
        size_t len = 0;
        const char* s = lua_tolstring(L, idx, &len);
        if (!s)
            return false;
        out.assign(reinterpret_cast<const uint8_t*>(s), reinterpret_cast<const uint8_t*>(s) + len);
        return true;
    }
    if (lua_type(L, idx) == LUA_TBUFFER)
    {
        size_t len = 0;
        const void* b = lua_tobuffer(L, idx, &len);
        if (!b)
            return false;
        out.assign(reinterpret_cast<const uint8_t*>(b), reinterpret_cast<const uint8_t*>(b) + len);
        return true;
    }
    if (lua_istable(L, idx))
    {
        const int len = static_cast<int>(lua_objlen(L, idx));
        if (len < 0 || len > (1 << 20))
            luaL_argerror(L, idx, "packet data too large");
        out.resize(static_cast<size_t>(len));
        for (int i = 0; i < len; ++i)
        {
            lua_rawgeti(L, idx, i + 1);
            const lua_Integer v = lua_tointeger(L, -1);
            lua_pop(L, 1);
            if (v < 0 || v > 255)
                luaL_argerror(L, idx, "packet byte out of range");
            out[static_cast<size_t>(i)] = static_cast<uint8_t>(v);
        }
        return true;
    }
    return false;
}

static void ApplyLivePacketData(LivePacketUD* ud, std::vector<uint8_t>&& bytes)
{
    if (ud->state && ud->state->alive)
    {
        ud->state->modifiedBytes = std::move(bytes);
        ud->state->modified = true;
        return;
    }
    // Packet was kept past dispatch: store the edit locally, never touch the
    // dispatched SyncPacket again.
    ud->detachedBytes = std::move(bytes);
    ud->detachedModified = true;
}

static int livepkt_setdata(lua_State* L)
{
    LivePacketUD* ud = checkLivePacket(L, 1);
    if (!ud)
        return 0;
    std::vector<uint8_t> bytes;
    if (!ReadLivePacketDataArg(L, 2, bytes))
        luaL_typeerror(L, 2, "buffer, string, or table");
    if (bytes.size() > 0x100000)
        luaL_argerror(L, 2, "packet data too large");
    ApplyLivePacketData(ud, std::move(bytes));
    return 0;
}

static int livepkt_index(lua_State* L)
{
    LivePacketUD* ud = checkLivePacket(L, 1);
    const char* key = luaL_checkstring(L, 2);
    if (!ud || !key)
    {
        lua_pushnil(L);
        return 1;
    }
    if (!strcmp(key, "Block"))
        return lua_pushcfunction(L, livepkt_block, "RaknetPacket.Block"), 1;
    if (!strcmp(key, "Ignore"))
        return lua_pushcfunction(L, livepkt_block, "RaknetPacket.Ignore"), 1;
    if (!strcmp(key, "SetData"))
        return lua_pushcfunction(L, livepkt_setdata, "RaknetPacket.SetData"), 1;
    const auto& bytes = LivePacketBytes(ud);
    if (!strcmp(key, "AsString"))
    {
        if (bytes.empty())
            lua_pushlstring(L, "", 0);
        else
            lua_pushlstring(L, reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return 1;
    }
    if (!strcmp(key, "AsArray") || !strcmp(key, "Bytes"))
    {
        lua_newtable(L);
        for (size_t i = 0; i < bytes.size() && i < 0x100000; ++i)
        {
            lua_pushinteger(L, bytes[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        return 1;
    }
    if (!strcmp(key, "AsBuffer") || !strcmp(key, "Data"))
    {
        void* buf = lua_newbuffer(L, static_cast<int>(bytes.size()));
        if (buf && !bytes.empty())
            memcpy(buf, bytes.data(), bytes.size());
        return 1;
    }
    if (!strcmp(key, "ID") || !strcmp(key, "Id") || !strcmp(key, "PacketId") || !strcmp(key, "PacketID"))
    {
        lua_pushinteger(L, bytes.empty() ? 0 : bytes[0]);
        return 1;
    }
    if (!strcmp(key, "ItemId"))
    {
        lua_pushinteger(L, bytes.size() > 1 ? bytes[1] : 0);
        return 1;
    }
    if (!strcmp(key, "Size") || !strcmp(key, "Length"))
    {
        lua_pushinteger(L, static_cast<lua_Integer>(bytes.size()));
        return 1;
    }
    if (!strcmp(key, "Priority"))
    {
        lua_pushinteger(L, static_cast<int>(ud->priority));
        return 1;
    }
    if (!strcmp(key, "Reliability"))
    {
        lua_pushinteger(L, static_cast<int>(ud->reliability));
        return 1;
    }
    if (!strcmp(key, "OrderingChannel"))
    {
        lua_pushinteger(L, static_cast<int>(static_cast<unsigned char>(ud->orderingChannel)));
        return 1;
    }
    if (!strcmp(key, "Blocked"))
    {
        lua_pushboolean(L, LivePacketBlocked(ud) ? 1 : 0);
        return 1;
    }
    if (!strcmp(key, "Modified"))
    {
        lua_pushboolean(L, LivePacketModified(ud) ? 1 : 0);
        return 1;
    }
    if (!strcmp(key, "Broadcast"))
    {
        lua_pushboolean(L, ud->broadcast ? 1 : 0);
        return 1;
    }
    if (!strcmp(key, "ForceReceiptNumber"))
    {
        lua_pushinteger(L, static_cast<lua_Integer>(ud->forceReceipt));
        return 1;
    }
    if (!strcmp(key, "SystemIdentifier"))
    {
        char buf[32];
        snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(ud->systemIdentifier));
        lua_pushstring(L, buf);
        return 1;
    }
    if (!strcmp(key, "Transport"))
    {
        lua_pushstring(L, "RakNet");
        return 1;
    }
    if (!strcmp(key, "TransportChannel"))
    {
        lua_pushinteger(L, -1);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

static int livepkt_newindex(lua_State* L)
{
    LivePacketUD* ud = checkLivePacket(L, 1);
    const char* key = luaL_checkstring(L, 2);
    if (!ud || !key)
        return 0;
    if (!strcmp(key, "Blocked"))
    {
        if (ud->state && ud->state->alive)
            ud->state->blocked = lua_toboolean(L, 3) != 0;
    }
    else if (!strcmp(key, "Bytes") || !strcmp(key, "AsString"))
    {
        std::vector<uint8_t> bytes;
        if (!ReadLivePacketDataArg(L, 3, bytes))
            luaL_typeerror(L, 3, "buffer, string, or table");
        if (bytes.size() > 0x100000)
            luaL_argerror(L, 3, "packet data too large");
        ApplyLivePacketData(ud, std::move(bytes));
    }
    return 0;
}

static void InvokePacketHooksOnLua(lua_State* L, SyncPacket& p)
{
    if (!L || t_inPacketDispatch)
        return;
    std::vector<int> refs;
    {
        std::lock_guard<std::mutex> lock(hooksMutex);
        auto& list = p.outgoing ? OnSharedSendCallbacks : OnSharedReceiveCallbacks;
        for (auto& cb : list)
            if (p.outgoing || cb.packetId < 0 || cb.packetId == static_cast<int>(p.id))
                refs.push_back(cb.ref);
    }
    if (refs.empty())
        return;
    auto state = std::make_shared<LivePacketState>();
    t_inPacketDispatch = true;
    const int top = lua_gettop(L);
    for (int ref : refs)
    {
        if (p.blocked || state->blocked)
            break;
        lua_State* th = lua_newthread(L);
        if (!th || !lua_checkstack(th, 8))
        {
            lua_settop(L, top);
            continue;
        }
        lua_getref(th, ref);
        if (lua_type(th, -1) != LUA_TFUNCTION)
        {
            lua_pop(th, 1);
            lua_settop(L, top);
            continue;
        }
        pushLivePacket(th, p, state);
        if (lua_pcall(th, 1, 0, 0) != LUA_OK)
        {
            const char* err = lua_tostring(th, -1);
            if (err)
            {
                OutputDebugStringA("[Raknet] hook error: ");
                OutputDebugStringA(err);
                OutputDebugStringA("\n");
            }
            lua_pop(th, 1);
        }
        lua_settop(L, top);
    }
    t_inPacketDispatch = false;
    p.blocked = p.blocked || state->blocked;
    if (state->modified)
    {
        p.modified = true;
        p.modifiedBytes = std::move(state->modifiedBytes);
    }
    // Detach every userdata handed out above. Anything Lua kept now owns only
    // its snapshot; Block/SetData on it cannot reach the dispatched packet.
    state->alive = false;
    state->modifiedBytes.clear();
    state->modifiedBytes.shrink_to_fit();
}

static void ProcessSyncHooks(lua_State* L)
{
    std::vector<std::shared_ptr<SyncPacket>> batch;
    {
        std::lock_guard<std::mutex> lock(g_syncMutex);
        if (g_syncQueue.empty())
            return;
        batch.swap(g_syncQueue);
    }
    for (auto& sp : batch)
    {
        if (!sp)
            continue;
        InvokePacketHooksOnLua(L, *sp);
    }
}

// Network-thread packets are dispatched asynchronously: enqueue a copy and
// return immediately so the engine network thread is never blocked on Lua.
// The hook runs later on the Lua thread against the detached copy, so a
// blocked/modified cross-thread packet cannot alter the in-flight send (same
// outcome as the old timed-out wait, without the 300ms stall or the stale
// post-timeout hook run).
static void DispatchPacketSync(SyncPacket& p)
{
    if (!g_hookLua || t_inPacketDispatch)
        return;
    bool has = false;
    {
        std::lock_guard<std::mutex> lock(hooksMutex);
        has = p.outgoing ? !OnSharedSendCallbacks.empty() : !OnSharedReceiveCallbacks.empty();
    }
    if (!has)
        return;
    if (std::this_thread::get_id() == g_hookLuaThreadId)
    {
        InvokePacketHooksOnLua(g_hookLua, p);
        return;
    }
    auto req = std::make_shared<SyncPacket>();
    req->outgoing = p.outgoing;
    req->id = p.id;
    req->itemId = p.itemId;
    req->originalSize = p.originalSize;
    req->priority = p.priority;
    req->reliability = p.reliability;
    req->orderingChannel = p.orderingChannel;
    req->broadcast = p.broadcast;
    req->forceReceipt = p.forceReceipt;
    req->systemIdentifier = p.systemIdentifier;
    req->data = p.data;
    bool dropped = false;
    {
        std::lock_guard<std::mutex> lock(g_syncMutex);
        if (g_syncQueue.size() < kMaxSyncQueue)
            g_syncQueue.push_back(req);
        else
            dropped = true;
    }
    if (dropped)
    {
        static std::atomic<uint64_t> droppedSync{0};
        if ((droppedSync.fetch_add(1, std::memory_order_relaxed) & 0xFF) == 0)
            OutputDebugStringA("[Raknet] sync hook queue full; dropping packet hook dispatch\n");
    }
}
