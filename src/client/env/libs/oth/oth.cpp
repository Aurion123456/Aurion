#include "client/env/libs/oth/oth.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/closures/closures.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"
#include "utils/utils.hpp"

#include <lapi.h>
#include <ldo.h>
#include <lfunc.h>
#include <lgc.h>
#include <lmem.h>
#include <lobject.h>
#include <lstate.h>
#include <lstring.h>

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
namespace Oth
{
// Parallel Actor VMs and network/step hook threads reach the hook/trampoline
// tables below concurrently. Recursive so a guarded helper can call another.
std::recursive_mutex g_othMapMutex;
std::atomic<bool> g_inTrampoline{false};

// Counter, not a flag: concurrent/nested trampoline calls must not clear
// an outer call's game-thread state before checkcaller observes it.
std::atomic<int> g_trampolineGameThread{0};
static std::atomic<int> g_inTrampolineActive{0};
struct FakeFrameInfo
{
    std::string name;
    int line = 0;
    int funcRef = LUA_NOREF;
};
std::unordered_map<lua_State*, std::vector<FakeFrameInfo>> g_activeFakeFrames;

struct TrampolineCallState
{
    lua_State* execThread = nullptr;
    lua_State* identityThread = nullptr;
    Closure* callback = nullptr;
    LuaTable* savedCallbackEnv = nullptr;
    bool restoreCallbackEnv = false;
    LuaTable* savedThreadGt = nullptr;
    bool restoreThreadGt = false;
    bool clearEnvMetatable = false;
    int customEnvRef = LUA_NOREF;
    int scriptEnvRef = LUA_NOREF;
    bool changedIdentity = false;
    int oldIdentity = 0;
    uint64_t oldIdentityCaps = 0;
    bool changedTls = false;
    uint64_t oldTlsIdentity = 0;
    uint64_t oldTlsCaps = 0;
    uint64_t newTlsIdentity = 0;
    uint64_t newTlsCaps = 0;
    bool requestedGameThread = false;
    bool hasFakeFrames = false;
};
std::unordered_map<lua_State*, TrampolineCallState> g_trampolineCallStates;

bool TryGetFakeFrame(lua_State* L, int level, std::string& outName, int& outLine, int* outFuncRef)
{
    if (level < 2)
        return false;
    std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
    auto it = g_activeFakeFrames.find(L);
    if (it == g_activeFakeFrames.end())
        return false;
    const size_t idx = static_cast<size_t>(level - 2);
    if (idx >= it->second.size())
        return false;
    outName = it->second[idx].name;
    outLine = it->second[idx].line;
    if (outFuncRef)
        *outFuncRef = it->second[idx].funcRef;
    return true;
}

// Plain helpers: MSVC forbids SEH in functions that own unwinding objects.
static bool TryRestoreTrampolineTlsPair(uint64_t expectedId, uint64_t expectedCaps,
                                        uint64_t restoreId, uint64_t restoreCaps)
{
    if (!Offsets::RobloxThread::IdentityPtr)
        return false;
    __try
    {
        const uintptr_t identityPtr =
            Roblox::GetIdentityStruct(*reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr));
        if (!identityPtr)
            return false;
        // Only undo our own write; a sticky executor guard may have raised the
        // pair again since the trampoline set it.
        const uint64_t curId = *reinterpret_cast<uint64_t*>(identityPtr);
        const uint64_t curCaps = *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities);
        if (curId != expectedId || curCaps != expectedCaps)
            return false;
        *reinterpret_cast<uint64_t*>(identityPtr) = restoreId;
        *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = restoreCaps;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static bool TryWriteTrampolineTlsPair(uint64_t newId, uint64_t newCaps, uint64_t& oldId, uint64_t& oldCaps)
{
    if (!Offsets::RobloxThread::IdentityPtr)
        return false;
    __try
    {
        const uintptr_t identityPtr =
            Roblox::GetIdentityStruct(*reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr));
        if (!identityPtr)
            return false;
        oldId = *reinterpret_cast<uint64_t*>(identityPtr);
        oldCaps = *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities);
        *reinterpret_cast<uint64_t*>(identityPtr) = newId;
        *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = newCaps;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static void CleanupTrampolineCallState(lua_State* L, TrampolineCallState& st)
{
    if (st.hasFakeFrames)
    {
        std::vector<FakeFrameInfo> frames;
        {
            std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
            auto it = g_activeFakeFrames.find(st.execThread);
            if (it != g_activeFakeFrames.end())
            {
                frames = std::move(it->second);
                g_activeFakeFrames.erase(it);
            }
        }
        for (const auto& f : frames)
        {
            if (f.funcRef != LUA_NOREF)
                lua_unref(L, f.funcRef);
        }
    }
    if (st.requestedGameThread)
        g_trampolineGameThread.fetch_sub(1, std::memory_order_acq_rel);
    if (g_inTrampolineActive.fetch_sub(1, std::memory_order_acq_rel) <= 1)
        g_inTrampoline.store(false, std::memory_order_release);
    if (st.scriptEnvRef != LUA_NOREF)
        lua_unref(L, st.scriptEnvRef);
    if (st.callback && st.restoreCallbackEnv)
    {
        st.callback->env = st.savedCallbackEnv;
        if (st.savedCallbackEnv)
            luaC_objbarrier(L, st.callback, st.savedCallbackEnv);
    }
    if (st.clearEnvMetatable && st.customEnvRef != LUA_NOREF)
    {
        lua_getref(L, st.customEnvRef);
        if (lua_istable(L, -1))
        {
            lua_pushnil(L);
            lua_setmetatable(L, -2);
        }
        lua_pop(L, 1);
        lua_unref(L, st.customEnvRef);
    }
    if (st.restoreThreadGt && st.execThread)
    {
        st.execThread->gt = st.savedThreadGt;
        if (st.savedThreadGt)
            luaC_objbarrier(st.execThread, st.execThread, st.savedThreadGt);
    }
    if (st.changedIdentity && st.identityThread && st.identityThread->userdata)
    {
        st.identityThread->userdata->Identity = st.oldIdentity;
        st.identityThread->userdata->Capabilities = st.oldIdentityCaps;
    }
    if (st.changedTls)
        TryRestoreTrampolineTlsPair(st.newTlsIdentity, st.newTlsCaps, st.oldTlsIdentity, st.oldTlsCaps);
}

static int tc_cont(lua_State* L, int status)
{
    bool found = false;
    TrampolineCallState st;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto stIt = g_trampolineCallStates.find(L);
        if (stIt != g_trampolineCallStates.end())
        {
            st = stIt->second;
            g_trampolineCallStates.erase(stIt);
            found = true;
        }
    }
    if (found)
        CleanupTrampolineCallState(L, st);

