#pragma once

#include <imgui.h>
#include <lstate.h>
#include <lualib.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace DrawingImmediate
{
// Shared ownership between a PaintCallback and the PaintHandle connection
// that created it, so a :Once callback firing and a later Disconnect/__gc
// never unref the same Lua registry slot twice.
struct PaintSlot
{
    int ref = LUA_NOREF;
    bool active = true;
};

struct PaintCallback
{
    int id = 0;
    std::shared_ptr<PaintSlot> slot;
    int zIndex = 0;
    bool once = false;
};

struct PaintPaintPaint
{
    int zIndex = 0;
    ImDrawList* drawList = nullptr;
};

struct PaintHandle
{
    int zIndex = 0;
    struct Conn
    {
        int id;
        std::shared_ptr<PaintSlot> slot;
    };
    std::vector<Conn> connections;
};

extern std::vector<PaintCallback> g_PaintCallbacks;
extern std::mutex g_PaintMutex;

extern std::atomic<bool> g_InPaint;
extern PaintPaintPaint g_CurrentPaint;

extern std::atomic<int> g_ScreenWidth;
extern std::atomic<int> g_ScreenHeight;

bool IsInPaint();
void Render(lua_State* L);
void RenderOverlay();
void ClearAll();

int L_PH_Connect(lua_State* L);
int L_PH_Once(lua_State* L);
int L_PH_Disconnect(lua_State* L);
int L_PH_Clear(lua_State* L);

int L_GetPaint(lua_State* L);

int L_Line(lua_State* L);
int L_Circle(lua_State* L);
int L_FilledCircle(lua_State* L);
int L_Triangle(lua_State* L);
int L_FilledTriangle(lua_State* L);
int L_Rectangle(lua_State* L);
int L_FilledRectangle(lua_State* L);
int L_Quad(lua_State* L);
int L_FilledQuad(lua_State* L);
int L_Text(lua_State* L);
int L_OutlinedText(lua_State* L);

void register_lib(lua_State* L);
} // namespace DrawingImmediate
