#include "core/scheduler/scheduler.hpp"

#include "client/env/env.hpp"
#include "client/env/hooks/hooks.hpp"
#include "client/env/libs/actor/actor.hpp"
#include "client/env/libs/closures/closures.hpp"
#include "client/env/libs/drawing/drawing.hpp"
#include "client/env/libs/drawing/helpers/immediate.hpp"
#include "client/env/libs/input/Input.hpp"
#include "client/env/libs/luaui/luaui.hpp"
#include "client/env/libs/misc/misc.hpp"
#include "client/env/libs/oth/oth.hpp"
#include "client/env/libs/raknet/raknet.hpp"
#include "client/env/libs/reflection/reflection.hpp"
#include "client/env/libs/script/script.hpp"
#include "client/env/libs/signals/signals.hpp"
#include "client/env/libs/websocket/websocket.hpp"
#include "client/env/yielding/yielding.hpp"
#include "core/autoexec/autoexec.hpp"
#include "core/diagnostics/health.hpp"
#include "core/diagnostics/log.hpp"
#include "core/execution/execution.hpp"
#include "core/features/feature_gates.hpp"
#include "core/globals.hpp"
#include "core/instances/instance_manager.hpp"
#include "core/roblox/security/xorstr.hpp"
#include "core/roblox/version_guard.hpp"
#include "renderer/ui/ui.hpp"
#include "utils/utils.hpp"

#include <Windows.h>