    if (status != LUA_OK)
    {
        lua_pushboolean(L, false);
        lua_pushvalue(L, -2);
        return 2;
    }

    lua_pushboolean(L, true);
    lua_insert(L, 1);
    return lua_gettop(L);
}

template <typename T> __forceinline static bool IsPtrValid(T value)
{
    const void* ptr = reinterpret_cast<const void*>(value);
    MEMORY_BASIC_INFORMATION buffer{};
    SIZE_T read = VirtualQuery(ptr, &buffer, sizeof(buffer));
    if (read == 0 || read != sizeof(buffer))
        return false;
    if (buffer.RegionSize < sizeof(T))
        return false;
    if ((buffer.State & MEM_FREE) == MEM_FREE)
        return false;
    const DWORD valid_prot = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                             PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((buffer.Protect & valid_prot) != 0)
        return true;
    if ((buffer.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
        return false;
    return true;
}

struct alignas(64) OPG
{
    static constexpr size_t K = 2048;
    struct E
    {
        uintptr_t p;
        uint8_t f;
    };
    E t[K]{};
    uint8_t g(uintptr_t a) noexcept
    {
        uintptr_t pg = a >> 12;
        E& e = t[pg & (K - 1)];
        if (e.p == pg)
            return e.f;
        MEMORY_BASIC_INFORMATION m{};
        uint8_t f = 4;
        if (VirtualQuery((void*)a, &m, sizeof(m)) && m.State == MEM_COMMIT &&
            !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        {
            if (m.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                             PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY))
                f |= 1;
        }
        e = {pg, f};
        return f;
    }
    bool r(const void* p) noexcept
    {
        return p && (g((uintptr_t)p) & 1);
    }
    void inv() noexcept
    {
        std::memset(t, 0, sizeof(t));
    }

} static s_pg;
static bool alive(const Closure* c) noexcept
{
    if (!c)
        return false;
    __try
    {
        if (!s_pg.r(c))
            return false;
        if (c->tt != LUA_TFUNCTION || c->nupvalues > 128 || c->stacksize > 250)
            return false;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

struct GCR
{
    std::unordered_map<Closure*, std::pair<int, int>> refs;
    void prot(lua_State* L, Closure* c)
    {
        if (!c || !L)
            return;
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto [i, n] = refs.try_emplace(c, 0, 0);
        if (i->second.second == 0)
        {
            lua_rawcheckstack(L, 1);
            luaC_threadbarrier(L);
            setclvalue(L, L->top, c);
            L->top++;
            i->second.first = lua_ref(L, -1);
            lua_pop(L, 1);
        }
        ++i->second.second;
    }
    void unprot(lua_State* L, Closure* c)
    {
        if (!c || !L)
            return;
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto i = refs.find(c);
        if (i == refs.end())
            return;
        if (--i->second.second <= 0)
        {
            lua_unref(L, i->second.first);
            refs.erase(i);
        }
    }
    void drop()
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        refs.clear();
    }

} static s_gc;
static void opush(lua_State* L, Closure* c)
{
    lua_rawcheckstack(L, 1);
    luaC_threadbarrier(L);
    setclvalue(L, L->top++, c);
}
static void oclone(lua_State* L, int i)
{
    auto* s = clvalue(luaA_toobject(L, i));
    auto* d = luaF_newCclosure(L, s->nupvalues, s->env);
    d->c.f = s->c.f;
    d->c.cont = s->c.cont;
    d->c.debugname = s->c.debugname;
    for (int j = 0; j < s->nupvalues; ++j)
        setobj(L, &d->c.upvals[j], &s->c.upvals[j]);
    setclvalue(L, L->top, d);
    L->top++;
}
static std::string serr(const char* r)
{
    if (!r)
        return ("unknown error");
    const char *p = r, *l = nullptr;
    while (*p)
    {
        if (*p == '"' && p[1] == ']' && p[2] == ':')
        {
            const char* d = p + 3;
            while (*d >= '0' && *d <= '9')
                ++d;
            if (*d == ':' && d[1] == ' ')
                l = d + 2;
        }
        ++p;
    }
    return l ? std::string(l) : std::string(r);
}

static std::unordered_map<Closure*, Closure*> s_wm;
static int _wp(lua_State* L);
static int _wc(lua_State* L, int st);
static int _wp(lua_State* L)
{
    if (!L->ci || !L->ci->func || L->ci->func->tt != LUA_TFUNCTION)
        return 0;
    Closure* t = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto it = s_wm.find(clvalue(L->ci->func));
        if (it != s_wm.end())
            t = it->second;
    }
    if (!t)
        return 0;
    if (t->isC && t->c.f != _wp)
    {
        luaC_threadbarrier(L);
        L->ci->func->value.p = t;
        L->ci->flags &= ~LUA_CALLINFO_HANDLE;
        return t->c.f(L);
    }
    int n = lua_gettop(L);
    lua_rawcheckstack(L, 2);
    luaC_threadbarrier(L);
    setclvalue(L, L->top++, t);
    lua_insert(L, 1);
    L->ci->flags |= LUA_CALLINFO_HANDLE;
    ++L->baseCcalls;
    bool rb = false;
    if (L->nCcalls >= LUAI_MAXCCALLS - 2)
    {
        L->nCcalls -= 2;
        rb = true;
    }
    int st = lua_pcall(L, n, LUA_MULTRET, 0);
    if (rb)
        L->nCcalls += 2;
    --L->baseCcalls;
    if (st == LUA_YIELD || st == 1 || st == 6 || st == 127)
        return -1;
    if (st != LUA_OK)
    {
        const char* r = lua_tostring(L, -1);
        if (r && std::strcmp(r, ("attempt to yield across metamethod/C-call boundary")) == 0)
            return lua_yield(L, 0);
        auto e = serr(r);
        lua_pop(L, 1);
        lua_pushlstring(L, e.c_str(), e.size());
        lua_error(L);
    }
    expandstacklimit(L, L->top);
    if (L->status == LUA_YIELD || L->status == LUA_BREAK || L->status == SCHEDULED_REENTRY)
        return -1;
    return lua_gettop(L);
}
static int _wc(lua_State* L, int st)
{
    if (st == 1 || st == 6 || st == 127)
        return lua_gettop(L);
    if (st != LUA_OK)
    {
        const char* r = lua_tostring(L, -1);
        if (r && std::strcmp(r, ("error in error handling")) == 0)
        {
            lua_pop(L, 1);
            lua_pushstring(L, ("C stack overflow"));
            lua_error(L);
        }
        if (r && std::strcmp(r, ("attempt to yield across metamethod/C-call boundary")) == 0)
            return lua_yield(L, 0);
        auto e = serr(r);
        lua_pop(L, 1);
        lua_pushlstring(L, e.c_str(), e.size());
        lua_error(L);
    }
    return lua_gettop(L);
}
static Closure* owrap(lua_State* L, int i)
{
    Closure* inner = clvalue(luaA_toobject(L, i));
    lua_pushcclosurek(L, _wp, nullptr, 0, _wc);
    Closure* px = clvalue(luaA_toobject(L, -1));
    lua_State* rL = Shared::RobloxState;
    if (rL && rL->gt && IsPtrValid((uintptr_t)rL->gt))
        px->env = rL->gt;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        s_wm[px] = inner;
    }
    s_gc.prot(L, px);
    s_gc.prot(L, inner);
    lua_pop(L, 1);
    return px;
}

struct OReq
{
    int tableRef = LUA_NOREF;
    int argCount = 0;
};
static lua_CFunction g_hf = nullptr;
static std::unordered_map<Closure*, Closure*> g_oc, g_hk;
static std::unordered_map<lua_State*, lua_State*> g_hp, g_ph;
static std::unordered_map<lua_State*, Closure*> g_cb;
static std::unordered_map<lua_State*, int> g_pr;
static std::unordered_map<lua_State*, OReq> g_rq;
static std::unordered_set<lua_State*> g_pn;
static std::unordered_map<Closure*, Closure*> g_orig;
static std::unordered_map<Closure*, Closure*> g_fwd;
static int H(lua_State* L);
static int HC(lua_State* L, int st);

// The yielding thread's stack is cleared and raw TValue copies are invisible
// to the collector, so keep the original closure, namecall atom and arguments
// anchored in the shared registry until the parent resumes the request.
static bool queue_request(lua_State* L, Closure* orig)
{
    if (!L || !orig)
        return false;
    const int n = lua_gettop(L);
    if (n < 0)
        return false;
    lua_rawcheckstack(L, 2);
    lua_createtable(L, n + 2, 0);
    const int tbl = lua_gettop(L);
    if (L->namecall)
        lua_pushlstring(L, getstr(L->namecall), L->namecall->len);
    else
        lua_pushnil(L);
    lua_rawseti(L, tbl, 0);
    luaC_threadbarrier(L);
    setclvalue(L, L->top, orig);
    incr_top(L);
    lua_rawseti(L, tbl, 1);
    for (int i = 1; i <= n; ++i)
    {
        lua_pushvalue(L, i);
        lua_rawseti(L, tbl, i + 1);
    }
    const int ref = lua_ref(L, tbl);
    lua_pop(L, 1);
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return false;
    int oldRef = LUA_NOREF;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto it = g_rq.find(L);
        if (it != g_rq.end())
            oldRef = it->second.tableRef;
        g_rq[L] = OReq{ref, n};
    }
    if (oldRef != LUA_NOREF && oldRef != LUA_REFNIL)
        lua_unref(L, oldRef);
    return true;
}
static bool ihk(Closure* c)
{
    std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
    return c && g_oc.count(c) > 0;
}
static void drest(Closure* o)
{
    if (!o)
        return;
    std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
    auto i = g_oc.find(o);
    if (i != g_oc.end() && i->second)
    {
        o->c.f = i->second->c.f;
        o->c.cont = i->second->c.cont;
    }
}
static void dclean(lua_State* L, Closure* o)
{
    if (!o)
        return;
    drest(o);
    Closure* clone = nullptr;
    Closure* hook = nullptr;
    Closure* hookInner = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto oi = g_oc.find(o);
        if (oi != g_oc.end())
        {
            clone = oi->second;
            g_oc.erase(oi);
        }
        auto hi = g_hk.find(o);
        if (hi != g_hk.end())
        {
            hook = hi->second;
            g_hk.erase(hi);
            auto wi = s_wm.find(hook);
            if (wi != s_wm.end())
            {
                hookInner = wi->second;
                s_wm.erase(wi);
            }
        }
        auto gi = g_orig.find(o);
        if (gi != g_orig.end())
            g_orig.erase(gi);
        auto fi = g_fwd.find(o);
        if (fi != g_fwd.end())
            g_fwd.erase(fi);
    }
    if (clone)
    {
        s_gc.unprot(L, clone);

        // api_hook marked the clone hidden; drop the mark and release the
        // registry anchor so the clone can be collected instead of leaving
        // a stale pointer in Closures::HiddenClosures
        Closures::UnhideClosure(L, clone);
    }
    if (hook)
    {
        s_gc.unprot(L, hook);
        if (hookInner)
            s_gc.unprot(L, hookInner);
    }
}
static std::unordered_set<lua_State*> g_borrowedUd;

