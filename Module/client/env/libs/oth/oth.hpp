#pragma once

#include <Windows.h>

#include <lstate.h>
#include <lualib.h>

#include <atomic>

namespace Oth
{
static int funcnameinc = 0;

int api_hook(lua_State* L);
int api_unhook(lua_State* L);
int api_iht(lua_State* L);
int api_got(lua_State* L);
int api_grc(lua_State* L);
int api_ih(lua_State* L);
int api_gh(lua_State* L);
int api_rh(lua_State* L);
int tc(lua_State* L);

void register_lib(lua_State* L);
void ResetLibrary();

// Anti-detection: check if a closure is hooked by oth, and get its original c.f
extern std::atomic<bool> g_inTrampoline;
extern std::atomic<int> g_trampolineGameThread;
// Per-OS-thread trampoline depth on the thread executing tc(): only that
// thread may be classified as the game thread while an original runs
// inside trampolinecall. The process-wide counters above cannot express
// that (a farm loop suspended inside trampolinecall left the counter
// raised for every other thread, misclassifying unrelated executor
// threads as game threads).
extern thread_local int t_trampolineDepth;
bool IsHookedClosure(Closure* c);
lua_CFunction GetOriginalCF(Closure* c);
lua_State* GetOriginalThread(lua_State* L);
bool TryGetFakeFrame(lua_State* L, int level, std::string& outName, int& outLine, int* outFuncRef = nullptr);
} // namespace Oth