#include <TlHelp32.h>
#include <d3d11.h>
#include <imgui.h>
#include <imgui/addons/TextEditor.h>
#include <imgui/addons/imgui_notify.h>
#include <imgui/backends/imgui_impl_dx11.h>
#include <imgui/backends/imgui_impl_win32.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <lfunc.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace
{
thread_local std::string LastSchedulerError;
thread_local const char* InitializationPhase = "not started";

// Snapshot of the fault that aborted an InitializeGame attempt. GetExceptionInformation
// is only valid inside the __except filter, so the filter copies what the report needs:
// the faulting instruction pointer and, for access violations, the target address.
struct InitExceptionInfo
{
    unsigned long Code = 0;
    void* Address = nullptr;
    unsigned long long AccessAddress = 0;
    bool HasAccessAddress = false;
};
thread_local InitExceptionInfo g_LastInitException{};

static int FilterInitException(EXCEPTION_POINTERS* Pointers)
{
    g_LastInitException = {};
    if (Pointers && Pointers->ExceptionRecord)
    {
        const EXCEPTION_RECORD* Record = Pointers->ExceptionRecord;
        g_LastInitException.Code = Record->ExceptionCode;
        g_LastInitException.Address = Record->ExceptionAddress;
        if ((Record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
             Record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
            Record->NumberParameters >= 2)
        {
            g_LastInitException.AccessAddress = Record->ExceptionInformation[1];
            g_LastInitException.HasAccessAddress = true;
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void ReportSchedulerError(const char* Message)
{
    if (LastSchedulerError == Message)
        return;

    LastSchedulerError = Message;
    LOGF("TaskScheduler", "%s", Message);
}

static std::atomic<int> g_skippedExecuteFaults{0};
static std::atomic<uint64_t> g_skippedExecuteGeneration{0};
static std::atomic<bool> g_crashShieldInstalled{false};
// Set while the step hook runs the game job; SkipExecuteFault only fires then.
static std::atomic<bool> g_InStepHook{false};

static bool IsExecutableAddress(uintptr_t Address)
{
    MEMORY_BASIC_INFORMATION Mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(Address), &Mbi, sizeof(Mbi)) || Mbi.State != MEM_COMMIT)
        return false;
    const DWORD Protect = Mbi.Protect;
    return (Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

// Heavy hooking (e.g. spy tooling) can make the client's Luau JIT call a
// native target that has since been freed, which faults as an execute access
// violation. Instead of taking the whole game down, emulate a return from that
// stray call so execution continues at the caller. Scoped to the step hook:
// faults on renderer/network/loader threads are real bugs and must not be
// swallowed.
static LONG CALLBACK SkipExecuteFault(PEXCEPTION_POINTERS Info)
{
    auto* Rec = Info ? Info->ExceptionRecord : nullptr;
    auto* Ctx = Info ? Info->ContextRecord : nullptr;
    if (!Rec || !Ctx || Rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;
    if (Rec->NumberParameters < 2 || Rec->ExceptionInformation[0] != 8) // 8 == execute fault
        return EXCEPTION_CONTINUE_SEARCH;
    if (!g_InStepHook.load(std::memory_order_acquire))
        return EXCEPTION_CONTINUE_SEARCH;

    // The skip budget is per state generation: without the reset, a long
    // session exhausted 512 skips and the shield silently died for the rest
    // of the run.
    const uint64_t generation = Shared::StateGeneration.load(std::memory_order_relaxed);
    if (g_skippedExecuteGeneration.load(std::memory_order_relaxed) != generation)
    {
        g_skippedExecuteGeneration.store(generation, std::memory_order_relaxed);
        g_skippedExecuteFaults.store(0, std::memory_order_relaxed);
    }
    if (g_skippedExecuteFaults.load(std::memory_order_relaxed) > 512)
        return EXCEPTION_CONTINUE_SEARCH;

    const uintptr_t Target = static_cast<uintptr_t>(Rec->ExceptionInformation[1]);
    if (Ctx->Rip != Target)
        return EXCEPTION_CONTINUE_SEARCH;

    uintptr_t ReturnAddress = 0;
    __try
    {
        ReturnAddress = *reinterpret_cast<uintptr_t*>(Ctx->Rsp);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (!IsExecutableAddress(ReturnAddress))
        return EXCEPTION_CONTINUE_SEARCH;

    const int skipped = g_skippedExecuteFaults.fetch_add(1, std::memory_order_relaxed) + 1;
    // OutputDebugStringA only: LOGF takes locks and this runs at the fault
    // site, possibly while the faulting thread holds one.
    char skipLine[160];
    snprintf(skipLine, sizeof(skipLine), "[CrashShield] skipped execute fault #%d target=0x%llX ret=0x%llX\n", skipped,
             static_cast<unsigned long long>(Target), static_cast<unsigned long long>(ReturnAddress));
    OutputDebugStringA(skipLine);
    Ctx->Rip = ReturnAddress;
    Ctx->Rsp += sizeof(uintptr_t);
    Ctx->Rax = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}
} // namespace

void task_scheduler::SetProtoCapabilities(Proto* Root, uintptr_t* Capabilities)
{
    if (!Root)
        return;

    std::vector<Proto*> Pending{Root};
    while (!Pending.empty())
    {
        Proto* Current = Pending.back();
        Pending.pop_back();
        if (!Current)
            continue;

        Current->userdata = Capabilities;
        if (Current->sizep < 0 || Current->sizep > 100000 || (!Current->p && Current->sizep != 0))
            continue;

        for (int Index = 0; Index < Current->sizep; ++Index)
            if (Current->p[Index])
                Pending.push_back(Current->p[Index]);
    }
}

void task_scheduler::SetThreadCapabilities(lua_State* L, int Level, uintptr_t Capabilities)
{
    if (!L || !L->userdata)
        return;

    L->userdata->Identity = Level;
    L->userdata->Capabilities = Capabilities;
}

void task_scheduler::SetIdentity(lua_State* Thread, int Identity, bool IsInstance)
{
    if (!Thread)
    {
        return;
    }
    if (!Thread->userdata)
    {
        return;
    }

    RobloxExtraSpace* basedData = reinterpret_cast<RobloxExtraSpace*>(Thread->userdata);
    const uintptr_t Capabilities = Offsets::Capabilities::GetCapabilities
                                       ? static_cast<uintptr_t>(Roblox::GetCapabilities(&Identity))
                                       : 0;
    basedData->Identity = Identity;
    basedData->Capabilities = Capabilities;

    if (IsInstance)
    {
        __try
        {
            uintptr_t raw = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
            if (!raw || raw > 0xFFFFFFFFFFFF)
                return;
            uintptr_t IdentityStructure = Roblox::GetIdentityStruct(raw);
            if (!IdentityStructure)
                return;
            // The client stores the identity as a full word at offset 0; the
            // step hook and signal dispatch save/restore all 8 bytes as a pair.
            *reinterpret_cast<uint64_t*>(IdentityStructure) = static_cast<uint64_t>(Identity);
            *reinterpret_cast<uintptr_t*>(IdentityStructure + Offsets::Capabilities::Capabilities) = Capabilities;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }
}

uintptr_t task_scheduler::GetDataModel()
{
    __try
    {
        uintptr_t FakeDataModel = *reinterpret_cast<uintptr_t*>(Offsets::DataModel::FakeDataModelPointer);
        if (!FakeDataModel)
            return 0;
        return *reinterpret_cast<uintptr_t*>(FakeDataModel + Offsets::DataModel::FakeDataModelToDataModel);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

uintptr_t task_scheduler::GetScriptContext(uintptr_t DataModel)
{
    if (!DataModel)
        return 0;
    __try
    {
        const auto lookup = [DataModel]()
        { return task_scheduler::GetJobByTypeName("WaitingHybridScriptsJob", DataModel); };
        const uintptr_t Job = lookup();
        if (!Job)
        {
            ReportSchedulerError("ScriptContext lookup: waiting hybrid job is missing");
            return 0;
        }
        const uintptr_t Context = *reinterpret_cast<uintptr_t*>(Job + ClientOffsets::jobs_offsets::scriptContext);
        if (!Context)
        {
            ReportSchedulerError("ScriptContext lookup: job context is null");
            return 0;
        }
        const uintptr_t ContextDataModel =
            *reinterpret_cast<uintptr_t*>(Context + ClientOffsets::ScriptContext::DataModel);
        if (ContextDataModel != DataModel &&
            ContextDataModel + ClientOffsets::DataModel::InstanceSubobject != DataModel)
        {
            char Message[256]{};
            snprintf(Message, sizeof(Message),
                     "ScriptContext DataModel mismatch: job=%p context=%p contextDataModel=%p expected=%p",
                     reinterpret_cast<void*>(Job), reinterpret_cast<void*>(Context),
                     reinterpret_cast<void*>(ContextDataModel), reinterpret_cast<void*>(DataModel));
            ReportSchedulerError(Message);
            return 0;
        }
        return Context;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ReportSchedulerError("ScriptContext lookup raised a memory exception");
        return 0;
    }
}

inline bool CheckMemory(uintptr_t address)
{
    if (address < 0x10000 || address > 0x7FFFFFFFFFFF)
        return false;

    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(reinterpret_cast<void*>(address), &mbi, sizeof(mbi)) == 0)
        return false;

    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD) || mbi.State != MEM_COMMIT)
        return false;

    return true;
}

inline lua_State* GetLuaStateForInstance(uintptr_t sc)
{
    if (!sc)
        return nullptr;
    __try
    {
        uintptr_t identity = 2;
        uintptr_t script = 0;
        lua_State* state = Roblox::GetLuaStateForInstance(sc, &identity, &script);
        if (!state || !CheckMemory(reinterpret_cast<uintptr_t>(state)) || state->tt != LUA_TTHREAD || !state->global)
            return nullptr;
        return state;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return nullptr;
    }
}

// Scoped ScriptContext require bypass. The client-wide byte that lets a
// sandboxed thread require a game module is flipped on only while one of our
// own threads (identity 8) is inside require(), then restored to whatever it
// was. Between calls the byte reads clear, so memory-sampling integrity checks
// never see a lifted flag. The wrapper is a C function-pointer swap on the
// shared `require` closure, so it survives yielding/deferred callbacks that a
// per-thread Lua wrapper never saw, and it stays a C closure to reflection.
static std::recursive_mutex g_RequireBypassMutex;
static lua_CFunction g_OriginalRequireFunction = nullptr;
static uintptr_t g_RequireScriptContext = 0;

// Per-call require state. A yieldable require suspends the outer Lua frame, so
// the bypass byte and the original continuation must be tracked per lua_State
// and per call-frame depth until ScopedRequireContinuation runs. Bypass
// ownership is reference-counted because two threads can overlap requires on
// the same ScriptContext; the byte is only restored when the last one leaves.
struct RequirePendingEntry
{
    uint64_t generation = 0;
    int frameDepth = -1;
    bool bypassed = false;
};

struct RequirePassThroughEntry
{
    uint64_t generation = 0;
    int frameDepth = -1;
    ptrdiff_t topOffset = 0;
};

static std::unordered_map<lua_State*, std::vector<RequirePendingEntry>> g_RequirePending;
static std::unordered_map<lua_State*, std::vector<RequirePassThroughEntry>> g_RequirePassThroughTops;
static std::unordered_map<Closure*, lua_Continuation> g_RequireOriginalConts;
static BOOLEAN* g_RequireBypassAddress = nullptr;
static BOOLEAN g_RequireBypassOriginal = FALSE;
static uint32_t g_RequireBypassActive = 0;

static bool ReadRequireBypassByte(BOOLEAN* Address, BOOLEAN& Out)
{
    if (!Address || !CheckMemory(reinterpret_cast<uintptr_t>(Address)))
        return false;
    __try
    {
        Out = *Address;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static bool WriteRequireBypassByte(BOOLEAN* Address, BOOLEAN Value)
{
    if (!Address || !CheckMemory(reinterpret_cast<uintptr_t>(Address)))
        return false;
    __try
    {
        *Address = Value;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static int CurrentRequireFrameDepth(lua_State* L)
{
    if (!L || !L->ci || !L->base_ci)
        return -1;
    return static_cast<int>(L->ci - L->base_ci);
}

static void PushRequirePendingLocked(lua_State* L, int FrameDepth)
{
    const uint64_t Generation = Shared::StateGeneration.load(std::memory_order_acquire);
    auto& Entries = g_RequirePending[L];
    Entries.erase(std::remove_if(Entries.begin(), Entries.end(), [Generation](const RequirePendingEntry& Entry) {
        return Entry.generation != Generation;
    }), Entries.end());

    RequirePendingEntry Entry;
    Entry.generation = Generation;
    Entry.frameDepth = FrameDepth;
    if (g_RequireScriptContext)
    {
        BOOLEAN* Address = reinterpret_cast<BOOLEAN*>(g_RequireScriptContext + Offsets::ExtraSpace::RequireBypass);
        if (g_RequireBypassActive > 0 && g_RequireBypassAddress == Address)
        {
            ++g_RequireBypassActive;
            Entry.bypassed = true;
        }
        else if (g_RequireBypassActive == 0)
        {
            BOOLEAN Previous = FALSE;
            if (ReadRequireBypassByte(Address, Previous) && WriteRequireBypassByte(Address, TRUE))
            {
                g_RequireBypassAddress = Address;
                g_RequireBypassOriginal = Previous;
                g_RequireBypassActive = 1;
                Entry.bypassed = true;
            }
        }
    }
    Entries.push_back(Entry);
}

static bool PopRequirePendingLocked(lua_State* L, int FrameDepth)
{
    const uint64_t Generation = Shared::StateGeneration.load(std::memory_order_acquire);
    auto It = g_RequirePending.find(L);
    if (It == g_RequirePending.end())
        return false;
    auto& Entries = It->second;
    bool Found = false;
    while (!Entries.empty())
    {
        RequirePendingEntry Entry = Entries.back();
        if (Entry.generation != Generation)
        {
            Entries.pop_back();
            continue;
        }
        if (Entry.frameDepth != FrameDepth)
            break;
        Entries.pop_back();
        Found = true;
        if (Entry.bypassed && g_RequireBypassActive > 0)
        {
            --g_RequireBypassActive;
            if (g_RequireBypassActive == 0)
            {
                if (g_RequireBypassAddress)
                    WriteRequireBypassByte(g_RequireBypassAddress, g_RequireBypassOriginal);
                g_RequireBypassAddress = nullptr;
                g_RequireBypassOriginal = FALSE;
            }
        }
        break;
    }
    if (Entries.empty())
        g_RequirePending.erase(It);
    return Found;
}

static void PushRequirePassThroughLocked(lua_State* L, int FrameDepth)
{
    const uint64_t Generation = Shared::StateGeneration.load(std::memory_order_acquire);
    auto& Entries = g_RequirePassThroughTops[L];
    Entries.erase(std::remove_if(Entries.begin(), Entries.end(), [Generation](const RequirePassThroughEntry& Entry) {
        return Entry.generation != Generation;
    }), Entries.end());

    RequirePassThroughEntry Entry;
    Entry.generation = Generation;
    Entry.frameDepth = FrameDepth;
    Entry.topOffset = L->top - L->stack;
    Entries.push_back(Entry);
}

static bool PopRequirePassThroughLocked(lua_State* L, int FrameDepth, ptrdiff_t& TopOffset)
{
    const uint64_t Generation = Shared::StateGeneration.load(std::memory_order_acquire);
    auto It = g_RequirePassThroughTops.find(L);
    if (It == g_RequirePassThroughTops.end())
        return false;
    auto& Entries = It->second;
    bool Found = false;
    while (!Entries.empty())
    {
        RequirePassThroughEntry Entry = Entries.back();
        if (Entry.generation != Generation)
        {
            Entries.pop_back();
            continue;
        }
        if (Entry.frameDepth != FrameDepth)
            break;
        Entries.pop_back();
        TopOffset = Entry.topOffset;
        Found = true;
        break;
    }
    if (Entries.empty())
        g_RequirePassThroughTops.erase(It);
    return Found;
}

static void ResetScopedRequireState()
{
    std::lock_guard<std::recursive_mutex> lock(g_RequireBypassMutex);
    if (g_RequireBypassActive > 0 && g_RequireBypassAddress)
        WriteRequireBypassByte(g_RequireBypassAddress, g_RequireBypassOriginal);
    g_RequireBypassActive = 0;
    g_RequireBypassAddress = nullptr;
    g_RequireBypassOriginal = FALSE;
    g_RequirePending.clear();
    g_RequirePassThroughTops.clear();
    g_RequireOriginalConts.clear();
    g_OriginalRequireFunction = nullptr;
    g_RequireScriptContext = 0;
}

// Runs when a require call either completes synchronously inside
// lua_pcallyieldable or is resumed after a yield. Executor entries restore the
// bypass byte first and propagate errors; game pass-through entries forward to
// the original closure continuation (or emulate the null-continuation return).
static int ScopedRequireContinuation(lua_State* L, int Status)
{
    if (!L)
        return 0;
    const int FrameDepth = CurrentRequireFrameDepth(L);
    bool ExecutorEntry = false;
    {
        std::lock_guard<std::recursive_mutex> Lock(g_RequireBypassMutex);
        ExecutorEntry = PopRequirePendingLocked(L, FrameDepth);
    }
    if (ExecutorEntry)
    {
        if (Status != LUA_OK)
        {
            // luaD_pcall left the error object at the top of this frame.
            lua_error(L);
            return 0;
        }
        return lua_gettop(L);
    }

    lua_Continuation OriginalCont = nullptr;
    ptrdiff_t SavedTop = 0;
    bool HaveSavedTop = false;
    {
        std::lock_guard<std::recursive_mutex> Lock(g_RequireBypassMutex);
        if (L->ci > L->base_ci && L->ci->func && ttisfunction(L->ci->func))
        {
            Closure* Self = clvalue(L->ci->func);
            auto It = g_RequireOriginalConts.find(Self);
            if (It != g_RequireOriginalConts.end())
                OriginalCont = It->second;
        }
        HaveSavedTop = PopRequirePassThroughLocked(L, FrameDepth, SavedTop);
    }
    if (OriginalCont)
        return OriginalCont(L, Status);
    if (Status != LUA_OK)
    {
        if (lua_gettop(L) <= 0)
            lua_pushliteral(L, "require failed");
        lua_error(L);
        return 0;
    }
    if (!HaveSavedTop)
        return 0;
    const ptrdiff_t Produced = L->top - (L->stack + SavedTop);
    return Produced > 0 ? static_cast<int>(Produced) : 0;
}

static int ScopedRequireDispatch(lua_State* L)
{
    if (!L)
        return 0;
    const int EntryDepth = CurrentRequireFrameDepth(L);
    const bool FromExecutor = L->userdata && L->userdata->Identity >= 8;
    if (!FromExecutor)
    {
        // The require closure is shared with the game's script environments, so
        // ordinary game calls land here too. Delegate straight to Roblox's C
        // function: wrapping it in lua_pcall (which is not yieldable) made every
        // module require fail with "thread is not yieldable". Our continuation
        // forwards to the original closure continuation saved at install.
        lua_CFunction Original = nullptr;
        {
            std::lock_guard<std::recursive_mutex> Lock(g_RequireBypassMutex);
            Original = g_OriginalRequireFunction;
        }
        if (!Original)
        {
            lua_pushliteral(L, "require is unavailable");
            lua_error(L);
            return 0;
        }
        const int Result = Original(L);
        if (Result < 0 || L->status == LUA_YIELD || L->status == SCHEDULED_REENTRY || L->status == LUA_BREAK)
        {
            std::lock_guard<std::recursive_mutex> Lock(g_RequireBypassMutex);
            PushRequirePassThroughLocked(L, EntryDepth);
        }
        return Result;
    }

    lua_CFunction Original = nullptr;
    lua_Continuation OriginalCont = nullptr;
    Closure* Self = nullptr;
    if (L->ci > L->base_ci && L->ci->func && ttisfunction(L->ci->func))
        Self = clvalue(L->ci->func);
    {
        std::lock_guard<std::recursive_mutex> Lock(g_RequireBypassMutex);
        Original = g_OriginalRequireFunction;
        if (Self)
        {
            auto [It, Inserted] = g_RequireOriginalConts.try_emplace(Self, nullptr);
            if (Inserted && Self->c.cont != ScopedRequireContinuation)
                It->second = Self->c.cont;
            OriginalCont = It->second;
            Self->c.cont = ScopedRequireContinuation;
        }
    }
    if (!Original)
    {
        lua_pushliteral(L, "require is unavailable");
        lua_error(L);
        return 0;
    }

    {
        std::lock_guard<std::recursive_mutex> Lock(g_RequireBypassMutex);
        PushRequirePendingLocked(L, EntryDepth);
    }

    const int Nargs = lua_gettop(L);
    lua_rawcheckstack(L, 1);
    Closure* Inner = nullptr;
    if (Self)
    {
        Inner = luaF_newCclosure(L, Self->nupvalues, Self->env);
        Inner->stacksize = Self->stacksize;
        Inner->preload = Self->preload;
        Inner->c.f = Original;
        Inner->c.cont = OriginalCont;
        Inner->c.debugname = Self->c.debugname;
        for (int i = 0; i < Self->nupvalues; ++i)
            setobj2n(L, &Inner->c.upvals[i], &Self->c.upvals[i]);
    }
    else
    {
        Inner = luaF_newCclosure(L, 0, L->gt);
        Inner->c.f = Original;
        Inner->c.cont = OriginalCont;
    }
    Closures::push_closure(L, Inner);
    lua_insert(L, 1);

    // Yieldable protected call: errors and yields both reach
    // ScopedRequireContinuation, which restores the bypass byte before
    // rethrowing or returning results.
    return lua_pcallyieldable(L, Nargs, LUA_MULTRET, 0);
}

static void InstallScopedRequire(lua_State* L)
{
    if (!L || !L->gt)
        return;

    std::lock_guard<std::recursive_mutex> lock(g_RequireBypassMutex);
    g_RequireScriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);

    const int Top = lua_gettop(L);
    lua_getglobal(L, "require");
    if (lua_isfunction(L, -1))
    {
        Closure* Require = clvalue(luaA_toobject(L, -1));
        if (Require && Require->isC)
        {
            if (Require->c.f == ScopedRequireDispatch)
            {
                // Re-installing on a state that already carries the wrapper must
                // keep the original C function and continuation captured first.
                auto [It, Inserted] = g_RequireOriginalConts.try_emplace(Require, nullptr);
                if (Inserted && Require->c.cont != ScopedRequireContinuation)
                    It->second = Require->c.cont;
                Require->c.cont = ScopedRequireContinuation;
            }
            else
            {
                g_OriginalRequireFunction = Require->c.f;
                g_RequireOriginalConts[Require] = Require->c.cont;
                Require->c.f = ScopedRequireDispatch;
                Require->c.cont = ScopedRequireContinuation;
            }
        }
    }
    lua_settop(L, Top);
}

lua_State* task_scheduler::GetLuaState(uintptr_t ScriptContext, uintptr_t Identity, uintptr_t Script)
{
    return Roblox::GetLuaStateForInstance(ScriptContext, &Identity, &Script);
}

static bool IsGameLoaded(uintptr_t Datamodel)
{
    if (!Datamodel)
        return 0;
    __try
    {
        return *reinterpret_cast<int64_t*>(Datamodel + ClientOffsets::DataModel::PlaceId) > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

static void InvokeExecutionCallback(const Execution::ResultCallback& Callback, const Execution::Result& Result)
{
    if (!Callback)
        return;
    try
    {
        Callback(Result);
    }
    catch (...)
    {
    }
}

// Whole queue per tick: handing out one script per step made a batch of N
// scripts cost N frames before the last one even loaded.
static void DrainExecutionQueue(lua_State* L)
{
    std::vector<std::string> PendingSource;
    std::vector<Shared::CompiledExecutionRequest> PendingBytecode;
    {
        std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
        if (!L || (Shared::ExecutionRequests.empty() && Shared::CompiledExecutionRequests.empty()))
            return;

        PendingSource.swap(Shared::ExecutionRequests);
        PendingBytecode.swap(Shared::CompiledExecutionRequests);
    }

    std::vector<std::pair<Execution::ResultCallback, Execution::Result>> Completions;
    Completions.reserve(PendingBytecode.size());
    for (auto& Request : PendingBytecode)
    {
        if (Request.Bytecode.empty())
        {
            // Still complete the caller's callback: skipping it left tracked
            // executions waiting forever.
            if (Request.Callback)
            {
                Execution::Result emptyResult;
                emptyResult.code = Execution::ResultCode::CompileFailed;
                emptyResult.error = "empty bytecode";
                Completions.emplace_back(std::move(Request.Callback), std::move(emptyResult));
            }
            continue;
        }
        if (!Request.Callback)
        {
            try
            {
                Execution::ExecuteBytecode(L, Request.Bytecode, Request.Compile);
            }
            catch (const std::exception& error)
            {
                LOGF("TaskScheduler", "Untracked execution raised: %s", error.what());
            }
            catch (...)
            {
                LOGF("TaskScheduler", "Untracked execution raised an unknown exception");
            }
        }
        else
        {
            try
            {
                Execution::Result Result = Execution::ExecuteBytecodeDetailed(L, Request.Bytecode, Request.Compile);
                Completions.emplace_back(std::move(Request.Callback), std::move(Result));
            }
            catch (const std::exception& error)
            {
                Execution::Result Result;
                Result.code = Execution::ResultCode::RuntimeFailed;
                Result.error = std::string("execution exception: ") + error.what();
                Completions.emplace_back(std::move(Request.Callback), std::move(Result));
            }
            catch (...)
            {
                Execution::Result Result;
                Result.code = Execution::ResultCode::RuntimeFailed;
                Result.error = "execution raised an unknown exception";
                Completions.emplace_back(std::move(Request.Callback), std::move(Result));
            }
        }
    }
    for (std::string& Script : PendingSource)
    {
        if (Script.empty())
            continue;
        try
        {
            Execution::ExecuteScript(L, std::move(Script));
        }
        catch (const std::exception& error)
        {
            LOGF("TaskScheduler", "Source execution raised: %s", error.what());
        }
        catch (...)
        {
            LOGF("TaskScheduler", "Source execution raised an unknown exception");
        }
    }
    for (auto& Completion : Completions)
        InvokeExecutionCallback(Completion.first, Completion.second);
}

static void RefreshInstanceSessionInfo(lua_State* L, uint64_t* outPlaceId = nullptr);

int ScriptsHandler(lua_State* L)
{
    lua_State* BoundExecutorThread = static_cast<lua_State*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!BoundExecutorThread || BoundExecutorThread != Shared::ExploitThread)
        return 0;

    static ULONGLONG s_lastSessionPollMs = 0;
    const ULONGLONG nowMs = GetTickCount64();
    if (nowMs - s_lastSessionPollMs >= 2000)
    {
        s_lastSessionPollMs = nowMs;
        const auto self = Instances::GetSelf();
        if (self.username.empty() || self.placeId == 0 || self.jobId.empty())
            RefreshInstanceSessionInfo(BoundExecutorThread, nullptr);
    }

    DrainExecutionQueue(BoundExecutorThread);

    Raknet::ProcessCallbacks(BoundExecutorThread);

    Yielding::RunYield();

    return 0;
}

static void RestoreJobVtableSafely()
{
    __try
    {
        if (Shared::LastWaitingHybridScriptsJob && Shared::OriginalHybridJobVtable &&
            CheckMemory(Shared::LastWaitingHybridScriptsJob) &&
            *reinterpret_cast<uintptr_t**>(Shared::LastWaitingHybridScriptsJob) == Shared::HybridJobVtable)
        {
            *reinterpret_cast<uintptr_t**>(Shared::LastWaitingHybridScriptsJob) = Shared::OriginalHybridJobVtable;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static std::mutex g_StepHookMutex;
static int g_InitExceptionCount = 0;
constexpr int kMaxInitExceptions = 3;

static std::atomic<uint64_t> g_LastStepTickMs{0};
static std::atomic<DWORD> g_StepThreadId{0};
static std::atomic<const char*> g_StepPhase{"idle"};
static std::atomic<bool> g_WatchdogStarted{false};

static void DescribeAddress(uintptr_t addr, char* out, size_t outSize)
{
    HMODULE mod = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(addr), &mod) &&
        mod)
    {
        char path[MAX_PATH]{};
        GetModuleFileNameA(mod, path, MAX_PATH);
        const char* base = strrchr(path, '\\');
        base = base ? base + 1 : path;
        snprintf(out, outSize, "%s+0x%llX", base,
                 static_cast<unsigned long long>(addr - reinterpret_cast<uintptr_t>(mod)));
        return;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) && mbi.AllocationBase)
    {
        snprintf(out, outSize, "alloc(0x%p)+0x%llX", mbi.AllocationBase,
                 static_cast<unsigned long long>(addr - reinterpret_cast<uintptr_t>(mbi.AllocationBase)));
        return;
    }
    snprintf(out, outSize, "unknown");
}

static bool TryDumpLuaStateStack(uintptr_t cand, char* out, size_t outSize)
{
    if (!CheckMemory(cand) || !CheckMemory(cand + sizeof(lua_State)))
        return false;
    __try
    {
        auto* L = reinterpret_cast<lua_State*>(cand);
        if (L->tt != LUA_TTHREAD)
            return false;
        if (!L->global || !CheckMemory(reinterpret_cast<uintptr_t>(L->global)))
            return false;
        if (!L->base_ci || !L->ci || L->ci < L->base_ci || (L->ci - L->base_ci) > 512)
            return false;
        if (!CheckMemory(reinterpret_cast<uintptr_t>(L->ci)))
            return false;

        size_t pos = 0;
        pos += static_cast<size_t>(snprintf(out + pos, outSize - pos, "L=%p depth=%td [", L, L->ci - L->base_ci));
        int frames = 0;
        for (CallInfo* ci = L->ci; ci >= L->base_ci && frames < 12 && pos + 64 < outSize; --ci, ++frames)
        {
            if (!CheckMemory(reinterpret_cast<uintptr_t>(ci)) || !ci->func ||
                !CheckMemory(reinterpret_cast<uintptr_t>(ci->func)))
                break;
            if (!ttisfunction(ci->func))
                continue;
            Closure* cl = clvalue(ci->func);
            if (!cl || !CheckMemory(reinterpret_cast<uintptr_t>(cl)))
                continue;
            if (cl->isC)
            {
                TString* dnTs = static_cast<TString*>(cl->c.debugname);
                const char* dn = (dnTs && CheckMemory(reinterpret_cast<uintptr_t>(dnTs))) ? getstr(dnTs) : "?";
                char fdesc[64]{};
                DescribeAddress(reinterpret_cast<uintptr_t>(static_cast<lua_CFunction>(cl->c.f)), fdesc, sizeof(fdesc));
                pos += static_cast<size_t>(snprintf(out + pos, outSize - pos, "C:%s(%s) <- ", dn, fdesc));
            }
            else
            {
                Proto* p = cl->l.p;
                if (p && CheckMemory(reinterpret_cast<uintptr_t>(p)))
                {
                    TString* srcTs = static_cast<TString*>(p->source);
                    const char* src = (srcTs && CheckMemory(reinterpret_cast<uintptr_t>(srcTs))) ? getstr(srcTs) : "?";
                    TString* dnTs = static_cast<TString*>(p->debugname);
                    const char* dn = (dnTs && CheckMemory(reinterpret_cast<uintptr_t>(dnTs))) ? getstr(dnTs) : "";
                    int pc = -1;
                    Instruction* code = static_cast<Instruction*>(p->code);
                    if (ci->savedpc && code && ci->savedpc >= code && (ci->savedpc - code) < p->sizecode)
                        pc = static_cast<int>(ci->savedpc - code);
                    pos += static_cast<size_t>(
                        snprintf(out + pos, outSize - pos, "L:%s:%d(%s)@pc=%d <- ", src, p->linedefined, dn, pc));
                }
            }
        }
        if (pos + 2 < outSize)
            snprintf(out + pos, outSize - pos, "]");
        if (L->ci && L->ci->base && L->top && L->top > L->ci->base && pos + 32 < outSize)
        {
            pos = strlen(out);
            pos += static_cast<size_t>(snprintf(out + pos, outSize - pos, " vals=["));
            int n = 0;
            for (TValue* v = L->ci->base; v < L->top && n < 10 && pos + 32 < outSize; ++v, ++n)
            {
                if (!CheckMemory(reinterpret_cast<uintptr_t>(v)))
                    break;
                if (v->tt == LUA_TNUMBER)
                    pos += static_cast<size_t>(snprintf(out + pos, outSize - pos, "%.4g,", v->value.n));
                else if (v->tt == LUA_TSTRING && v->value.gc && CheckMemory(reinterpret_cast<uintptr_t>(v->value.gc)))
                    pos += static_cast<size_t>(snprintf(out + pos, outSize - pos, "\"%.16s\",",
                                                        getstr(reinterpret_cast<TString*>(v->value.gc))));
                else
                    pos += static_cast<size_t>(snprintf(out + pos, outSize - pos, "t%d,", v->tt));
            }
            if (pos + 2 < outSize)
                snprintf(out + pos, outSize - pos, "]");
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static void DumpLuaStackFromContext(const CONTEXT& ctx, DWORD tid)
{
    const uintptr_t regs[] = {
        ctx.Rax, ctx.Rbx, ctx.Rcx, ctx.Rdx, ctx.Rsi, ctx.Rdi, ctx.Rbp, ctx.Rsp,
        ctx.R8,  ctx.R9,  ctx.R10, ctx.R11, ctx.R12, ctx.R13, ctx.R14, ctx.R15,
    };
    char buf[1024]{};
    for (uintptr_t r : regs)
    {
        if (TryDumpLuaStateStack(r, buf, sizeof(buf)))
        {
            LOGF("Watchdog", "  LuaStack(reg) tid=%lu %s", static_cast<unsigned long>(tid), buf);
            return;
        }
    }
    if (ctx.Rsp > 0x10000)
    {
        const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(ctx.Rsp);
        for (int s = 0; s < 64; ++s)
        {
            uintptr_t val = 0;
            __try
            {
                val = sp[s];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                break;
            }
            if (TryDumpLuaStateStack(val, buf, sizeof(buf)))
            {
                LOGF("Watchdog", "  LuaStack(rsp+%d) tid=%lu %s", s * 8, static_cast<unsigned long>(tid), buf);
                return;
            }
        }
    }
}

static void StartHangWatchdogOnce()
{
    if (g_WatchdogStarted.exchange(true))
        return;

    try
    {
        std::thread(
            []()
            {
                bool reported = false;
                while (!Shared::ModuleUnloading.load(std::memory_order_acquire))
                {
                    Sleep(1000);
                    if (Shared::ModuleUnloading.load(std::memory_order_acquire))
                        break;
                    if (!FeatureGates::Logs() || !Shared::IsInitializedOnGame || Shared::JobStepLocked)
                    {
                        reported = false;
                        continue;
                    }
                const uint64_t last = g_LastStepTickMs.load(std::memory_order_acquire);
                const uint64_t now = GetTickCount64();
                if (last == 0 || now <= last)
                {
                    reported = false;
                    continue;
                }
                const uint64_t stalledMs = now - last;
                if (stalledMs < 3000)
                {
                    reported = false;
                    continue;
                }
                if (reported)
                    continue;
                reported = true;

                const DWORD tid = g_StepThreadId.load(std::memory_order_acquire);
                const char* phase = g_StepPhase.load(std::memory_order_acquire);
                const bool inHook = g_InStepHook.load(std::memory_order_acquire);

                uintptr_t rip = 0;
                uintptr_t rip2 = 0;
                uintptr_t rsp = 0;
                char ripDesc[128] = "unavailable";
                char rip2Desc[128] = "unavailable";
                if (tid != 0)
                {
                    HANDLE hThread =
                        OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
                    if (hThread)
                    {
                        auto sampleRip = [&](uintptr_t& outRip, uintptr_t& outRsp, char* desc, size_t descSz)
                        {
                            if (SuspendThread(hThread) != static_cast<DWORD>(-1))
                            {
                                CONTEXT ctx{};
                                ctx.ContextFlags = CONTEXT_CONTROL;
                                const bool gotContext = GetThreadContext(hThread, &ctx) != 0;
                                // Resume before resolving the module path: the
                                // loader lock it walks may be held by the very
                                // game thread that was just suspended.
                                ResumeThread(hThread);
                                if (gotContext)
                                {
                                    outRip = static_cast<uintptr_t>(ctx.Rip);
                                    outRsp = static_cast<uintptr_t>(ctx.Rsp);
                                    DescribeAddress(outRip, desc, descSz);
                                }
                            }
                        };
                        sampleRip(rip, rsp, ripDesc, sizeof(ripDesc));
                        Sleep(200);
                        uintptr_t rsp2 = 0;
                        sampleRip(rip2, rsp2, rip2Desc, sizeof(rip2Desc));
                        CloseHandle(hThread);
                    }
                }

                LOGF("Watchdog",
                     "HANG DETECTED (%llums): phase=%s inStepHook=%d tid=%lu rip1=0x%llX (%s) rip2=0x%llX (%s) %s "
                     "rsp=0x%llX",
                     static_cast<unsigned long long>(stalledMs), phase ? phase : "null", inHook ? 1 : 0,
                     static_cast<unsigned long>(tid), static_cast<unsigned long long>(rip), ripDesc,
                     static_cast<unsigned long long>(rip2), rip2Desc,
                     (rip != 0 && rip == rip2) ? "[STUCK/BLOCKED]" : "[SPINNING]",
                     static_cast<unsigned long long>(rsp));

                // Dump any thread in this process that is spinning outside ntdll/win32u
                // OR has a return address inside Module.dll on its stack.
                HMODULE selfMod = nullptr;
                GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(&DescribeAddress), &selfMod);
                uintptr_t selfStart = reinterpret_cast<uintptr_t>(selfMod);
                if (!selfStart)
                {
                    MEMORY_BASIC_INFORMATION mbi{};
                    if (VirtualQuery(reinterpret_cast<const void*>(&DescribeAddress), &mbi, sizeof(mbi)) &&
                        mbi.AllocationBase)
                    {
                        selfStart = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
                    }
                }
                uintptr_t selfEnd = 0;
                if (selfStart)
                {
                    __try
                    {
                        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(selfStart);
                        if (dos->e_magic == IMAGE_DOS_SIGNATURE)
                        {
                            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(selfStart + dos->e_lfanew);
                            if (nt->Signature == IMAGE_NT_SIGNATURE)
                                selfEnd = selfStart + nt->OptionalHeader.SizeOfImage;
                        }
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                    }
                    if (!selfEnd)
                        selfEnd = selfStart + 0x600000;
                }

                const DWORD myPid = GetCurrentProcessId();
                const DWORD myTid = GetCurrentThreadId();
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                if (snap != INVALID_HANDLE_VALUE)
                {
                    THREADENTRY32 te{};
                    te.dwSize = sizeof(te);
                    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
                    {
                        if (te.th32OwnerProcessID != myPid || te.th32ThreadID == myTid)
                            continue;
                        HANDLE hT = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                               FALSE, te.th32ThreadID);
                        if (!hT)
                            continue;
                        if (SuspendThread(hT) != static_cast<DWORD>(-1))
                        {
                            CONTEXT tctx{};
                            tctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
                            const bool gotContext = GetThreadContext(hT, &tctx) != 0;

                            // Stack scan while stopped (plain memory reads, no
                            // locks), then resume before any LOGF/Dump: those
                            // take the log mutex and CRT heap, which the
                            // suspended thread may hold -> process-wide freeze.
                            char modHits[256]{};
                            size_t hitPos = 0;
                            if (gotContext && selfStart && selfEnd && tctx.Rsp > 0x10000)
                            {
                                const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(tctx.Rsp);
                                for (int s = 0; s < 512 && hitPos + 24 < sizeof(modHits); ++s)
                                {
                                    uintptr_t val = 0;
                                    __try
                                    {
                                        val = sp[s];
                                    }
                                    __except (EXCEPTION_EXECUTE_HANDLER)
                                    {
                                        break;
                                    }
                                    if (val >= selfStart && val < selfEnd)
                                    {
                                        hitPos += static_cast<size_t>(
                                            snprintf(modHits + hitPos, sizeof(modHits) - hitPos, "+0x%llX ",
                                                     static_cast<unsigned long long>(val - selfStart)));
                                    }
                                }
                            }
                            ResumeThread(hT);

                            if (gotContext)
                            {
                                const uintptr_t tRip = static_cast<uintptr_t>(tctx.Rip);
                                char tDesc[128]{};
                                DescribeAddress(tRip, tDesc, sizeof(tDesc));
                                const bool inSystemWait = strstr(tDesc, "ntdll.dll") != nullptr ||
                                                          strstr(tDesc, "win32u.dll") != nullptr ||
                                                          strstr(tDesc, "KERNELBASE.dll") != nullptr;
                                if (!inSystemWait || hitPos > 0)
                                {
                                    if (!inSystemWait)
                                    {
                                        DumpLuaStackFromContext(tctx, te.th32ThreadID);
                                        Sleep(50);
                                        uintptr_t tRip2 = tRip;
                                        char tDesc2[128]{};
                                        CONTEXT tctx2{};
                                        bool gotSecond = false;
                                        if (SuspendThread(hT) != static_cast<DWORD>(-1))
                                        {
                                            tctx2.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
                                            if (GetThreadContext(hT, &tctx2))
                                            {
                                                gotSecond = true;
                                                tRip2 = static_cast<uintptr_t>(tctx2.Rip);
                                            }
                                            ResumeThread(hT);
                                            if (gotSecond)
                                                DescribeAddress(tRip2, tDesc2, sizeof(tDesc2));
                                        }
                                        LOGF("Watchdog", "  Thread tid=%lu rip1=%s rip2=%s [%s] moduleStack=[%s]",
                                             static_cast<unsigned long>(te.th32ThreadID), tDesc, tDesc2,
                                             (tRip == tRip2) ? "STUCK/BLOCKED" : "SPINNING", modHits);
                                        if (gotSecond)
                                            DumpLuaStackFromContext(tctx2, te.th32ThreadID);
                                    }
                                    else
                                    {
                                        LOGF("Watchdog", "  Thread tid=%lu rip=%s moduleStack=[%s]",
                                             static_cast<unsigned long>(te.th32ThreadID), tDesc, modHits);
                                    }
                                }
                            }
                        }
                        CloseHandle(hT);
                    }
                    CloseHandle(snap);
                }
            }
            })
            .detach();
    }
    catch (const std::exception& error)
    {
        g_WatchdogStarted.store(false, std::memory_order_release);
        LOGF("Watchdog", "Could not start watchdog thread: %s", error.what());
    }
    catch (...)
    {
        g_WatchdogStarted.store(false, std::memory_order_release);
        LOGF("Watchdog", "Could not start watchdog thread");
    }
}

static std::mutex g_ArmedTpMutex;
static std::vector<std::string> g_ArmedTpScripts;

// Teardown touches state that belongs to a dying DataModel. With /EHa a
// faulting cleanup step (stale registry, freed scheduler, dead VM) would
// otherwise unwind out of Reset() into TeleportHandler and kill the thread
// that re-installs stepHook on the next DataModel. Each step gets its own
// SEH guard so one dead subsystem cannot take the other cleanups down.
static DWORD RunSehGuarded(void (*Step)())
{
    __try
    {
        Step();
        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return GetExceptionCode();
    }
}

static void RunTeardown(const char* Name, void (*Step)())
{
    try
    {
        const DWORD Code = RunSehGuarded(Step);
        if (Code)
            LOGF("TaskScheduler", "Reset: teardown %s faulted 0x%08lX; continuing", Name, Code);
    }
    catch (...)
    {
        LOGF("TaskScheduler", "Reset: teardown %s threw; continuing", Name);
    }
}

void Reset(const char* Reason = "unknown")
{
    const char* resetReason = Reason ? Reason : "unknown";
    Health::RecordReset(resetReason);
    {
        char resetDetail[192]{};
        snprintf(resetDetail, sizeof(resetDetail), "generation=%llu reason=%s",
                 static_cast<unsigned long long>(Health::Get().generation), resetReason);
        EventLog::Emit("Reset", resetDetail);
    }
    LOGF("TaskScheduler", "Reset: cleanup begin");
    Shared::JobStepLocked = true;
    Shared::IsInitializedOnGame = false;
    g_InitExceptionCount = 0;
    Shared::StateGeneration.fetch_add(1);

    std::lock_guard<std::mutex> stepLock(g_StepHookMutex);

    RestoreJobVtableSafely();
    Shared::LastWaitingHybridScriptsJob = 0;

    RunTeardown("Script", +[] { Script::ResetLibraryState(); });
    RunTeardown("Yielding", +[] { Yielding::ResetLibraryState(); });
    RunTeardown("Input", +[] { Input::ResetLibraryState(); });
    RunTeardown("Websocket", +[] { Websocket::teardown(); });
    RunTeardown("Drawing", +[] { Drawing::ResetLibraryState(); });
    // Old global_State is dying: drop bookkeeping only. Calling lua_unref or
    // Lua pcall against the old registry was faulting on teleport/rejoin.
    RunTeardown("Closures", +[] { Closures::ResetLibraryState(nullptr); });
    RunTeardown("Hooks", +[] { ResetHooksState(); });
    RunTeardown("Signals", +[] { Signals::ResetLibraryState(); });
    RunTeardown("Reflection", +[] { Reflection::ResetLibraryState(nullptr); });
    RunTeardown("Actor", +[] { Actor::ResetLibraryState(); });
    RunTeardown("Miscellaneous", +[] { Miscellaneous::ResetLibraryState(); });
    RunTeardown("Oth", +[] { Oth::ResetLibrary(); });
    RunTeardown("Perf", +[] { Execution::ResetPerfState(); });

    // Purge queued UI callbacks before dropping Luaui bookkeeping.
    RunTeardown("UiCallbacks", +[] { module::core::graphics::ui::c_ui::clear_pending_callbacks(); });
    RunTeardown("Luaui", +[] { Luaui::ResetLibraryState(nullptr); });

    Shared::ExploitThread = nullptr;
    Shared::RobloxState = nullptr;
    // The registry slot belonged to the dying global_State; never unref it
    // from a later state even if its address gets reused.
    Shared::RobloxPcallRef = LUA_NOREF;
    Shared::RobloxPcallGlobal = nullptr;
    Shared::ScriptContext = 0;
    Shared::ExploitScriptContextControlBlock = 0;
    Shared::SavedTlsIdentityPtr = 0;
    Shared::SavedTlsIdentity = 0;
    Shared::SavedTlsCaps = 0;
    Shared::SavedTlsValid = false;
    RunTeardown("ScopedRequire", +[] { ResetScopedRequireState(); });
    {
        std::lock_guard<std::mutex> teleportLock(Shared::TeleportQueueMutex);
        Shared::TeleportQueue.clear();
    }

    {
        std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
        std::queue<std::function<void()>> empty;
        Shared::YieldQueue.swap(empty);
    }
    std::vector<Execution::ResultCallback> CancelledCallbacks;
    {
        std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
        Shared::ExecutionRequests.clear();
        for (auto& Request : Shared::CompiledExecutionRequests)
        {
            if (Request.Callback)
                CancelledCallbacks.push_back(std::move(Request.Callback));
        }
        Shared::CompiledExecutionRequests.clear();
    }
    if (!CancelledCallbacks.empty())
    {
        Execution::Result Cancelled;
        Cancelled.code = Execution::ResultCode::Cancelled;
        Cancelled.error = "Execution cancelled because the game state reset";
        for (auto& Callback : CancelledCallbacks)
            InvokeExecutionCallback(Callback, Cancelled);
    }
    {
        std::lock_guard<std::mutex> lock(g_ArmedTpMutex);
        g_ArmedTpScripts.clear();
    }
    {
        std::unique_lock<std::shared_mutex> lock(Shared::ExecutorClosuresMutex);
        Shared::ExecutorClosures.clear();
        Shared::ExecutorClosuresEpoch.fetch_add(1, std::memory_order_release);
    }
    RunTeardown("Raknet", +[] { Raknet::ResetHook(false); });

    // ImGui belongs to the render thread; this runs on the game thread.
    module::core::graphics::ui::c_ui::queue_toast_typed("Teleport Handler", "Cleanup done",
                                                         module::core::graphics::ui::c_ui::ToastType::Success);
    LOGF("TaskScheduler", "Reset: cleanup done");
}

static int RunArmedTeleportScripts(lua_State*)
{
    std::vector<std::string> scripts;
    {
        std::lock_guard<std::mutex> lock(g_ArmedTpMutex);
        scripts.swap(g_ArmedTpScripts);
    }
    for (std::string& script : scripts)
    {
        if (!script.empty())
            task_scheduler::RequestExecution(std::move(script));
    }
    return 0;
}

static void DispatchTeleportQueue()
{
    std::vector<std::string> pendingTeleportScripts;
    {
        std::lock_guard<std::mutex> lock(Shared::TeleportQueueMutex);
        pendingTeleportScripts.swap(Shared::TeleportQueue);
    }
    if (pendingTeleportScripts.empty())
        return;

    {
        std::lock_guard<std::mutex> lock(g_ArmedTpMutex);
        for (std::string& script : pendingTeleportScripts)
        {
            if (!script.empty())
                g_ArmedTpScripts.push_back(std::move(script));
        }
        if (g_ArmedTpScripts.empty())
            return;
    }

    if (Shared::ExploitThread)
    {
        std::string dispatchGlobal = XORSTR("__aurion_dispatch_tp");
        lua_pushcclosure(Shared::ExploitThread, RunArmedTeleportScripts, dispatchGlobal.c_str(), 0);
        lua_setglobal(Shared::ExploitThread, dispatchGlobal.c_str());
    }

    LOGF("TaskScheduler", "Arming %zu queued teleport script(s) for post-load dispatch", pendingTeleportScripts.size());
    task_scheduler::RequestExecution(XORSTR("if not game:IsLoaded() then game.Loaded:Wait() end\n"
                                            "local p = game:GetService('Players')\n"
                                            "local t0 = os.clock()\n"
                                            "while not p.LocalPlayer and (os.clock() - t0) < 10 do task.wait() end\n"
                                            "task.wait(0.25)\n"
                                            "if __aurion_dispatch_tp then __aurion_dispatch_tp() end"));
}

static void RefreshInstanceSessionInfo(lua_State* L, uint64_t* outPlaceId)
{
    if (!L)
        return;

    uint64_t placeId = 0;
    std::string jobId;
    std::string username;

    const int top = lua_gettop(L);
    lua_getglobal(L, "game");
    if (!lua_isnil(L, -1))
    {
        auto readField = [&](int objIdx, const char* name) -> bool
        {
            lua_pushcfunction(
                L,
                [](lua_State* S) -> int
                {
                    lua_getfield(S, 1, lua_tostring(S, 2));
                    return 1;
                },
                "__aurion_session_get");
            lua_pushvalue(L, objIdx);
            lua_pushstring(L, name);
            if (lua_pcall(L, 2, 1, 0) != LUA_OK)
            {
                lua_pop(L, 1);
                return false;
            }
            return true;
        };

        const int gameIdx = lua_gettop(L);
        if (readField(gameIdx, "PlaceId"))
        {
            if (lua_isnumber(L, -1))
                placeId = static_cast<uint64_t>(lua_tonumber(L, -1));
            lua_pop(L, 1);
        }
        if (readField(gameIdx, "JobId"))
        {
            if (lua_isstring(L, -1))
                jobId = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
        if (readField(gameIdx, "Players"))
        {
            if (!lua_isnil(L, -1))
            {
                const int playersIdx = lua_gettop(L);
                if (readField(playersIdx, "LocalPlayer"))
                {
                    if (!lua_isnil(L, -1))
                    {
                        const int lpIdx = lua_gettop(L);
                        if (readField(lpIdx, "Name"))
                        {
                            if (lua_isstring(L, -1))
                                username = lua_tostring(L, -1);
                            lua_pop(L, 1);
                        }
                    }
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_settop(L, top);

    if (outPlaceId)
        *outPlaceId = placeId;
    Instances::UpdateSelfSession(username, placeId, jobId);
}

// Give the exploit thread a real script context. Instances created from it
// record this LocalScript as their creator; engine callback-property setters
// (BindableFunction.OnClientInvoke, RemoteFunction.OnClientInvoke) reject
// assignments when the caller/creator script is null ("... is not a valid
// member of BindableFunction"), which breaks sUNC/UNC cross-identity tests.
// The LocalScript sits in CoreGui, where LocalScripts never run.
static int SetInstanceParentProtected(lua_State* L)
{
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushvalue(L, lua_upvalueindex(2));
    lua_setfield(L, -2, ("Parent"));
    return 0;
}

static void InstallExploitScriptContext(lua_State* L)
{
    if (!L || !L->userdata)
        return;

    const int top = lua_gettop(L);

    lua_getglobal(L, ("Instance"));
    lua_getfield(L, -1, ("new"));
    lua_remove(L, -2);
    lua_pushstring(L, ("LocalScript"));
    if (lua_pcall(L, 1, 1, 0) != LUA_OK)
    {
        lua_settop(L, top);
        return;
    }

    // Stack: [ls]. Parent it to CoreGui, where LocalScripts never run.
    // Protected: a __newindex rejection must not longjmp out of init.
    lua_getglobal(L, ("game"));
    lua_getfield(L, -1, ("CoreGui"));
    lua_remove(L, -2);
    {
        const int lsIndex = lua_gettop(L) - 1;
        const int coreGuiIndex = lua_gettop(L);
        lua_pushvalue(L, lsIndex);
        lua_pushvalue(L, coreGuiIndex);
        lua_pushcclosure(L, SetInstanceParentProtected, ("setparent"), 2);
        if (lua_pcall(L, 0, 0, 0) != LUA_OK)
            lua_pop(L, 1);
        // Drop only CoreGui; LocalScript stays on top for lua_touserdata below.
        lua_pop(L, 1);
    }

    const int lsTop = lua_gettop(L);
    void* ud = lua_type(L, lsTop) == LUA_TUSERDATA ? lua_touserdata(L, lsTop) : nullptr;
    const TValue* lsTv = luaA_toobject(L, lsTop);
    const Udata* lsUserdata = (lsTv && ttisuserdata(lsTv)) ? uvalue(lsTv) : nullptr;
    if (ud && lsUserdata && lsUserdata->tag < LUA_UTAG_LIMIT &&
        lsUserdata->len == sizeof(std::shared_ptr<void>) && L->userdata->Script.expired())
    {
        // Share the instance userdata's own control block (allocated by the
        // client) instead of fabricating a foreign shared_ptr: destroying a
        // mixed-allocator control block corrupts the client heap on unload.
        const auto* udShared = reinterpret_cast<const std::shared_ptr<void>*>(ud);
        const auto& alias = *reinterpret_cast<const std::shared_ptr<uintptr_t>*>(udShared);
        Shared::ExploitScriptContextControlBlock = reinterpret_cast<const uintptr_t*>(&alias)[1];
        L->userdata->Script = std::weak_ptr<uintptr_t>(alias);
    }
    lua_settop(L, top);
}

// Health helpers keep std::string temporaries out of the SEH guarded
// initialization functions (MSVC C2712: __try + object unwinding).
static bool CheckVersionGuard()
{
    Health::SetPhase("version guard");
    const VersionGuard::Result& version = VersionGuard::Evaluate();
    if (version.supported)
        return true;

    Health::MarkUnsupported(version.actualVersion);
    char message[320]{};
    snprintf(message, sizeof(message), "Unsupported Roblox client '%s' (expected %s): initialization blocked",
             version.actualVersion.empty() ? "unknown" : version.actualVersion.c_str(),
             version.supportedVersion.c_str());
    ReportSchedulerError(message);
    Health::SetComponent("Scheduler", false, message);
    // Keep retries off for this DataModel; Reset() clears the lock when the
    // player joins another game and the guard is re-evaluated.
    Shared::JobStepLocked = true;
    return false;
}

static void BeginGameInitializing()
{
    Health::SetState(Health::State::Initializing, "environment initialization");
}

static void MarkGameReady(const std::string& clientVersion)
{
    Health::MarkReady(clientVersion);
    Health::SetComponent("Scheduler", true, "initialized");
}

static void MarkInitFailed(const char* message)
{
    Health::SetState(Health::State::Failed, message ? message : "initialization failed");
    Health::SetComponent("Scheduler", false, message ? message : "initialization failed");
}

static void EmitGameInitEvent(uint64_t placeId)
{
    const Health::Snapshot snapshot = Health::Get();
    std::string detail = "place_id=" + std::to_string(placeId) + " client=" + snapshot.clientVersion;
    EventLog::Emit("GameInit", detail);
}

static bool InitializeGameImpl()
{
    if (Shared::IsInitializedOnGame)
        return true;

    if (!CheckVersionGuard())
        return false;

    BeginGameInitializing();

    if (!g_crashShieldInstalled.exchange(true))
        AddVectoredExceptionHandler(1, SkipExecuteFault);

    InitializationPhase = "ScriptContext lookup";
    Health::SetPhase("ScriptContext lookup");
    uintptr_t ScriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);

    if (!ScriptContext)
        return false;
    InitializationPhase = "native Lua state lookup";
    Health::SetPhase("native Lua state lookup");
    lua_State* MainThread = nullptr;
    __try
    {
        MainThread = GetLuaStateForInstance(ScriptContext);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }

    if (!MainThread)
    {
        ReportSchedulerError("Native Lua state lookup returned no valid thread");
        return false;
    }

    Shared::RobloxState = MainThread;

    Shared::RobloxState = reinterpret_cast<lua_State*>(MainThread);
    if (!Shared::RobloxState)
        return false;

    InitializationPhase = "sync Luau flags";
    Health::SetPhase("sync Luau flags");
    SyncClientLuauFlags();

    InitializationPhase = "lua_newthread";
    Health::SetPhase("lua_newthread");
    Shared::ExploitThread = lua_newthread(Shared::RobloxState);
    if (!Shared::ExploitThread)
    {
        ReportSchedulerError("lua_newthread returned null");
        return false;
    }

    InitializationPhase = "sandbox thread";
    Health::SetPhase("sandbox thread");
    luaL_sandboxthread(Shared::ExploitThread);
    task_scheduler::SetThreadCapabilities(Shared::ExploitThread, 8, MaxCapabilities);
    InitializationPhase = "environment initialization";
    Health::SetPhase("environment initialization");
    Environment->initalizeEnvironment(Shared::ExploitThread);
    InstallExploitScriptContext(Shared::ExploitThread);

    InitializationPhase = "scoped require hook";
    Health::SetPhase("scoped require hook");
    InstallScopedRequire(Shared::ExploitThread);

    Shared::IsInitializedOnGame = true;
    g_InitExceptionCount = 0;
    LastSchedulerError.clear();
    MarkGameReady(VersionGuard::Evaluate().actualVersion);
    LOGF("TaskScheduler", "Execution initialized: context=%p main=%p executor=%p",
         reinterpret_cast<void*>(ScriptContext), MainThread, Shared::ExploitThread);

    DispatchTeleportQueue();

    uint64_t currentPlaceId = 0;
    RefreshInstanceSessionInfo(Shared::ExploitThread, &currentPlaceId);
    EmitGameInitEvent(currentPlaceId);

    // Run auto-exec files only after the environment and any queued init
    // scripts are in place. This happens once per game/DataModel.
    AutoExec::RunForCurrentGame(currentPlaceId);

    return true;
}

static bool InitializeGame()
{
    __try
    {
        return InitializeGameImpl();
    }
    __except (FilterInitException(GetExceptionInformation()))
    {
        Shared::IsInitializedOnGame = false;
        Shared::RobloxState = nullptr;
        Shared::ExploitThread = nullptr;
        ++g_InitExceptionCount;
        const InitExceptionInfo& Info = g_LastInitException;
        char Target[32]{};
        if (Info.HasAccessAddress)
            snprintf(Target, sizeof(Target), " target=0x%llX", Info.AccessAddress);
        char Message[320]{};
        if (g_InitExceptionCount >= kMaxInitExceptions)
        {
            Shared::JobStepLocked = true;
            snprintf(Message, sizeof(Message),
                     "Initialization exception 0x%08lX during %s (%d/%d) at %p%s - locking step hook to stop retries",
                     Info.Code, InitializationPhase, g_InitExceptionCount, kMaxInitExceptions, Info.Address, Target);
            MarkInitFailed(Message);
        }
        else
        {
            snprintf(Message, sizeof(Message), "Initialization exception 0x%08lX during %s (%d/%d) at %p%s", Info.Code,
                     InitializationPhase, g_InitExceptionCount, kMaxInitExceptions, Info.Address, Target);
        }
        ReportSchedulerError(Message);
        return false;
    }
}

// Optional per-phase frame-time profiling (AURION_PERF=1): zero-cost when
// disabled (one predictable branch per phase), accumulates avg/max per
// phase and logs one summary line per phase every 10 s when enabled.
static bool PerfCountersEnabled()
{
    static const bool enabled = GetEnvironmentVariableA("AURION_PERF", nullptr, 0) > 0;
    return enabled;
}
static std::atomic<long long> g_perfTotalNs[7]{};
static std::atomic<long long> g_perfMaxNs[7]{};
static std::atomic<long long> g_perfSamples[7]{};

static void PerfAddSample(int phase, std::chrono::steady_clock::time_point t0)
{
    const long long ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    g_perfTotalNs[phase].fetch_add(ns, std::memory_order_relaxed);
    g_perfSamples[phase].fetch_add(1, std::memory_order_relaxed);
    long long prevMax = g_perfMaxNs[phase].load(std::memory_order_relaxed);
    while (ns > prevMax &&
           !g_perfMaxNs[phase].compare_exchange_weak(prevMax, ns, std::memory_order_relaxed))
    {
    }
}

static void PerfMaybeLogSummary()
{
    static std::atomic<long long> lastSummaryMs{0};
    const long long nowMs = static_cast<long long>(GetTickCount64());
    long long last = lastSummaryMs.load(std::memory_order_relaxed);
    if (nowMs - last < 10000)
        return;
    if (!lastSummaryMs.compare_exchange_strong(last, nowMs, std::memory_order_relaxed))
        return;
    static const char* names[7] = {"DrainExec", "DelayedFires", "UiCallbacks", "LuauRender",
                                   "DrawingRender", "Raknet", "Yielding"};
    for (int i = 0; i < 7; ++i)
    {
        const long long total = g_perfTotalNs[i].exchange(0, std::memory_order_relaxed);
        const long long samples = g_perfSamples[i].exchange(0, std::memory_order_relaxed);
        const long long mx = g_perfMaxNs[i].exchange(0, std::memory_order_relaxed);
        if (samples > 0)
            LOGF("Perf", "%s avg=%.3fms max=%.3fms samples=%lld", names[i],
                 static_cast<double>(total) / static_cast<double>(samples) / 1e6,
                 static_cast<double>(mx) / 1e6, samples);
    }
}

static bool ExecuteGameImpl()
{
    const bool perfOn = PerfCountersEnabled();
    auto perfMark = [&]() {
        return perfOn ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    };
    auto t0 = perfMark();

    g_StepPhase.store("DrainExecutionQueue", std::memory_order_release);
    DrainExecutionQueue(Shared::ExploitThread);
    if (perfOn)
        PerfAddSample(0, t0);
    t0 = perfMark();

    // Burst-paced delayed signal fires (internal queue, one drain/frame).
    g_StepPhase.store("DelayedFires", std::memory_order_release);
    Signals::ProcessDelayedFires(Shared::ExploitThread);
    if (perfOn)
        PerfAddSample(1, t0);
    t0 = perfMark();

    // UI callbacks are queued by the render thread and run here, on the thread
    // that owns the Lua state.
    g_StepPhase.store("RunPendingCallbacks", std::memory_order_release);
    module::core::graphics::ui::c_ui::run_pending_callbacks(Shared::ExploitThread);
    if (perfOn)
        PerfAddSample(2, t0);
    t0 = perfMark();

    // Immediate-mode ImGui: the Lua callback rebuilds this frame's widgets.
    Luaui::run_on_render(Shared::ExploitThread);
    if (perfOn)
        PerfAddSample(3, t0);
    t0 = perfMark();

    g_StepPhase.store("DrawingImmediate::Render", std::memory_order_release);
    DrawingImmediate::Render(Shared::ExploitThread);
    if (perfOn)
        PerfAddSample(4, t0);
    t0 = perfMark();

    g_StepPhase.store("Raknet", std::memory_order_release);
    if (FeatureGates::RaknetEnabled())
    {
        if (!Raknet::hooked)
        {
            if (uintptr_t peerJob = task_scheduler::GetJobByTypeName(ClientOffsets::RakNet::JobNameSend, 0))
                Raknet::InitializeHook(peerJob);
        }
        if (Raknet::NeedsDiagScan())
            Raknet::DiagScan(Shared::ExploitThread,
                             task_scheduler::GetJobByTypeName(ClientOffsets::RakNet::JobNameRecv, 0));
        Raknet::ProcessCallbacks(Shared::ExploitThread);
    }
    if (perfOn)
        PerfAddSample(5, t0);
    t0 = perfMark();

    g_StepPhase.store("Yielding::RunYield", std::memory_order_release);
    Yielding::RunYield();
    if (perfOn)
    {
        PerfAddSample(6, t0);
        PerfMaybeLogSummary();
    }
    g_StepPhase.store("ExecuteGameImpl_done", std::memory_order_release);
    return true;
}

static bool ExecuteGame()
{
    __try
    {
        return ExecuteGameImpl();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        ReportSchedulerError("Script dispatch raised a memory exception");
        return false;
    }
}

static bool TryReadIdentityPair(uintptr_t& identityPtr, uint64_t& identity, uint64_t& caps)
{
    __try
    {
        if (!Offsets::RobloxThread::IdentityPtr)
            return false;
        const uintptr_t raw = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
        if (!raw)
            return false;
        identityPtr = Roblox::GetIdentityStruct(raw);
        if (!identityPtr)
            return false;
        identity = *reinterpret_cast<uint64_t*>(identityPtr);
        caps = *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static void TryRestoreIdentityPair(uintptr_t identityPtr, uint64_t identity, uint64_t caps)
{
    __try
    {
        *reinterpret_cast<uint64_t*>(identityPtr) = identity;
        *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = caps;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

static uintptr_t stepHook(uintptr_t Job, uintptr_t Stats)
{
    if (!Shared::OriginalStepFunction)
        return 0;

    g_StepThreadId.store(GetCurrentThreadId(), std::memory_order_release);
    g_LastStepTickMs.store(GetTickCount64(), std::memory_order_release);
    g_InStepHook.store(true, std::memory_order_release);
    // A dispatch identity guard whose Lua error longjmped past its
    // destructor would leave SignalFireDepth stuck; it cannot legitimately
    // span frames, so reset it at the frame boundary.
    Shared::SignalFireDepth = 0;
    ResetStaleTlsGuards();

    g_StepPhase.store("OriginalStepFunction", std::memory_order_release);
    g_InStepHook.store(false, std::memory_order_release);
    const uintptr_t res = Shared::OriginalStepFunction(Job, Stats);
    g_LastStepTickMs.store(GetTickCount64(), std::memory_order_release);

    // Executor drain runs after the engine step (like executors that resume
    // scripts on Heartbeat). Snapshot the game's TLS identity/caps as left
    // by the engine step, publish it for signal-fire dispatch, drain, then
    // restore it so game code never runs under executor identity 8/Max.
    uintptr_t savedIdentityPtr = 0;
    uint64_t savedIdentity = 0, savedCaps = 0;
    const bool haveSavedIdentity = TryReadIdentityPair(savedIdentityPtr, savedIdentity, savedCaps);
    if (haveSavedIdentity)
    {
        Shared::SavedTlsIdentityPtr = savedIdentityPtr;
        Shared::SavedTlsIdentity = savedIdentity;
        Shared::SavedTlsCaps = savedCaps;
        Shared::SavedTlsValid = true;
    }

    g_InStepHook.store(true, std::memory_order_release);
    if (!Shared::JobStepLocked)
    {
        g_StepPhase.store("wait_StepHookMutex", std::memory_order_release);
        std::lock_guard<std::mutex> stepLock(g_StepHookMutex);
        if (!Shared::JobStepLocked)
        {
            if (!Shared::IsInitializedOnGame)
            {
                g_StepPhase.store("InitializeGame", std::memory_order_release);
                InitializeGame();
            }
            else
            {
                ExecuteGame();
            }
        }
        Health::Heartbeat("Scheduler");
    }

    if (haveSavedIdentity)
    {
        TryRestoreIdentityPair(savedIdentityPtr, savedIdentity, savedCaps);
        Shared::SavedTlsValid = false;
    }
    g_InStepHook.store(false, std::memory_order_release);
    g_StepPhase.store("between_steps", std::memory_order_release);
    return res;
}

static bool TryReadJobVtable(uintptr_t jobPtr, uintptr_t*& outVtable)
{
    __try
    {
        outVtable = *reinterpret_cast<uintptr_t**>(jobPtr);
        return outVtable != nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static bool TryCopyJobVtable(uintptr_t* src, uintptr_t* dst, size_t slots, size_t& copied)
{
    __try
    {
        copied = 0;
        for (size_t i = 0; i < slots; ++i)
        {
            if (!CheckMemory(reinterpret_cast<uintptr_t>(src + i)))
                break;
            dst[i] = src[i];
            ++copied;
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static bool TryWriteJobVtable(uintptr_t jobPtr, uintptr_t* vtable)
{
    __try
    {
        *reinterpret_cast<uintptr_t**>(jobPtr) = vtable;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

void task_scheduler::TeleportHandler()
{
    StartHangWatchdogOnce();
    constexpr size_t kJobVtableSlots = 9;
    uint64_t lastHeartbeatMs = 0;
    const auto beat = [&lastHeartbeatMs]()
    {
        const uint64_t now = GetTickCount64();
        if (now - lastHeartbeatMs >= 1000 || now < lastHeartbeatMs)
        {
            lastHeartbeatMs = now;
            Health::Heartbeat("Scheduler");
        }
    };

    while (!Shared::ModuleUnloading.load(std::memory_order_acquire))
    {
        try
        {
        LOGF("TaskScheduler", "Waiting for a loaded DataModel");
        Health::SetPhase("waiting DataModel");
        Shared::IsInitializedOnGame = false;

        uintptr_t DataModel = task_scheduler::GetDataModel();
        while (!IsGameLoaded(DataModel) && !Shared::ModuleUnloading.load(std::memory_order_acquire))
        {
            beat();
            Sleep(100);
            DataModel = task_scheduler::GetDataModel();
        }

        if (Shared::ModuleUnloading.load(std::memory_order_acquire))
            break;
        Shared::LastDataModel = DataModel;

        uintptr_t GameWHSJ = 0;
        Health::SetPhase("waiting hybrid job");
        LOGF("TaskScheduler", "Loaded DataModel=%p; waiting for hybrid script job",
             reinterpret_cast<void*>(Shared::LastDataModel));
        while (!(GameWHSJ = task_scheduler::GetJobByTypeName("WaitingHybridScriptsJob", Shared::LastDataModel)))
        {
            beat();
            if (Shared::ModuleUnloading.load(std::memory_order_acquire) ||
                task_scheduler::GetDataModel() != Shared::LastDataModel || !IsGameLoaded(Shared::LastDataModel))
                break;
            Sleep(50);
        }

        if (!GameWHSJ)
        {
            Reset("hybrid job missing");
            Shared::LastDataModel = 0;
            continue;
        }
        if (Shared::ModuleUnloading.load(std::memory_order_acquire))
            break;

        Shared::LastWaitingHybridScriptsJob = GameWHSJ;
        LOGF("TaskScheduler", "Hybrid script job=%p", reinterpret_cast<void*>(GameWHSJ));

        uintptr_t* jobVFtable = nullptr;
        if (!TryReadJobVtable(Shared::LastWaitingHybridScriptsJob, jobVFtable))
        {
            Reset("hybrid job vtable unreadable");
            Shared::LastDataModel = 0;
            Shared::LastWaitingHybridScriptsJob = 0;
            continue;
        }
        uintptr_t* oldVFtable = Shared::HybridJobVtable;
        uintptr_t* resolvedVFtable = oldVFtable;
        bool allocatedNew = false;
        if (oldVFtable == nullptr || Shared::OriginalHybridJobVtable != jobVFtable)
        {
            auto* newVFtable = new (std::nothrow) uintptr_t[kJobVtableSlots]{};
            if (!newVFtable)
            {
                Reset("hybrid job vtable allocation failed");
                Shared::LastDataModel = 0;
                Shared::LastWaitingHybridScriptsJob = 0;
                continue;
            }
            size_t copied = 0;
            if (!TryCopyJobVtable(jobVFtable, newVFtable, kJobVtableSlots, copied) || copied <= 8)
            {
                delete[] newVFtable;
                Reset("hybrid job vtable copy failed");
                Shared::LastDataModel = 0;
                Shared::LastWaitingHybridScriptsJob = 0;
                continue;
            }

            Shared::OriginalHybridJobVtable = jobVFtable;
            Shared::OriginalStepFunction = reinterpret_cast<Shared::JobStep_t>(newVFtable[8]);
            newVFtable[8] = reinterpret_cast<uintptr_t>(&stepHook);
            resolvedVFtable = newVFtable;
            allocatedNew = true;
        }

        if (Shared::ModuleUnloading.load(std::memory_order_acquire))
        {
            if (allocatedNew)
                delete[] resolvedVFtable;
            break;
        }
        Shared::JobStepLocked = false;
        Health::SetPhase("job hooked");

        if (!TryWriteJobVtable(Shared::LastWaitingHybridScriptsJob, resolvedVFtable))
        {
            if (allocatedNew)
                delete[] resolvedVFtable;
            Reset("hybrid job vtable write failed");
            Shared::LastDataModel = 0;
            Shared::LastWaitingHybridScriptsJob = 0;
            continue;
        }
        // Publish the new table only after the job points at it. A game thread
        // may have loaded the previous vtable pointer just before the swap and
        // can still dispatch through it, so the small allocation is retired
        // instead of freed out from under that in-flight call.
        Shared::HybridJobVtable = resolvedVFtable;
        if (allocatedNew && oldVFtable)
        {
            static std::mutex retiredMutex;
            static std::vector<uintptr_t*> retiredVtables;
            std::lock_guard<std::mutex> lock(retiredMutex);
            retiredVtables.push_back(oldVFtable);
        }
        LOGF("TaskScheduler", "Installed job step callback; original=%p", Shared::OriginalStepFunction);

        while (!Shared::ModuleUnloading.load(std::memory_order_acquire))
        {
            beat();
            uintptr_t currentDatamodel = task_scheduler::GetDataModel();

            if (currentDatamodel != Shared::LastDataModel || !IsGameLoaded(currentDatamodel))
            {
                LOGF("TaskScheduler", "DataModel changed/left (old=%p new=%p); resetting",
                     reinterpret_cast<void*>(Shared::LastDataModel), reinterpret_cast<void*>(currentDatamodel));
                char reason[160]{};
                snprintf(reason, sizeof(reason), "DataModel changed or unloaded (old=%p new=%p)",
                         reinterpret_cast<void*>(Shared::LastDataModel), reinterpret_cast<void*>(currentDatamodel));
                Reset(reason);
                Shared::LastDataModel = 0;
                Shared::LastWaitingHybridScriptsJob = 0;
                break;
            }

            Sleep(10);
        }
        if (Shared::ModuleUnloading.load(std::memory_order_acquire))
        {
            // Put the original vtable back before the module disappears so
            // the engine does not call a dangling stepHook pointer.
            RestoreJobVtableSafely();
            break;
        }
        }
        catch (...)
        {
            LOGF("TaskScheduler", "Teleport loop recovered from exception; resetting for next DataModel");
            try
            {
                Reset("teleport loop exception");
            }
            catch (...)
            {
                LOGF("TaskScheduler", "Teleport loop reset raised again; forcing state clear");
                Shared::IsInitializedOnGame = false;
                Shared::JobStepLocked = true;
                Shared::ExploitThread = nullptr;
                Shared::RobloxState = nullptr;
            }
            Shared::LastDataModel = 0;
            Shared::LastWaitingHybridScriptsJob = 0;
            Sleep(100);
        }
    }
}

void task_scheduler::RequestExecution(std::string Script)
{
    if (Script.empty())
        return;

    // Compile off the game thread so large scripts never stall a render/step frame.
    const uint64_t gen = Shared::StateGeneration.load(std::memory_order_acquire);
    try
    {
        std::thread(
            [src = std::move(Script), gen]() mutable
            {
                // A compiler allocation failure must not terminate the
                // process from a detached thread; this fire-and-forget
                // path has no callback to report to, so drop the request.
                try
                {
                    Execution::CompileInfo info;
                    std::string bytecode = Execution::CompileScriptTracked(std::move(src), 1, info);
                    std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
                    if (gen != Shared::StateGeneration.load(std::memory_order_acquire) ||
                        Shared::ModuleUnloading.load(std::memory_order_acquire))
                        return;
                    Shared::CompiledExecutionRequests.push_back(
                        Shared::CompiledExecutionRequest{std::move(bytecode), {}, info});
                }
                catch (...)
                {
                }
            })
            .detach();
    }
    catch (...)
    {
    }
}

void task_scheduler::RequestExecutionSync(std::string Script)
{
    if (Script.empty())
        return;

    // Synchronous variant for environment init scripts: enqueue order must
    // match call order and precede any user payload, otherwise a payload
    // whose compile finishes first overtakes still-compiling init scripts
    // and runs against a half-initialized environment.
    try
    {
        Execution::CompileInfo info;
        std::string bytecode = Execution::CompileScriptTracked(std::move(Script), 1, info);
        std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
        Shared::CompiledExecutionRequests.push_back(Shared::CompiledExecutionRequest{std::move(bytecode), {}, info});
    }
    catch (...)
    {
        // Never let a compiler failure unwind into environment init.
    }
}

void task_scheduler::RequestExecutionTracked(std::string Script, Execution::ResultCallback Callback)
{
    if (Script.empty())
    {
        Execution::Result Result;
        Result.code = Execution::ResultCode::CompileFailed;
        Result.error = "Script is empty";
        InvokeExecutionCallback(Callback, Result);
        return;
    }

    const uint64_t gen = Shared::StateGeneration.load(std::memory_order_acquire);
    auto sharedCallback = std::make_shared<Execution::ResultCallback>(std::move(Callback));
    try
    {
        std::thread(
            [src = std::move(Script), gen, callback = sharedCallback]() mutable
            {
                // A compiler allocation failure must not terminate the process:
                // every dispatcher target owns its own result callback.
                const size_t sourceLength = src.size();
                try
                {
                    Execution::CompileInfo info;
                    std::string bytecode = Execution::CompileScriptTracked(std::move(src), 1, info);
                    if (bytecode.empty() || static_cast<unsigned char>(bytecode[0]) == 0)
                    {
                        Execution::Result Result;
                        Result.code = Execution::ResultCode::CompileFailed;
                        Result.error = bytecode.size() > 1
                                           ? bytecode.substr(1)
                                           : (bytecode.empty()
                                                  ? "compiler returned empty bytecode for " +
                                                        std::to_string(sourceLength) + "-byte script"
                                                  : "compilation failed");
                        InvokeExecutionCallback(*callback, Result);
                        return;
                    }

                    {
                        std::lock_guard<std::mutex> lock(Shared::ExecutionRequestsMutex);
                        if (gen == Shared::StateGeneration.load(std::memory_order_acquire) &&
                            !Shared::ModuleUnloading.load(std::memory_order_acquire))
                        {
                            Shared::CompiledExecutionRequests.push_back(
                                Shared::CompiledExecutionRequest{std::move(bytecode), *callback, info});
                            return;
                        }
                    }

                    Execution::Result Result;
                    Result.code = Execution::ResultCode::Cancelled;
                    Result.error = Shared::ModuleUnloading.load(std::memory_order_acquire)
                                       ? "Execution cancelled because the module is unloading"
                                       : "Execution cancelled because the game state reset";
                    InvokeExecutionCallback(*callback, Result);
                }
                catch (const std::exception& error)
                {
                    Execution::Result Result;
                    Result.code = Execution::ResultCode::CompileFailed;
                    Result.error = std::string("compiler exception: ") + error.what();
                    InvokeExecutionCallback(*callback, Result);
                }
                catch (...)
                {
                    Execution::Result Result;
                    Result.code = Execution::ResultCode::CompileFailed;
                    Result.error = "compiler raised an unknown exception";
                    InvokeExecutionCallback(*callback, Result);
                }
            })
            .detach();
    }
    catch (...)
    {
        Execution::Result Result;
        Result.code = Execution::ResultCode::CompileFailed;
        Result.error = "failed to start compiler thread";
        InvokeExecutionCallback(*sharedCallback, Result);
    }
}

uintptr_t task_scheduler::GetJobByTypeName(const std::string& TypeName, uintptr_t DataModel)
{
    __try
    {
        uintptr_t task_scheduler = *reinterpret_cast<uintptr_t*>(Offsets::Scheduler::TaskScheduler);

        if (!task_scheduler)
            return 0;

        uintptr_t JobsStart = *reinterpret_cast<uintptr_t*>(task_scheduler + Offsets::Scheduler::JobStart);

        uintptr_t JobsEnd = *reinterpret_cast<uintptr_t*>(task_scheduler + Offsets::Scheduler::JobEnd);

        if (!JobsStart || !JobsEnd || JobsStart >= JobsEnd || (JobsEnd - JobsStart) % 0x10 != 0 ||
            (JobsEnd - JobsStart) / 0x10 > 65536)
            return 0;

        const size_t nameLen = TypeName.size();
        if (nameLen == 0 || nameLen >= 0x100)
            return 0;

        for (uintptr_t Current = JobsStart; Current < JobsEnd; Current += 0x10)
        {
            uintptr_t Job = *reinterpret_cast<uintptr_t*>(Current);

            if (!Job)
                continue;

            const uintptr_t nameAddress = Job + Offsets::Scheduler::JobTypeName;
            if (!CheckMemory(nameAddress + 0x18))
                continue;
            const size_t size = *reinterpret_cast<const size_t*>(nameAddress + 0x10);
            const size_t capacity = *reinterpret_cast<const size_t*>(nameAddress + 0x18);
            if (size != nameLen || capacity < size)
                continue;
            const char* candidate = capacity < 16 ? reinterpret_cast<const char*>(nameAddress)
                                                  : *reinterpret_cast<const char* const*>(nameAddress);
            if (candidate && CheckMemory(reinterpret_cast<uintptr_t>(candidate)) &&
                CheckMemory(reinterpret_cast<uintptr_t>(candidate) + nameLen - 1))
            {
                if (memcmp(candidate, TypeName.c_str(), nameLen) != 0)
                    continue;
                if (DataModel)
                {
                    const uintptr_t Context =
                        *reinterpret_cast<uintptr_t*>(Job + ClientOffsets::jobs_offsets::scriptContext);
                    if (!Context || !CheckMemory(Context + ClientOffsets::ScriptContext::DataModel))
                        continue;
                    const uintptr_t Owner =
                        *reinterpret_cast<uintptr_t*>(Context + ClientOffsets::ScriptContext::DataModel);
                    if (Owner != DataModel && Owner + ClientOffsets::DataModel::InstanceSubobject != DataModel)
                        continue;
                }
                return Job;
            }
        }

        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}