static void hlclean(lua_State* L, lua_State* hl)
{
    int ref = LUA_NOREF;
    int rqRef = LUA_NOREF;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        if (g_borrowedUd.erase(hl) > 0 && hl->userdata == L->userdata)
            hl->userdata = nullptr;
        auto ri = g_pr.find(L);
        if (ri != g_pr.end())
        {
            ref = ri->second;
            g_pr.erase(ri);
        }
        g_hp.erase(hl);
        g_cb.erase(hl);
        g_ph.erase(L);
        auto qi = g_rq.find(hl);
        if (qi != g_rq.end())
        {
            rqRef = qi->second.tableRef;
            g_rq.erase(qi);
        }
    }
    if (ref != LUA_NOREF)
        lua_unref(L, ref);
    if (rqRef != LUA_NOREF && rqRef != LUA_REFNIL)
        lua_unref(L, rqRef);
}

static int oproxy_impl(lua_State* L)
{
    Closure* self = clvalue(L->ci->func);
    if (self->nupvalues < 1 || self->c.upvals[0].tt != LUA_TFUNCTION)
        luaL_error(L, ("oth: bad proxy"));
    Closure* orig = clvalue(&self->c.upvals[0]);
    if (!alive(orig))
        luaL_error(L, ("oth: collected"));
    bool hasParentThread = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        hasParentThread = g_hp.count(L) > 0;
    }
    if (!hasParentThread)
    {
        int n = lua_gettop(L);
        lua_rawcheckstack(L, 2);
        luaC_threadbarrier(L);
        setclvalue(L, L->top++, orig);
        lua_insert(L, 1);
        lua_call(L, n, LUA_MULTRET);
        return lua_gettop(L);
    }
    if (!queue_request(L, orig))
        luaL_error(L, ("oth: cannot queue proxy call"));
    lua_settop(L, 0);
    return lua_yield(L, 0);
}
static int oproxy(lua_State* L)
{
    DWORD __exc = 0;
    __try
    {
        return oproxy_impl(L);
    }
    __except (__exc = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    OutputDebugStringA(("[SEH CRASH] oproxy\n"));
    luaL_error(L, ("[SEH] oproxy (0x%08X)"), __exc);
    return 0;
}

static int preq_impl(lua_State* L, lua_State* hl)
{
    OReq rq;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto it = g_rq.find(hl);
        if (it == g_rq.end())
            return -1;
        rq = it->second;
        g_rq.erase(it);
    }
    if (rq.tableRef == LUA_NOREF || rq.tableRef == LUA_REFNIL)
        return -1;
    const auto resume_collected = [&]() -> int
    {
        lua_unref(L, rq.tableRef);
        lua_settop(L, 0);
        lua_rawcheckstack(hl, 1);
        lua_pushstring(hl, ("oth: collected"));
        hl->baseCcalls++;
        int s = lua_resume(hl, L, 0);
        hl->baseCcalls--;
        return s;
    };
    lua_settop(L, 0);
    lua_rawcheckstack(L, 4);
    luaC_threadbarrier(L);
    lua_getref(L, rq.tableRef);
    const int tbl = lua_gettop(L);
    if (!lua_istable(L, tbl))
        return resume_collected();
    lua_rawgeti(L, tbl, 0);
    if (lua_isstring(L, -1))
        L->namecall = tsvalue(luaA_toobject(L, -1));
    lua_pop(L, 1);
    lua_rawgeti(L, tbl, 1);
    if (!lua_isfunction(L, -1) || !alive(clvalue(luaA_toobject(L, -1))))
        return resume_collected();
    for (int i = 0; i < rq.argCount; ++i)
        lua_rawgeti(L, tbl, i + 2);
    lua_remove(L, tbl);
    lua_unref(L, rq.tableRef);
    struct PnGuard
    {
        lua_State* L;
        bool active = true;
        ~PnGuard()
        {
            if (active)
            {
                std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
                g_pn.erase(L);
            }
        }
    } pnGuard{L};
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        g_pn.insert(L);
    }
    luaD_call(L, L->top - (rq.argCount + 1), LUA_MULTRET);
    if (L->status == LUA_YIELD || L->status == LUA_BREAK || L->status == SCHEDULED_REENTRY)
    {
        pnGuard.active = false;
        return -1;
    }
    pnGuard.active = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        g_pn.erase(L);
    }
    expandstacklimit(L, L->top);
    int nr = lua_gettop(L);
    if (nr > 0)
    {
        lua_rawcheckstack(hl, nr);
        lua_xmove(L, hl, nr);
    }
    hl->baseCcalls++;
    int s = lua_resume(hl, L, nr);
    hl->baseCcalls--;
    if (hl->ci && hl->ci->top < hl->top)
        hl->ci->top = hl->top;
    return s;
}
static int preq(lua_State* L, lua_State* hl)
{
    DWORD __exc = 0;
    __try
    {
        return preq_impl(L, hl);
    }
    __except (__exc = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    OutputDebugStringA(("[SEH CRASH] preq\n"));
    luaL_error(L, ("[SEH] preq (0x%08X)"), __exc);
    return 0;
}

static int H_impl(lua_State* L)
{
    if (!L->ci || !L->ci->func || L->ci->func->tt != LUA_TFUNCTION)
        return 0;
    Closure* self = clvalue(L->ci->func);
    int na = lua_gettop(L);
    bool isProxyThread = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        isProxyThread = g_hp.count(L) > 0;
    }
    if (isProxyThread)
    {
        Closure* oc = nullptr;
        {
            std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
            auto oi = g_oc.find(self);
            if (oi != g_oc.end())
                oc = oi->second;
        }
        if (!oc || !alive(oc))
            return 0;
        if (!queue_request(L, oc))
            return 0;
        lua_settop(L, 0);
        return lua_yield(L, 0);
    }
    Closure *hp = nullptr, *oc = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto hi = g_hk.find(self);
        if (hi != g_hk.end())
            hp = hi->second;
        auto oi = g_oc.find(self);
        if (oi != g_oc.end())
            oc = oi->second;
    }
    if (!hp || !oc)
        return 0;
    if (!alive(hp) || !alive(oc))
        return 0;
    TString* snc = L->namecall;
    bool isHookParent = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        isHookParent = g_ph.count(L) > 0;
    }
    if (isHookParent)
    {
        int n = lua_gettop(L);
        lua_rawcheckstack(L, n + 1);
        luaC_threadbarrier(L);
        setclvalue(L, L->top++, oc);
        lua_insert(L, 1);
        lua_call(L, n, LUA_MULTRET);
        return lua_gettop(L);
    }
    lua_rawcheckstack(L, 2);
    lua_State* hl = lua_newthread(L);
    const int parentRef = lua_ref(L, -1);
    lua_pop(L, 1);
    if (L->userdata && !hl->userdata)
    {
        hl->userdata = L->userdata;
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        g_borrowedUd.insert(hl);
    }
    if (snc)
        hl->namecall = snc;
    int oldParentRef = LUA_NOREF;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto pi = g_pr.find(L);
        if (pi != g_pr.end())
            oldParentRef = pi->second;
        g_pr[L] = parentRef;
        g_hp[hl] = L;
        g_cb[hl] = oc;
        g_ph[L] = hl;
    }
    if (oldParentRef != LUA_NOREF && oldParentRef != parentRef)
        lua_unref(L, oldParentRef);
    struct HlGuard
    {
        lua_State* L;
        lua_State* hl;
        bool active = true;
        ~HlGuard()
        {
            if (active)
                hlclean(L, hl);
        }
    } hlGuard{L, hl};
    lua_settop(L, na);
    lua_rawcheckstack(hl, na + 2);
    opush(hl, hp);
    lua_xmove(L, hl, na);
    hl->baseCcalls++;
    int st = lua_resume(hl, nullptr, na);
    hl->baseCcalls--;
    if (hl->ci && hl->ci->top < hl->top)
        hl->ci->top = hl->top;
    for (;;)
    {
        bool hasQueued = false;
        {
            std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
            hasQueued = g_rq.count(hl) > 0;
        }
        if (st != LUA_YIELD || !hasQueued)
            break;
        L->namecall = snc;
        st = preq(L, hl);
        if (st == -1)
            break;
        if (hl->ci && hl->ci->top < hl->top)
            hl->ci->top = hl->top;
    }
    L->namecall = snc;
    if (L->status == LUA_YIELD || L->status == LUA_BREAK || L->status == SCHEDULED_REENTRY)
    {
        hlGuard.active = false;
        return -1;
    }
    if (st == LUA_YIELD)
    {
        hlGuard.active = false;
        hlclean(L, hl);
        return 0;
    }
    hlGuard.active = false;
    hlclean(L, hl);
    if (st != LUA_OK && st != -1)
    {
        int ne = lua_gettop(hl);
        if (ne > 0)
        {
            lua_rawcheckstack(L, ne);
            lua_xmove(hl, L, ne);
        }
        else
            lua_pushstring(L, ("oth: err"));
        lua_error(L);
        return 0;
    }
    int nr = lua_gettop(hl);
    if (nr > 0)
    {
        lua_rawcheckstack(L, nr);
        lua_xmove(hl, L, nr);
    }
    expandstacklimit(L, L->top);
    return nr;
}
static int H(lua_State* L)
{
    DWORD __exc = 0;
    __try
    {
        return H_impl(L);
    }
    __except (__exc = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    LOGF("Oth", "[SEH CRASH] H 0x%08X", __exc);
    luaL_error(L, "[SEH] H (0x%08X)", __exc);
    return 0;
}

static int HC_impl(lua_State* L, int status)
{
    lua_State* hl = nullptr;
    bool isProxyChild = false;
    bool pendingResume = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        isProxyChild = g_hp.count(L) > 0;
        if (!isProxyChild)
        {
            auto pi = g_ph.find(L);
            if (pi != g_ph.end())
                hl = pi->second;
            pendingResume = g_pn.count(L) > 0;
            if (pendingResume)
                g_pn.erase(L);
        }
    }
    if (isProxyChild)
        return lua_gettop(L);
    if (!hl)
        return 0;
    if (pendingResume)
    {
        expandstacklimit(L, L->top);
        int nr = lua_gettop(L);
        if (nr > 0)
        {
            lua_rawcheckstack(hl, nr);
            lua_xmove(L, hl, nr);
        }
        hl->baseCcalls++;
        int hs = lua_resume(hl, L, nr);
        hl->baseCcalls--;
        if (hl->ci && hl->ci->top < hl->top)
            hl->ci->top = hl->top;
        for (;;)
        {
            bool hasQueued = false;
            {
                std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
                hasQueued = g_rq.count(hl) > 0;
            }
            if (hs != LUA_YIELD || !hasQueued)
                break;
            hs = preq(L, hl);
            if (hs == -1)
                break;
            if (hl->ci && hl->ci->top < hl->top)
                hl->ci->top = hl->top;
        }
        if (L->status == LUA_YIELD || L->status == LUA_BREAK || L->status == SCHEDULED_REENTRY)
            return -1;
        if (hs == LUA_YIELD)
        {
            hlclean(L, hl);
            return 0;
        }
        hlclean(L, hl);
        if (hs != LUA_OK && hs != -1)
        {
            int ne = lua_gettop(hl);
            if (ne > 0)
            {
                lua_rawcheckstack(L, ne);
                lua_xmove(hl, L, ne);
            }
            else
                lua_pushstring(L, ("oth: aerr"));
            lua_error(L);
            return 0;
        }
        int n = lua_gettop(hl);
        if (n > 0)
        {
            lua_rawcheckstack(L, n);
            lua_xmove(hl, L, n);
        }
        return n;
    }
    int na = lua_gettop(L);
    if (na > 0)
    {
        lua_rawcheckstack(hl, na);
        lua_xmove(L, hl, na);
    }
    hl->baseCcalls++;
    int hs = lua_resume(hl, L, na);
    hl->baseCcalls--;
    if (hl->ci && hl->ci->top < hl->top)
        hl->ci->top = hl->top;
    if (L->status == LUA_YIELD || L->status == LUA_BREAK || L->status == SCHEDULED_REENTRY)
    {
        bool hasQueued = false;
        {
            std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
            hasQueued = g_rq.count(hl) > 0;
        }
        if (hasQueued)
            preq(L, hl);
        lua_rawcheckstack(L, 1);
        luaC_threadbarrier(L);
        L->top->value.gc = reinterpret_cast<GCObject*>(hl);
        L->top->tt = LUA_TTHREAD;
        ++L->top;
        const int newRef = lua_ref(L, -1);
        lua_pop(L, 1);
        int oldRef = LUA_NOREF;
        {
            std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
            auto pi = g_pr.find(L);
            if (pi != g_pr.end())
                oldRef = pi->second;
            g_pr[L] = newRef;
            g_ph[L] = hl;
        }
        if (oldRef != LUA_NOREF && oldRef != newRef)
            lua_unref(L, oldRef);
        return lua_yield(L, 0);
    }
    hlclean(L, hl);
    if (hs != LUA_OK)
    {
        int ne = lua_gettop(hl);
        if (ne > 0)
        {
            lua_rawcheckstack(L, ne);
            lua_xmove(hl, L, ne);
        }
        else
            lua_pushstring(L, ("oth: cerr"));
        lua_error(L);
        return 0;
    }
    int n = lua_gettop(hl);
    if (n > 0)
    {
        lua_rawcheckstack(L, n);
        lua_xmove(hl, L, n);
    }
    return n;
}
static int HC(lua_State* L, int status)
{
    DWORD __exc = 0;
    __try
    {
        return HC_impl(L, status);
    }
    __except (__exc = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    OutputDebugStringA(("[SEH CRASH] HC\n"));
    luaL_error(L, ("[SEH] HC (0x%08X)"), __exc);
    return 0;
}

int api_hook(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    Closure* original = clvalue(luaA_toobject(L, 1));
    Closure* hook = clvalue(luaA_toobject(L, 2));
    if (!original->isC)
        luaL_error(L, ("oth.hook: C closure expected"));
    if (hook->isC)
        luaL_error(L, ("oth.hook: Lua closure expected"));
    if (ihk(original))
    {
        dclean(L, original);
    }
    oclone(L, 1);
    Closure* oc = clvalue(luaA_toobject(L, -1));
    s_gc.prot(L, oc);
    lua_pop(L, 1);
    Closure* hp = owrap(L, 2);
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        g_oc[original] = oc;
        g_hk[original] = hp;
        if (!g_hf)
            g_hf = H;
    }
    Closures::HideClosure(L, oc, original);
    original->c.f = H;
    original->c.cont = HC;
    opush(L, original);
    return 1;
}

