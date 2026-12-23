#pragma once

#include <imgui.h>
#include <lstate.h>

namespace Drawing
{
// Payload behind a DrawFont userdata. The ImFont itself belongs to the render
// atlas and is never destroyed from here; `alive` only says whether the Lua
// handle may still be used.
struct DrawFontUdata
{
    ImFont* font = nullptr;
    float pixelSize = 0.0f;
    bool alive = false;
};

// Registers the global `DrawFont` table (DrawFont.Register).
void RegisterDrawFontGlobal(lua_State* L);

// Pushes a fresh DrawFont handle for an already registered font.
void PushDrawFont(lua_State* L, ImFont* font, float pixelSize);

// Validates TTF/OTF bytes and adds the font to the live atlas. Returns nullptr
// for non-font data, atlas budget failures, or when no ImGui context exists.
ImFont* RegisterFontBytes(const void* data, std::size_t dataLen, float pixelSize);

bool IsDrawFont(lua_State* L, int idx);
DrawFontUdata* ToDrawFont(lua_State* L, int idx);
} // namespace Drawing
