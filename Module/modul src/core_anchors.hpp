#pragma once

#include <lua.h>

#include <cstdint>

namespace Script
{



struct CoreAnchors
{
    int GuiRef = LUA_NOREF;
    int PackagesRef = LUA_NOREF;
    uintptr_t GuiPtr = 0;
    uintptr_t PackagesPtr = 0;
};

void CaptureCoreAnchors(lua_State* L, CoreAnchors& anchors);
void AppendCoreScripts(lua_State* L, int resultIndex, int& count);
bool ScriptUnderCore(lua_State* L, int idx, const CoreAnchors& anchors);
bool ScriptUnderCorePtr(uintptr_t instAddr, const CoreAnchors& anchors) noexcept;
}