int api_unhook(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    Closure* c = clvalue(luaA_toobject(L, 1));
    if (!ihk(c))
    {
        lua_pushboolean(L, false);
        return 1;
    }
    dclean(L, c);
    lua_pushboolean(L, true);
    return 1;
}

int api_iht(lua_State* L)
{
    bool isHookThread = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        isHookThread = g_hp.count(L) > 0;
    }
    lua_pushboolean(L, isHookThread);
    return 1;
}

int api_got(lua_State* L)
{
    lua_State* parent = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto i = g_hp.find(L);
        if (i != g_hp.end())
            parent = i->second;
    }
    if (!parent)
    {
        lua_pushnil(L);
        return 1;
    }
    lua_rawcheckstack(L, 1);
    luaC_threadbarrier(L);
    L->top->value.gc = reinterpret_cast<GCObject*>(parent);
    L->top->tt = LUA_TTHREAD;
    ++L->top;
    return 1;
}

int api_grc(lua_State* L)
{
    Closure* callback = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto i = g_cb.find(L);
        if (i != g_cb.end())
            callback = i->second;
    }
    if (!callback || !alive(callback))
    {
        lua_pushnil(L);
        return 1;
    }
    lua_rawcheckstack(L, 2);
    luaC_threadbarrier(L);
    setclvalue(L, L->top++, callback);
    lua_pushcclosure(L, oproxy, nullptr, 1);
    return 1;
}

