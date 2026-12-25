#pragma once

#include <imgui.h>
#include <lstate.h>

namespace Drawing
{



struct DrawFontUdata
{
    ImFont* font = nullptr;
    float pixelSize = 0.0f;
    bool alive = false;
};


void RegisterDrawFontGlobal(lua_State* L);


void PushDrawFont(lua_State* L, ImFont* font, float pixelSize);

ImFont* RegisterFontBytes(const char* data, size_t len, float pixelSize);
bool IsDrawFont(lua_State* L, int idx);
DrawFontUdata* ToDrawFont(lua_State* L, int idx);
}
