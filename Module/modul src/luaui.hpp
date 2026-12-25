#pragma once

#include <lstate.h>
#include <lualib.h>

namespace Luaui
{
static int funcnameinc = 0;

void register_lib(lua_State* L);



void note_frame(float mouseX, float mouseY);



void run_on_render(lua_State* L);
void ResetLibraryState(lua_State* L);
}