int api_ih(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    Closure* c = clvalue(luaA_toobject(L, 1));
    bool hooked = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        hooked = c && g_oc.count(c) > 0;
    }
    lua_pushboolean(L, hooked);
    return 1;
}

int api_gh(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    Closure* c = clvalue(luaA_toobject(L, 1));
    Closure* hook = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto hi = g_hk.find(c);
        if (hi != g_hk.end())
            hook = hi->second;
    }
    if (!hook || !alive(hook))
    {
        lua_pushnil(L);
        return 1;
    }
    opush(L, hook);
    return 1;
}

int api_rh(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    Closure* o = clvalue(luaA_toobject(L, 1));
    Closure* h = clvalue(luaA_toobject(L, 2));
    if (h->isC)
        luaL_error(L, ("Lua closure expected"));
    Closure* oldHook = nullptr;
    bool hooked = false;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        hooked = g_oc.find(o) != g_oc.end();
    }
    if (!hooked)
        luaL_error(L, ("not hooked"));
    Closure* np = owrap(L, 2);
    Closure* oldInner = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        auto hi = g_hk.find(o);
        if (hi != g_hk.end())
        {
            oldHook = hi->second;
            auto wi = s_wm.find(oldHook);
            if (wi != s_wm.end())
            {
                oldInner = wi->second;
                s_wm.erase(wi);
            }
        }
        g_hk[o] = np;
    }
    if (oldHook)
    {
        s_gc.unprot(L, oldHook);
        if (oldInner)
            s_gc.unprot(L, oldInner);
    }
    lua_pushboolean(L, true);
    return 1;
}

