#pragma once

#include <lstate.h>

#include <functional>
#include <thread>

struct YieldState
{
    uintptr_t State;    // 0x0
    uintptr_t TimeUsed; // 0x8
    uintptr_t Useless;  // 0x10
};

struct YieldingLuaThread
{
    char Pad0[0x28];
    lua_State* L; // 0x28
};

using Yielded = std::function<int(lua_State*)>;

namespace Yielding
{
struct YieldResult
{
    Yielded Resume;
    bool IsError = false;
    std::string ErrorMessage;
};
int YieldExecution(lua_State* L, const std::function<Yielded()>& Function);
void RunYield();
// Stops and joins the yield worker pool and drops queued jobs. Called from the
// scheduler reset path after Shared::StateGeneration has advanced, so no
// worker can resume a thread belonging to the dying state.
void ResetLibraryState();
} // namespace Yielding
