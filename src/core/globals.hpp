#pragma once
#include "core/execution/execution_types.hpp"

#include <lgc.h>
#include <lstate.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <queue>
#include <shared_mutex>
#include <string>
#include <vector>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <unordered_set>

#define lua_pushoclosure(L, C)                                                                                         \
    api_check(L, L->top < L->ci->top);                                                                                  \
    setclvalue(L, L->top, C);                                                                                           \
    incr_top(L)
#define lua_tomutclosure(L, idx) const_cast<Closure*>(reinterpret_cast<const Closure*>(lua_topointer(L, idx)))
inline uintptr_t MaxCapabilities = 0xFFFFFFFFFFFFFFFF;

inline std::string GenerateRandomName(int len = 12)
{
    static const char* charset = ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
    std::string result;
    if (len <= 0)
        return result;
    if (len > 4096)
        len = 4096;
    result.reserve(static_cast<size_t>(len));
    unsigned int seed = static_cast<unsigned int>(__rdtsc()) ^ static_cast<unsigned int>(GetTickCount64());
    for (int i = 0; i < len; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        result += charset[(seed >> 16) % 62];
    }
    return result;
}
namespace Shared
{
inline uintptr_t LastDataModel;
inline uintptr_t ScriptContext;
inline lua_State* ExploitThread;
inline lua_State* RobloxState;
// Control-block pointer of the Script weak_ptr installed on the exploit
// thread at init (see InstallExploitScriptContext). is_executor_state uses
// it to tell our injected inert script context apart from real game scripts.
inline uintptr_t ExploitScriptContextControlBlock = 0;
inline int RobloxPcallRef = LUA_NOREF;
// global_State that owns RobloxPcallRef; a ref is only unreffable on its own
// state, so re-init on a new place leaves the old slot to its dying global.
// The generation guards against the allocator reusing the same global_State
// address for the next DataModel: that made lua_unref hit a missing registry
// slot and write into read-only luaO_nilobject (0xC0000005 on re-init).
inline void* RobloxPcallGlobal = nullptr;
inline uint64_t RobloxPcallGeneration = ~uint64_t{0};

inline std::atomic<uint64_t> StateGeneration{0};
inline std::atomic<bool> ModuleUnloading{false};

// Per-OS-thread snapshot of the game's TLS identity/caps, taken by the step
// hook around the executor drain. Signal Fire dispatch restores these so
// game handlers run under game identity, not the executor's raised caps.
inline thread_local uintptr_t SavedTlsIdentityPtr{0};
inline thread_local uint64_t SavedTlsIdentity{0};
inline thread_local uint64_t SavedTlsCaps{0};
inline thread_local bool SavedTlsValid{false};
inline thread_local int SignalFireDepth{0};
inline std::atomic<uintptr_t> HiddenGuiPtr{0};
inline std::atomic<int> HiddenGuiRef{LUA_NOREF};
struct CompiledExecutionRequest
{
    std::string Bytecode;
    Execution::ResultCallback Callback;
    Execution::CompileInfo Compile;
};

inline std::vector<std::string> ExecutionRequests;
inline std::vector<CompiledExecutionRequest> CompiledExecutionRequests;
inline std::mutex ExecutionRequestsMutex;
inline std::vector<std::string> TeleportQueue;

inline std::mutex TeleportQueueMutex;

inline std::queue<std::function<void()>> YieldQueue;
inline std::mutex YieldQueueMutex;

inline std::filesystem::path workspace_folder;
inline std::filesystem::path scripts_folder;
inline std::filesystem::path autoexecute_folder;
inline std::unordered_set<Closure*> ExecutorClosures;
inline std::shared_mutex ExecutorClosuresMutex;
// Bumped on every ExecutorClosures mutation; hot paths cache membership reads
// per thread and skip the shared_mutex acquisition while the epoch is stable.
inline std::atomic<uint64_t> ExecutorClosuresEpoch{1};

inline std::atomic_bool JobStepLocked{true};
inline std::mutex JobHookMutex;
inline std::atomic_bool IsInitializedOnGame{false};
inline int InitStage = 6;

// WHSJ vtable hook
using JobStep_t = uintptr_t(__fastcall*)(uintptr_t Job, uintptr_t Stats);
inline JobStep_t OriginalStepFunction = nullptr;
inline uintptr_t LastWaitingHybridScriptsJob = 0;
inline uintptr_t* OriginalHybridJobVtable = nullptr;
inline uintptr_t* HybridJobVtable = nullptr;
// NOTE: caps identity is the single global ::MaxCapabilities (above). Do not
// add a second copy here: proto stamping uses &::MaxCapabilities and the
// is_executor_state proto check compares against that exact address.

// IMGui
inline int g_ToggleKey = VK_INSERT;
inline bool g_ErrorRedirection = false;
} // namespace Shared

static LuaTable* getcurrenv(lua_State* L)
{
    if (L->ci == L->base_ci)
        return L->gt;
    else
        return curr_func(L)->env;
}

static LUAU_NOINLINE TValue* pseudo2addr(lua_State* L, int idx)
{
    api_check(L, lua_ispseudo(idx));
    switch (idx)
    {
    case LUA_REGISTRYINDEX:
        return registry(L);
    case LUA_ENVIRONINDEX:
    {
        sethvalue(L, &L->global->pseudotemp, getcurrenv(L));
        return &L->global->pseudotemp;
    }
    case LUA_GLOBALSINDEX:
    {
        sethvalue(L, &L->global->pseudotemp, L->gt);
        return &L->global->pseudotemp;
    }
    default:
    {
        Closure* func = curr_func(L);
        idx = LUA_GLOBALSINDEX - idx;
        return (idx <= func->nupvalues) ? &func->c.upvals[idx - 1] : cast_to(TValue*, luaO_nilobject);
    }
    }
}

static LUAU_FORCEINLINE TValue* index2addr(lua_State* L, int idx)
{
    if (idx > 0)
    {
        TValue* o = L->base + (idx - 1);
        api_check(L, idx <= L->ci->top - L->base);
        if (o >= L->top)
            return cast_to(TValue*, luaO_nilobject);
        else
            return o;
    }
    else if (idx > LUA_REGISTRYINDEX)
    {
        api_check(L, idx != 0 && -idx <= L->top - L->base);
        return L->top + idx;
    }
    else
    {
        return pseudo2addr(L, idx);
    }
}