// trampoline_call(fn, fakeStack, options, ...): protected call returning
// (success, results...). options.env/identity/thread are honoured; the first
int tc(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    luaL_checktype(L, 2, LUA_TTABLE);
    if (lua_gettop(L) >= 3)
        luaL_checktype(L, 3, LUA_TTABLE);
    const int top = lua_gettop(L);

    std::vector<FakeFrameInfo> fakeFrames;
    {
        const int nFrames = static_cast<int>(lua_objlen(L, 2));
        for (int idx = 1; idx <= nFrames; ++idx)
        {
            lua_rawgeti(L, 2, idx);
            if (!lua_istable(L, -1))
                luaL_argerror(L, 2, ("fakeStack entries must be tables"));

            FakeFrameInfo info;
            lua_getfield(L, -1, "currentline");
            if (!lua_isnumber(L, -1))
                luaL_argerror(L, 2, ("fakeStack frame missing 'currentline' number"));
            info.line = static_cast<int>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            if (info.line < 2)
                info.line = 2;

            lua_getfield(L, -1, "name");
            if (lua_isstring(L, -1))
                info.name = lua_tostring(L, -1);
            lua_pop(L, 1);

            lua_getfield(L, -1, "func");
            if (!lua_isfunction(L, -1))
                luaL_argerror(L, 2, ("fakeStack frame missing 'func' function"));
            lua_pushvalue(L, -1);
            info.funcRef = lua_ref(L, -1);
            lua_pop(L, 1);

            if (info.name.empty() && info.funcRef != LUA_NOREF)
            {
                lua_Debug frameInfo;
                lua_getref(L, info.funcRef);
                if (lua_getinfo(L, -1, "n", &frameInfo) != 0 && frameInfo.name != nullptr)
                    info.name = frameInfo.name;
                lua_pop(L, 1);
            }
            if (info.name.empty())
                info.name = "FakeCaller";

            fakeFrames.push_back(std::move(info));
            // Pop the frame's function and the frame table itself; leaving
            // the table behind shifts lua_gettop and corrupts callArgs.
            lua_pop(L, 2);
        }
    }

    TrampolineCallState st{};
    lua_State* targetThread = nullptr;
    st.identityThread = L;
    bool hasCustomEnv = false;
    int scriptOptRef = LUA_NOREF;
    bool hasIdentityOpt = false;
    int requestedIdentity = 0;

    if (top >= 3 && lua_istable(L, 3))
    {
        lua_rawgetfield(L, 3, "thread");
        if (lua_isthread(L, -1))
        {
            st.requestedGameThread = true;
            lua_State* candidate = lua_tothread(L, -1);
            if (candidate && candidate != L && candidate->global == L->global)
                targetThread = candidate;
        }
        lua_pop(L, 1);

        lua_rawgetfield(L, 3, "env");
        if (lua_istable(L, -1))
            hasCustomEnv = true;
        lua_pop(L, 1);

        lua_rawgetfield(L, 3, "script");
        if (!lua_isnil(L, -1))
        {
            if (!lua_isuserdata(L, -1))
                luaL_argerror(L, 3, ("options.script must be a LuaSourceContainer"));
            lua_getfield(L, -1, "IsA");
            if (lua_isfunction(L, -1))
            {
                lua_pushvalue(L, -2);
                lua_pushstring(L, "LuaSourceContainer");
                const bool isScript = (lua_pcall(L, 2, 1, 0) == LUA_OK && lua_toboolean(L, -1) != 0);
                lua_pop(L, 1);
                if (!isScript)
                    luaL_argerror(L, 3, ("options.script must be a LuaSourceContainer"));
            }
            else
                lua_pop(L, 1);
            lua_pushvalue(L, -1);
            scriptOptRef = lua_ref(L, -1);
        }
        lua_pop(L, 1);

        lua_rawgetfield(L, 3, "identity");
        if (lua_isnumber(L, -1))
        {
            hasIdentityOpt = true;
            requestedIdentity = static_cast<int>(lua_tointeger(L, -1));
        }
        lua_pop(L, 1);
    }

    st.identityThread = targetThread ? targetThread : L;
    if (hasIdentityOpt && !targetThread && st.identityThread->userdata)
    {
        st.oldIdentity = st.identityThread->userdata->Identity;
        st.oldIdentityCaps = st.identityThread->userdata->Capabilities;
        st.identityThread->userdata->Identity = requestedIdentity;
        st.identityThread->userdata->Capabilities =
            requestedIdentity >= 7 ? MaxCapabilities
                                   : (0xFFFFFFFFFFFFFF00ULL | Roblox::GetCapabilities(&requestedIdentity));
        st.changedIdentity = true;

        st.newTlsIdentity = static_cast<uint64_t>(requestedIdentity);
        st.newTlsCaps = st.identityThread->userdata->Capabilities;
        st.changedTls = TryWriteTrampolineTlsPair(st.newTlsIdentity, st.newTlsCaps, st.oldTlsIdentity,
                                                  st.oldTlsCaps);
    }

    st.execThread = targetThread ? targetThread : L;
    st.callback = clvalue(luaA_toobject(L, 1));
    st.savedCallbackEnv = st.callback ? st.callback->env : nullptr;
    if (hasCustomEnv && top >= 3 && lua_istable(L, 3))
    {
        lua_rawgetfield(L, 3, "env");
        if (lua_istable(L, -1))
        {
            LuaTable* customEnvTbl = hvalue(luaA_toobject(L, -1));
            const int envIdx = lua_gettop(L);
            if (!lua_getmetatable(L, envIdx))
            {
                lua_newtable(L);
                if (st.savedCallbackEnv)
                {
                    luaC_threadbarrier(L);
                    sethvalue(L, L->top, st.savedCallbackEnv);
                    incr_top(L);
                    lua_setfield(L, -2, ("__index"));
                }
                else if (st.execThread && st.execThread->gt)
                {
                    luaC_threadbarrier(L);
                    sethvalue(L, L->top, st.execThread->gt);
                    incr_top(L);
                    lua_setfield(L, -2, ("__index"));
                }
                lua_setmetatable(L, envIdx);
                lua_pushvalue(L, envIdx);
                st.customEnvRef = lua_ref(L, -1);
                lua_pop(L, 1);
                st.clearEnvMetatable = true;
            }
            else
            {
                lua_pop(L, 1);
            }
            lua_setfenv(L, 1);
            st.restoreCallbackEnv = true;
            if (st.execThread && customEnvTbl)
            {
                st.savedThreadGt = st.execThread->gt;
                st.execThread->gt = customEnvTbl;
                luaC_objbarrier(st.execThread, st.execThread, customEnvTbl);
                st.restoreThreadGt = true;
            }
        }
        else
            lua_pop(L, 1);
    }

    if (!hasCustomEnv && st.callback &&
        ((!targetThread && scriptOptRef != LUA_NOREF) ||
         (targetThread && targetThread->userdata && !targetThread->userdata->Script.expired())))
    {
        lua_rawcheckstack(L, 5);
        lua_newtable(L);
        const int scriptEnvIdx = lua_gettop(L);
        lua_newtable(L);
        if (st.savedCallbackEnv)
        {
            luaC_threadbarrier(L);
            sethvalue(L, L->top, st.savedCallbackEnv);
            incr_top(L);
            lua_setfield(L, -2, ("__index"));
        }
        lua_setmetatable(L, scriptEnvIdx);
        if (scriptOptRef != LUA_NOREF)
            lua_getref(L, scriptOptRef);
        else
        {
            const auto script = *reinterpret_cast<std::shared_ptr<std::uintptr_t*>*>(&targetThread->userdata->Script);
            Roblox::InstanceBridge::SharedInstance(L, script);
        }
        lua_setfield(L, scriptEnvIdx, ("script"));
        lua_pushvalue(L, scriptEnvIdx);
        st.scriptEnvRef = lua_ref(L, -1);
        lua_pop(L, 1);

        st.callback->env = hvalue(luaA_toobject(L, scriptEnvIdx));
        luaC_objbarrier(L, st.callback, st.callback->env);
        st.restoreCallbackEnv = true;
        lua_pop(L, 1);
    }
    if (scriptOptRef != LUA_NOREF)
        lua_unref(L, scriptOptRef);

    uint64_t savedTargetCapabilities =
        targetThread && targetThread->userdata ? targetThread->userdata->Capabilities : 0;
    if (targetThread && targetThread->userdata && !hasIdentityOpt)
        targetThread->userdata->Capabilities = 0x3FFFFFFFFFFF00ULL;

    g_inTrampolineActive.fetch_add(1, std::memory_order_acq_rel);
    g_inTrampoline.store(true, std::memory_order_release);
    if (st.requestedGameThread)
        g_trampolineGameThread.fetch_add(1, std::memory_order_acq_rel);

    if (top >= 3)
        lua_remove(L, 3);
    if (top >= 2)
        lua_remove(L, 2);
    const int callArgs = lua_gettop(L) - 1;
    st.execThread = targetThread ? targetThread : L;
    st.hasFakeFrames = !fakeFrames.empty();
    if (st.hasFakeFrames)
    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        g_activeFakeFrames[st.execThread] = std::move(fakeFrames);
    }

    if (targetThread)
    {
        const uint8_t oldStatus = targetThread->status;
        // The target is a suspended game thread whose frame base is below its
        // stack top; track absolute stack slots so stale registers of that
        // frame are not returned as results.
        const StkId oldTopPtr = targetThread->top;
        const StkId oldBasePtr = targetThread->base;

        targetThread->status = 0;
        lua_rawcheckstack(targetThread, callArgs + 1);
        luaC_threadbarrier(targetThread);
        lua_pushvalue(L, 1);
        lua_xmove(L, targetThread, 1);
        for (int i = 2; i <= callArgs + 1; ++i)
        {
            lua_pushvalue(L, i);
            lua_xmove(L, targetThread, 1);
        }

        for (int i = 0; i <= callArgs; ++i)
            lua_remove(L, 1);
        const int status = lua_pcall(targetThread, callArgs, LUA_MULTRET, 0);

        const int produced = static_cast<int>(targetThread->top - oldTopPtr);
        if (produced > 0)
        {
            lua_rawcheckstack(L, produced);
            lua_xmove(targetThread, L, produced);
        }
        targetThread->top = oldTopPtr;
        targetThread->base = oldBasePtr;
        targetThread->status = oldStatus;
        if (targetThread->userdata && !hasIdentityOpt)
            targetThread->userdata->Capabilities = savedTargetCapabilities;
        CleanupTrampolineCallState(L, st);
        if (status != LUA_OK)
        {
            lua_pushboolean(L, false);
            lua_pushvalue(L, -2);
            return 2;
        }
        lua_pushboolean(L, true);
        lua_insert(L, 1);
        return lua_gettop(L);
    }

    {
        std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
        g_trampolineCallStates[L] = st;
    }
    return lua_pcallyieldable(L, callArgs, LUA_MULTRET, 0);
}

bool IsHookedClosure(Closure* c)
{
    std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
    return c && g_oc.count(c) > 0;
}
lua_CFunction GetOriginalCF(Closure* c)
{
    if (!c)
        return nullptr;
    std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
    auto it = g_oc.find(c);
    if (it != g_oc.end() && it->second)
        return it->second->c.f;
    return nullptr;
}

void register_lib(lua_State* L)
{
    lua_newtable(L);
    Environment->make_table_function(L, ("hook"), api_hook, Oth::funcnameinc++);
    Environment->make_table_function(L, ("unhook"), api_unhook, Oth::funcnameinc++);
    Environment->make_table_function(L, ("get_root_callback"), api_grc, Oth::funcnameinc++);
    Environment->make_table_function(L, ("is_hook_thread"), api_iht, Oth::funcnameinc++);
    Environment->make_table_function(L, ("get_original_thread"), api_got, Oth::funcnameinc++);
    Environment->make_table_function(L, ("is_hooked"), api_ih, Oth::funcnameinc++);
    Environment->make_table_function(L, ("get_hook"), api_gh, Oth::funcnameinc++);
    Environment->make_table_function(L, ("replace_hook"), api_rh, Oth::funcnameinc++);
    lua_setglobal(L, ("oth"));
    lua_pushcclosurek(L, tc, ("trampoline_call"), 0, tc_cont);
    Environment->TrackClosure(clvalue(index2addr(L, -1)));
    lua_setglobal(L, ("trampoline_call"));
    lua_pushcclosurek(L, tc, ("trampolinecall"), 0, tc_cont);
    Environment->TrackClosure(clvalue(index2addr(L, -1)));
    lua_setglobal(L, ("trampolinecall"));
}

void ResetLibrary()
{
    std::lock_guard<std::recursive_mutex> lock(g_othMapMutex);
    s_pg.inv();
    g_hf = nullptr;
    g_oc.clear();
    g_hk.clear();
    g_hp.clear();
    g_cb.clear();
    g_ph.clear();
    g_pr.clear();
    g_rq.clear();
    g_pn.clear();
    g_orig.clear();
    g_fwd.clear();
    s_wm.clear();
    s_gc.drop();
    g_activeFakeFrames.clear();
    g_trampolineCallStates.clear();
    g_borrowedUd.clear();
}
} // namespace Oth
