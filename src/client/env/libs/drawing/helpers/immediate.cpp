#include "client/env/libs/drawing/helpers/immediate.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/drawing/drawing.hpp"
#include "client/env/libs/drawing/helpers/drawfont.hpp"
#include "core/globals.hpp"
#include "utils/utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace DrawingImmediate
{
std::vector<PaintCallback> g_PaintCallbacks;
std::mutex g_PaintMutex;

std::atomic<bool> g_InPaint{false};
PaintPaintPaint g_CurrentPaint{};

std::atomic<int> g_ScreenWidth{0};
std::atomic<int> g_ScreenHeight{0};

static const char* kPaintHandleMeta = ("DrawingImmediate_PaintHandle");
static std::atomic<int> g_NextConnId{1};

bool IsInPaint()
{
    return g_InPaint.load(std::memory_order_relaxed);
}
} // namespace DrawingImmediate

namespace DrawingImmediate
{
inline ImU32 PackColor(float r, float g, float b, float a)
{
    auto ch = [](float v) -> int
    {
        // NaN fails both comparisons and maps to 0 instead of UB.
        if (!(v > 0.0f))
            return 0;
        if (v >= 1.0f)
            return 255;
        return (int)(v * 255.0f + 0.5f);
    };
    return IM_COL32(ch(r), ch(g), ch(b), ch(a));
}

inline float ReadOpacity(lua_State* L, int idx, float fallback = 1.0f)
{
    if (lua_isnoneornil(L, idx))
        return fallback;
    const float v = (float)luaL_checknumber(L, idx);
    if (!std::isfinite(v))
        return fallback;
    if (v < 0.0f)
        return 0.0f;
    if (v > 1.0f)
        return 1.0f;
    return v;
}

inline bool ReadColor3(lua_State* L, int idx, float& r, float& g, float& b)
{
    if (lua_isnil(L, idx))
        return false;
    idx = lua_absindex(L, idx);
    lua_getfield(L, idx, ("R"));
    lua_getfield(L, idx, ("G"));
    lua_getfield(L, idx, ("B"));
    if (lua_isnumber(L, -3) && lua_isnumber(L, -2) && lua_isnumber(L, -1))
    {
        r = (float)lua_tonumber(L, -3);
        g = (float)lua_tonumber(L, -2);
        b = (float)lua_tonumber(L, -1);
        lua_pop(L, 3);
        return true;
    }
    lua_pop(L, 3);
    return false;
}

inline void ReadColor3OrWhite(lua_State* L, int idx, float& r, float& g, float& b)
{
    r = 1.0f;
    g = 1.0f;
    b = 1.0f;
    ReadColor3(L, idx, r, g, b);
}

inline bool ReadVector2(lua_State* L, int idx, float& x, float& y)
{
    if (lua_isnil(L, idx))
        return false;
    idx = lua_absindex(L, idx);
    lua_getfield(L, idx, ("X"));
    lua_getfield(L, idx, ("Y"));
    if (lua_isnumber(L, -2) && lua_isnumber(L, -1))
    {
        x = (float)lua_tonumber(L, -2);
        y = (float)lua_tonumber(L, -1);
        lua_pop(L, 2);
        return true;
    }
    lua_pop(L, 2);
    return false;
}

inline bool CheckPaint(lua_State* L)
{
    if (!IsInPaint())
    {
        luaL_error(L, ("drawing function called outside of paint callback"));
        return false;
    }
    return true;
}

struct ImmediateCmd
{
    enum Type
    {
        Line,
        Circle,
        CircleFilled,
        Triangle,
        TriangleFilled,
        Rect,
        RectFilled,
        Quad,
        QuadFilled,
        Text
    };
    Type type;
    ImVec2 p1{}, p2{}, p3{}, p4{};
    ImU32 col = 0;
    ImU32 outlineCol = 0;
    float thickness = 1.0f;
    float radius = 0.0f;
    float rounding = 0.0f;
    int segments = 0;
    ImFont* font = nullptr;
    int fontIndex = 0;
    float fontSize = 0.0f;
    bool center = false;
    bool outline = false;
    std::string text;
};

static std::vector<ImmediateCmd> g_PendingCmds;
static std::vector<ImmediateCmd> g_SubmittedCmds;
static std::mutex g_CmdMutex;

// A paint callback can run arbitrary Lua; these caps keep one frame's command
// list bounded and keep NaN/inf geometry out of ImGui's path generators.
constexpr std::size_t kMaxPendingCmds = 32768;
constexpr std::size_t kMaxImmediateTextBytes = 16384;

inline bool FinitePoint(const ImVec2& p)
{
    return std::isfinite(p.x) && std::isfinite(p.y);
}

inline void EnqueueCmd(ImmediateCmd&& c)
{
    if (g_PendingCmds.size() >= kMaxPendingCmds)
        return;
    if (!FinitePoint(c.p1) || !FinitePoint(c.p2) || !FinitePoint(c.p3) || !FinitePoint(c.p4))
        return;
    if (!std::isfinite(c.thickness) || c.thickness <= 0.0f)
        c.thickness = 1.0f;
    if (c.thickness > 1024.0f)
        c.thickness = 1024.0f;
    if (c.type == ImmediateCmd::Circle || c.type == ImmediateCmd::CircleFilled)
    {
        if (!std::isfinite(c.radius) || c.radius <= 0.0f)
            return;
        if (c.radius > 1.0e6f)
            c.radius = 1.0e6f;
    }
    if (c.segments < 0)
        c.segments = 0;
    if (c.segments > 512)
        c.segments = 512;
    if (!std::isfinite(c.rounding) || c.rounding < 0.0f)
        c.rounding = 0.0f;
    if (c.rounding > 4096.0f)
        c.rounding = 4096.0f;
    if (c.type == ImmediateCmd::Text)
    {
        if (!std::isfinite(c.fontSize) || c.fontSize <= 0.0f)
            c.fontSize = 14.0f;
        if (c.fontSize > 1024.0f)
            c.fontSize = 1024.0f;
        if (c.text.size() > kMaxImmediateTextBytes)
            return;
    }
    g_PendingCmds.push_back(std::move(c));
}

struct ImmediateDrawListProxy
{
    void AddLine(const ImVec2& p1, const ImVec2& p2, ImU32 col, float thickness = 1.0f)
    {
        ImmediateCmd c{ImmediateCmd::Line};
        c.p1 = p1;
        c.p2 = p2;
        c.col = col;
        c.thickness = thickness;
        EnqueueCmd(std::move(c));
    }
    void AddCircle(const ImVec2& center, float radius, ImU32 col, int num_segments = 0, float thickness = 1.0f)
    {
        ImmediateCmd c{ImmediateCmd::Circle};
        c.p1 = center;
        c.radius = radius;
        c.col = col;
        c.segments = num_segments;
        c.thickness = thickness;
        EnqueueCmd(std::move(c));
    }
    void AddCircleFilled(const ImVec2& center, float radius, ImU32 col, int num_segments = 0)
    {
        ImmediateCmd c{ImmediateCmd::CircleFilled};
        c.p1 = center;
        c.radius = radius;
        c.col = col;
        c.segments = num_segments;
        EnqueueCmd(std::move(c));
    }
    void AddTriangle(const ImVec2& p1, const ImVec2& p2, const ImVec2& p3, ImU32 col, float thickness = 1.0f)
    {
        ImmediateCmd c{ImmediateCmd::Triangle};
        c.p1 = p1;
        c.p2 = p2;
        c.p3 = p3;
        c.col = col;
        c.thickness = thickness;
        EnqueueCmd(std::move(c));
    }
    void AddTriangleFilled(const ImVec2& p1, const ImVec2& p2, const ImVec2& p3, ImU32 col)
    {
        ImmediateCmd c{ImmediateCmd::TriangleFilled};
        c.p1 = p1;
        c.p2 = p2;
        c.p3 = p3;
        c.col = col;
        EnqueueCmd(std::move(c));
    }
    void AddRect(const ImVec2& pmin, const ImVec2& pmax, ImU32 col, float rounding = 0.0f, ImDrawFlags = 0,
                 float thickness = 1.0f)
    {
        ImmediateCmd c{ImmediateCmd::Rect};
        c.p1 = pmin;
        c.p2 = pmax;
        c.col = col;
        c.rounding = rounding;
        c.thickness = thickness;
        EnqueueCmd(std::move(c));
    }
    void AddRectFilled(const ImVec2& pmin, const ImVec2& pmax, ImU32 col, float rounding = 0.0f)
    {
        ImmediateCmd c{ImmediateCmd::RectFilled};
        c.p1 = pmin;
        c.p2 = pmax;
        c.col = col;
        c.rounding = rounding;
        EnqueueCmd(std::move(c));
    }
    void AddQuad(const ImVec2& p1, const ImVec2& p2, const ImVec2& p3, const ImVec2& p4, ImU32 col,
                 float thickness = 1.0f)
    {
        ImmediateCmd c{ImmediateCmd::Quad};
        c.p1 = p1;
        c.p2 = p2;
        c.p3 = p3;
        c.p4 = p4;
        c.col = col;
        c.thickness = thickness;
        EnqueueCmd(std::move(c));
    }
    void AddQuadFilled(const ImVec2& p1, const ImVec2& p2, const ImVec2& p3, const ImVec2& p4, ImU32 col)
    {
        ImmediateCmd c{ImmediateCmd::QuadFilled};
        c.p1 = p1;
        c.p2 = p2;
        c.p3 = p3;
        c.p4 = p4;
        c.col = col;
        EnqueueCmd(std::move(c));
    }
    void AddText(const ImVec2& pos, ImU32 col, const char* text_begin, float font_size = 0.0f)
    {
        ImmediateCmd c{ImmediateCmd::Text};
        c.fontSize = font_size;
        c.p1 = pos;
        c.col = col;
        c.text = text_begin ? text_begin : "";
        EnqueueCmd(std::move(c));
    }
    void AddText(const ImFont* font, float font_size, const ImVec2& pos, ImU32 col, const char* text_begin)
    {
        ImmediateCmd c{ImmediateCmd::Text};
        c.font = const_cast<ImFont*>(font);
        c.fontSize = font_size;
        c.p1 = pos;
        c.col = col;
        c.text = text_begin ? text_begin : "";
        EnqueueCmd(std::move(c));
    }
};

static ImmediateDrawListProxy g_ProxyDrawList;

inline ImmediateDrawListProxy* GetDL()
{
    return &g_ProxyDrawList;
}

PaintHandle* GetPaintHandle(lua_State* L, int idx)
{
    if (!lua_isuserdata(L, idx))
        return nullptr;
    void* ud = lua_touserdata(L, idx);
    if (!ud)
        return nullptr;
    if (!lua_getmetatable(L, idx))
        return nullptr;
    luaL_getmetatable(L, kPaintHandleMeta);
    bool ok = lua_rawequal(L, -1, -2) != 0;
    lua_pop(L, 2);
    return ok ? static_cast<PaintHandle*>(ud) : nullptr;
}

// Removes the callback with the matching id and releases the Lua ref exactly
// once, whether the consumer is Once, Disconnect, Clear or __gc.
static void DetachConnection(lua_State* L, PaintHandle::Conn& conn)
{
    int refToUnref = LUA_NOREF;
    {
        std::lock_guard<std::mutex> lk(g_PaintMutex);
        auto& vec = g_PaintCallbacks;
        vec.erase(std::remove_if(vec.begin(), vec.end(),
                                 [&](const PaintCallback& cb) { return cb.id == conn.id; }),
                  vec.end());
        if (conn.slot)
        {
            conn.slot->active = false;
            if (conn.slot->ref != LUA_NOREF)
            {
                refToUnref = conn.slot->ref;
                conn.slot->ref = LUA_NOREF;
            }
        }
    }
    if (refToUnref != LUA_NOREF && refToUnref != LUA_REFNIL)
        lua_unref(L, refToUnref);
}

int L_PH_Gc(lua_State* L)
{
    PaintHandle* ph = GetPaintHandle(L, 1);
    if (!ph)
        return 0;
    for (auto& c : ph->connections)
        DetachConnection(L, c);
    // Free the vector storage but leave a valid empty object in place; a
    // resurrected handle must not hold a destroyed std::vector.
    std::vector<PaintHandle::Conn>().swap(ph->connections);
    return 0;
}

void EnsurePaintHandleMeta(lua_State* L)
{
    luaL_getmetatable(L, kPaintHandleMeta);
    if (!lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    lua_pop(L, 1);

    luaL_newmetatable(L, kPaintHandleMeta);

    lua_newtable(L);
    lua_pushcfunction(L, L_PH_Connect, ("Connect"));
    lua_setfield(L, -2, ("Connect"));
    lua_pushcfunction(L, L_PH_Once, ("Once"));
    lua_setfield(L, -2, ("Once"));
    lua_pushcfunction(L, L_PH_Disconnect, ("Disconnect"));
    lua_setfield(L, -2, ("Disconnect"));
    lua_pushcfunction(L, L_PH_Clear, ("Clear"));
    lua_setfield(L, -2, ("Clear"));

    lua_pushcfunction(L, L_PH_Gc, ("__gc"));
    lua_setfield(L, -2, ("__gc"));

    lua_setfield(L, -2, ("__index"));

    lua_pushstring(L, ("PaintHandle"));
    lua_setfield(L, -2, ("__type"));
    lua_pushstring(L, ("The metatable is locked"));
    lua_setfield(L, -2, ("__metatable"));

    lua_pop(L, 1);
}
} // namespace DrawingImmediate

namespace DrawingImmediate
{
static int FinishConnect(lua_State* L, PaintHandle* ph, bool once)
{
    luaL_checktype(L, 2, LUA_TFUNCTION);

    lua_pushvalue(L, 2);
    int ref = lua_ref(L, -1);
    lua_pop(L, 1);
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
    {
        luaL_error(L, ("Connect: could not reference callback"));
        return 0;
    }

    auto slot = std::make_shared<PaintSlot>();
    slot->ref = ref;
    slot->active = true;

    int id = g_NextConnId.fetch_add(1, std::memory_order_relaxed);
    ph->connections.push_back({id, slot});
    {
        std::lock_guard<std::mutex> lk(g_PaintMutex);
        g_PaintCallbacks.push_back({id, slot, ph->zIndex, once});
    }

    lua_newtable(L);
    lua_pushvalue(L, 1);
    lua_pushinteger(L, id);
    lua_pushcclosure(
        L,
        [](lua_State* L) -> int
        {
            PaintHandle* handle = static_cast<PaintHandle*>(lua_touserdata(L, lua_upvalueindex(1)));
            int connId = (int)lua_tointeger(L, lua_upvalueindex(2));
            if (!handle)
                return 0;
            for (auto it = handle->connections.begin(); it != handle->connections.end(); ++it)
            {
                if (it->id == connId)
                {
                    DetachConnection(L, *it);
                    handle->connections.erase(it);
                    break;
                }
            }
            return 0;
        },
        "Disconnect", 2);
    lua_setfield(L, -2, "Disconnect");
    return 1;
}

int L_PH_Connect(lua_State* L)
{
    PaintHandle* ph = GetPaintHandle(L, 1);
    if (!ph)
    {
        luaL_error(L, ("Connect: invalid PaintHandle"));
        return 0;
    }
    return FinishConnect(L, ph, false);
}

int L_PH_Once(lua_State* L)
{
    PaintHandle* ph = GetPaintHandle(L, 1);
    if (!ph)
    {
        luaL_error(L, ("Once: invalid PaintHandle"));
        return 0;
    }
    return FinishConnect(L, ph, true);
}

int L_PH_Disconnect(lua_State* L)
{
    PaintHandle* ph = GetPaintHandle(L, 1);
    if (!ph)
    {
        luaL_error(L, ("Disconnect: invalid PaintHandle"));
        return 0;
    }

    int id = (int)luaL_checkinteger(L, 2);
    for (auto it = ph->connections.begin(); it != ph->connections.end(); ++it)
    {
        if (it->id == id)
        {
            DetachConnection(L, *it);
            ph->connections.erase(it);
            break;
        }
    }
    return 0;
}

int L_PH_Clear(lua_State* L)
{
    PaintHandle* ph = GetPaintHandle(L, 1);
    if (!ph)
    {
        luaL_error(L, ("Clear: invalid PaintHandle"));
        return 0;
    }

    for (auto& c : ph->connections)
        DetachConnection(L, c);
    ph->connections.clear();
    return 0;
}
} // namespace DrawingImmediate

namespace DrawingImmediate
{
int L_GetPaint(lua_State* L)
{
    int zIndex = (int)luaL_optinteger(L, 1, 0);

    EnsurePaintHandleMeta(L);

    PaintHandle* ph = static_cast<PaintHandle*>(lua_newuserdata(L, sizeof(PaintHandle)));
    new (ph) PaintHandle();
    ph->zIndex = zIndex;

    luaL_getmetatable(L, kPaintHandleMeta);
    lua_setmetatable(L, -2);

    return 1;
}
} // namespace DrawingImmediate

namespace DrawingImmediate
{
// Reads the `font` argument: either a legacy font enum number or a DrawFont
// handle from DrawFont.Register.
static void ReadFontArg(lua_State* L, int idx, ImFont*& outFont, int& outIndex)
{
    outFont = nullptr;
    outIndex = 0;
    if (lua_isnoneornil(L, idx))
        return;
    if (lua_isnumber(L, idx))
    {
        outIndex = (int)lua_tointeger(L, idx);
        return;
    }
    Drawing::DrawFontUdata* df = Drawing::ToDrawFont(L, idx);
    if (df)
    {
        if (!df->alive || !df->font)
            luaL_argerror(L, idx, ("invalid DrawFont"));
        outFont = df->font;
        return;
    }
    luaL_argerror(L, idx, ("font expected"));
}

static ImFont* ResolveFont(const ImmediateCmd& c)
{
    if (c.font)
        return c.font;
    // DrawingImmediate.Fonts: Default=0, SansSerif=1, Monospace=2, UI=3, Code=4.
    // Drawing's atlas exposes 4 faces (UI/System/Plex/Monospace).
    switch (c.fontIndex)
    {
    case 2:
    case 4:
        return Drawing::PickFont(3);
    default:
        return Drawing::PickFont(0);
    }
}

// Line(from: Vector2, to: Vector2, color: Color3, opacity: number?, thickness: number?)
int L_Line(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float x1, y1, x2, y2;
    if (!ReadVector2(L, 1, x1, y1) || !ReadVector2(L, 2, x2, y2))
    {
        luaL_error(L, ("Line: invalid Vector2 arguments"));
        return 0;
    }

    float r, g, b;
    ReadColor3OrWhite(L, 3, r, g, b);
    const float opacity = ReadOpacity(L, 4);
    const float thickness = (float)luaL_optnumber(L, 5, 1.0f);

    GetDL()->AddLine(ImVec2(x1, y1), ImVec2(x2, y2), PackColor(r, g, b, opacity), thickness);
    return 0;
}

// Circle(center: Vector2, radius: number, color: Color3, opacity: number?, sides: number?, thickness: number?)
int L_Circle(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float px, py;
    if (!ReadVector2(L, 1, px, py))
    {
        luaL_error(L, ("Circle: invalid Vector2 center"));
        return 0;
    }

    const float radius = (float)luaL_checknumber(L, 2);
    float r, g, b;
    ReadColor3OrWhite(L, 3, r, g, b);
    const float opacity = ReadOpacity(L, 4);
    const int sides = (int)luaL_optinteger(L, 5, 24);
    const float thickness = (float)luaL_optnumber(L, 6, 1.0f);

    GetDL()->AddCircle(ImVec2(px, py), radius, PackColor(r, g, b, opacity), sides, thickness);
    return 0;
}

// FilledCircle(center: Vector2, radius: number, color: Color3, sides: number?, opacity: number?)
int L_FilledCircle(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float px, py;
    if (!ReadVector2(L, 1, px, py))
    {
        luaL_error(L, ("FilledCircle: invalid Vector2 center"));
        return 0;
    }

    const float radius = (float)luaL_checknumber(L, 2);
    float r, g, b;
    ReadColor3OrWhite(L, 3, r, g, b);
    const int sides = (int)luaL_optinteger(L, 4, 24);
    const float opacity = ReadOpacity(L, 5);

    GetDL()->AddCircleFilled(ImVec2(px, py), radius, PackColor(r, g, b, opacity), sides);
    return 0;
}

// Triangle(a: Vector2, b: Vector2, c: Vector2, color: Color3, opacity: number?, thickness: number?)
int L_Triangle(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float ax, ay, bx, by, cx, cy;
    if (!ReadVector2(L, 1, ax, ay) || !ReadVector2(L, 2, bx, by) || !ReadVector2(L, 3, cx, cy))
    {
        luaL_error(L, ("Triangle: invalid Vector2 arguments"));
        return 0;
    }

    float r, g, b;
    ReadColor3OrWhite(L, 4, r, g, b);
    const float opacity = ReadOpacity(L, 5);
    const float thickness = (float)luaL_optnumber(L, 6, 1.0f);

    GetDL()->AddTriangle(ImVec2(ax, ay), ImVec2(bx, by), ImVec2(cx, cy), PackColor(r, g, b, opacity), thickness);
    return 0;
}

// FilledTriangle(a: Vector2, b: Vector2, c: Vector2, color: Color3, opacity: number?)
int L_FilledTriangle(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float ax, ay, bx, by, cx, cy;
    if (!ReadVector2(L, 1, ax, ay) || !ReadVector2(L, 2, bx, by) || !ReadVector2(L, 3, cx, cy))
    {
        luaL_error(L, ("FilledTriangle: invalid Vector2 arguments"));
        return 0;
    }

    float r, g, b;
    ReadColor3OrWhite(L, 4, r, g, b);
    const float opacity = ReadOpacity(L, 5);

    GetDL()->AddTriangleFilled(ImVec2(ax, ay), ImVec2(bx, by), ImVec2(cx, cy), PackColor(r, g, b, opacity));
    return 0;
}

// Rectangle(topLeft: Vector2, size: Vector2, color: Color3, opacity: number?, rounding: number?, thickness: number?)
int L_Rectangle(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float px, py, sx, sy;
    if (!ReadVector2(L, 1, px, py) || !ReadVector2(L, 2, sx, sy))
    {
        luaL_error(L, ("Rectangle: invalid Vector2 arguments"));
        return 0;
    }

    float r, g, b;
    ReadColor3OrWhite(L, 3, r, g, b);
    const float opacity = ReadOpacity(L, 4);
    const float rounding = (float)luaL_optnumber(L, 5, 0.0f);
    const float thickness = (float)luaL_optnumber(L, 6, 1.0f);

    GetDL()->AddRect(ImVec2(px, py), ImVec2(px + sx, py + sy), PackColor(r, g, b, opacity), rounding, 0, thickness);
    return 0;
}

// FilledRectangle(topLeft: Vector2, size: Vector2, color: Color3, opacity: number?, rounding: number?)
int L_FilledRectangle(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float px, py, sx, sy;
    if (!ReadVector2(L, 1, px, py) || !ReadVector2(L, 2, sx, sy))
    {
        luaL_error(L, ("FilledRectangle: invalid Vector2 arguments"));
        return 0;
    }

    float r, g, b;
    ReadColor3OrWhite(L, 3, r, g, b);
    const float opacity = ReadOpacity(L, 4);
    const float rounding = (float)luaL_optnumber(L, 5, 0.0f);

    GetDL()->AddRectFilled(ImVec2(px, py), ImVec2(px + sx, py + sy), PackColor(r, g, b, opacity), rounding);
    return 0;
}

// Quad(a-d: Vector2, color: Color3, opacity: number?, thickness: number?)
int L_Quad(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float ax, ay, bx, by, cx, cy, dx, dy;
    if (!ReadVector2(L, 1, ax, ay) || !ReadVector2(L, 2, bx, by) || !ReadVector2(L, 3, cx, cy) ||
        !ReadVector2(L, 4, dx, dy))
    {
        luaL_error(L, ("Quad: invalid Vector2 arguments"));
        return 0;
    }

    float r, g, b;
    ReadColor3OrWhite(L, 5, r, g, b);
    const float opacity = ReadOpacity(L, 6);
    const float thickness = (float)luaL_optnumber(L, 7, 1.0f);

    GetDL()->AddQuad(ImVec2(ax, ay), ImVec2(bx, by), ImVec2(cx, cy), ImVec2(dx, dy), PackColor(r, g, b, opacity),
                     thickness);
    return 0;
}

// FilledQuad(a-d: Vector2, color: Color3, opacity: number?)
int L_FilledQuad(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float ax, ay, bx, by, cx, cy, dx, dy;
    if (!ReadVector2(L, 1, ax, ay) || !ReadVector2(L, 2, bx, by) || !ReadVector2(L, 3, cx, cy) ||
        !ReadVector2(L, 4, dx, dy))
    {
        luaL_error(L, ("FilledQuad: invalid Vector2 arguments"));
        return 0;
    }

    float r, g, b;
    ReadColor3OrWhite(L, 5, r, g, b);
    const float opacity = ReadOpacity(L, 6);

    GetDL()->AddQuadFilled(ImVec2(ax, ay), ImVec2(bx, by), ImVec2(cx, cy), ImVec2(dx, dy), PackColor(r, g, b, opacity));
    return 0;
}

// Text(position: Vector2, font: number|DrawFont, size: number, color: Color3, opacity: number?, text: string, center: boolean?)
int L_Text(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float px, py;
    if (!ReadVector2(L, 1, px, py))
    {
        luaL_error(L, ("Text: invalid Vector2 position"));
        return 0;
    }

    ImFont* customFont = nullptr;
    int fontIndex = 0;
    ReadFontArg(L, 2, customFont, fontIndex);
    const float fontSize = (float)luaL_checknumber(L, 3);

    float r, g, b;
    ReadColor3OrWhite(L, 4, r, g, b);
    const float opacity = ReadOpacity(L, 5);

    size_t textLen = 0;
    const char* text = luaL_checklstring(L, 6, &textLen);
    const bool center = lua_toboolean(L, 7) != 0;

    ImmediateCmd c{ImmediateCmd::Text};
    c.p1 = ImVec2(px, py);
    c.font = customFont;
    c.fontIndex = fontIndex;
    c.fontSize = fontSize;
    c.col = PackColor(r, g, b, opacity);
    c.text.assign(text ? text : "", textLen);
    c.center = center;
    EnqueueCmd(std::move(c));
    return 0;
}

// OutlinedText(position, font, size, color, opacity, outlineColor, outlineOpacity, text, center)
int L_OutlinedText(lua_State* L)
{
    if (!CheckPaint(L))
        return 0;

    float px, py;
    if (!ReadVector2(L, 1, px, py))
    {
        luaL_error(L, ("OutlinedText: invalid Vector2 position"));
        return 0;
    }

    ImFont* customFont = nullptr;
    int fontIndex = 0;
    ReadFontArg(L, 2, customFont, fontIndex);
    const float fontSize = (float)luaL_checknumber(L, 3);

    float r, g, b;
    ReadColor3OrWhite(L, 4, r, g, b);
    const float opacity = ReadOpacity(L, 5);

    float or_, og, ob;
    ReadColor3OrWhite(L, 6, or_, og, ob);
    const float outlineOpacity = ReadOpacity(L, 7);

    size_t textLen = 0;
    const char* text = luaL_checklstring(L, 8, &textLen);
    const bool center = lua_toboolean(L, 9) != 0;

    ImmediateCmd c{ImmediateCmd::Text};
    c.p1 = ImVec2(px, py);
    c.font = customFont;
    c.fontIndex = fontIndex;
    c.fontSize = fontSize;
    c.col = PackColor(r, g, b, opacity);
    c.outline = true;
    c.outlineCol = PackColor(or_, og, ob, outlineOpacity);
    c.text.assign(text ? text : "", textLen);
    c.center = center;
    EnqueueCmd(std::move(c));
    return 0;
}
} // namespace DrawingImmediate

namespace DrawingImmediate
{
void ClearAll()
{
    {
        std::lock_guard<std::mutex> lk(g_PaintMutex);
        g_PaintCallbacks.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_CmdMutex);
        g_PendingCmds.clear();
        g_SubmittedCmds.clear();
    }
}

void Render(lua_State* L)
{
    if (!L)
        return;

    // Snapshot under lock, then release before calling Lua callbacks
    // This prevents deadlock if a callback calls Connect/Disconnect.
    // Buffer is reused across frames (Render runs on the single step
    // thread): no heap allocation per frame in steady state.
    thread_local std::vector<PaintCallback> snapshot;
    {
        std::lock_guard<std::mutex> lk(g_PaintMutex);
        if (g_PaintCallbacks.empty())
        {
            std::lock_guard<std::mutex> clk(g_CmdMutex);
            g_SubmittedCmds.clear();
            return;
        }
        snapshot.assign(g_PaintCallbacks.begin(), g_PaintCallbacks.end());
    }

    // Sort by zIndex (skipped for the common 0/1-callback case)
    if (snapshot.size() > 1)
        std::sort(snapshot.begin(), snapshot.end(),
                  [](const PaintCallback& a, const PaintCallback& b) { return a.zIndex < b.zIndex; });

    g_PendingCmds.clear();
    g_InPaint.store(true, std::memory_order_relaxed);

    for (const auto& cb : snapshot)
    {
        int ref = LUA_NOREF;
        {
            std::lock_guard<std::mutex> lk(g_PaintMutex);
            if (!cb.slot || !cb.slot->active || cb.slot->ref == LUA_NOREF)
                continue;
            ref = cb.slot->ref;
            if (cb.once)
            {
                auto& vec = g_PaintCallbacks;
                vec.erase(std::remove_if(vec.begin(), vec.end(),
                                         [&](const PaintCallback& entry) { return entry.id == cb.id; }),
                          vec.end());
                cb.slot->ref = LUA_NOREF;
                cb.slot->active = false;
            }
        }
        if (ref == LUA_NOREF)
            continue;

        g_CurrentPaint.zIndex = cb.zIndex;
        g_CurrentPaint.drawList = nullptr;

        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        if (lua_isfunction(L, -1))
        {
            if (lua_pcall(L, 0, 0, 0) != 0)
            {
                const char* err = lua_tostring(L, -1);
                static std::string lastErr;
                std::string curErr = err ? err : "non-string error";
                if (curErr != lastErr)
                {
                    lastErr = curErr;
                    lua_getglobal(L, "warn");
                    if (lua_isfunction(L, -1))
                    {
                        lua_pushfstring(L, "[DrawingImmediate] callback error: %s", curErr.c_str());
                        if (lua_pcall(L, 1, 0, 0) != 0)
                            lua_pop(L, 1);
                    }
                    else
                    {
                        lua_pop(L, 1);
                    }
                }
                lua_pop(L, 1);
            }
        }
        else
        {
            lua_pop(L, 1);
        }

        if (cb.once)
            lua_unref(L, ref);
    }

    g_InPaint.store(false, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> clk(g_CmdMutex);
        g_SubmittedCmds.swap(g_PendingCmds);
        g_PendingCmds.clear();
    }
}

void RenderOverlay()
{
    g_ScreenWidth.store((int)ImGui::GetIO().DisplaySize.x, std::memory_order_relaxed);
    g_ScreenHeight.store((int)ImGui::GetIO().DisplaySize.y, std::memory_order_relaxed);

    std::vector<ImmediateCmd> cmds;
    {
        std::lock_guard<std::mutex> clk(g_CmdMutex);
        if (g_SubmittedCmds.empty())
            return;
        cmds = g_SubmittedCmds;
    }

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (!dl)
        return;

    for (const auto& c : cmds)
    {
        switch (c.type)
        {
        case ImmediateCmd::Line:
            dl->AddLine(c.p1, c.p2, c.col, c.thickness);
            break;
        case ImmediateCmd::Circle:
            dl->AddCircle(c.p1, c.radius, c.col, c.segments, c.thickness);
            break;
        case ImmediateCmd::CircleFilled:
            dl->AddCircleFilled(c.p1, c.radius, c.col, c.segments);
            break;
        case ImmediateCmd::Triangle:
            dl->AddTriangle(c.p1, c.p2, c.p3, c.col, c.thickness);
            break;
        case ImmediateCmd::TriangleFilled:
            dl->AddTriangleFilled(c.p1, c.p2, c.p3, c.col);
            break;
        case ImmediateCmd::Rect:
            dl->AddRect(c.p1, c.p2, c.col, c.rounding, 0, c.thickness);
            break;
        case ImmediateCmd::RectFilled:
            dl->AddRectFilled(c.p1, c.p2, c.col, c.rounding);
            break;
        case ImmediateCmd::Quad:
            dl->AddQuad(c.p1, c.p2, c.p3, c.p4, c.col, c.thickness);
            break;
        case ImmediateCmd::QuadFilled:
            dl->AddQuadFilled(c.p1, c.p2, c.p3, c.p4, c.col);
            break;
        case ImmediateCmd::Text:
        {
            ImFont* font = ResolveFont(c);
            if (!font)
                break;
            ImVec2 pos = c.p1;
            if (c.center)
            {
                const ImVec2 bounds = font->CalcTextSizeA(c.fontSize, FLT_MAX, 0.0f, c.text.c_str());
                pos.x -= bounds.x * 0.5f;
            }
            if (c.outline)
            {
                const float ox = 1.0f, oy = 1.0f;
                dl->AddText(font, c.fontSize, ImVec2(pos.x - ox, pos.y), c.outlineCol, c.text.c_str());
                dl->AddText(font, c.fontSize, ImVec2(pos.x + ox, pos.y), c.outlineCol, c.text.c_str());
                dl->AddText(font, c.fontSize, ImVec2(pos.x, pos.y - oy), c.outlineCol, c.text.c_str());
                dl->AddText(font, c.fontSize, ImVec2(pos.x, pos.y + oy), c.outlineCol, c.text.c_str());
            }
            dl->AddText(font, c.fontSize, pos, c.col, c.text.c_str());
            break;
        }
        }
    }
}
} // namespace DrawingImmediate

namespace DrawingImmediate
{
static int g_FuncNameInc = 0;

void register_lib(lua_State* L)
{
    g_FuncNameInc = 0;

    // Create DrawingImmediate table
    lua_newtable(L);

    Environment->make_table_function(L, ("GetPaint"), L_GetPaint, g_FuncNameInc++);

    Environment->make_table_function(L, ("Line"), L_Line, g_FuncNameInc++);
    Environment->make_table_function(L, ("Circle"), L_Circle, g_FuncNameInc++);
    Environment->make_table_function(L, ("FilledCircle"), L_FilledCircle, g_FuncNameInc++);
    Environment->make_table_function(L, ("Triangle"), L_Triangle, g_FuncNameInc++);
    Environment->make_table_function(L, ("FilledTriangle"), L_FilledTriangle, g_FuncNameInc++);
    Environment->make_table_function(L, ("Rectangle"), L_Rectangle, g_FuncNameInc++);
    Environment->make_table_function(L, ("FilledRectangle"), L_FilledRectangle, g_FuncNameInc++);
    Environment->make_table_function(L, ("Quad"), L_Quad, g_FuncNameInc++);
    Environment->make_table_function(L, ("FilledQuad"), L_FilledQuad, g_FuncNameInc++);
    Environment->make_table_function(L, ("Text"), L_Text, g_FuncNameInc++);
    Environment->make_table_function(L, ("OutlinedText"), L_OutlinedText, g_FuncNameInc++);

    // Fonts sub-table
    lua_newtable(L);
    lua_pushinteger(L, 0);
    lua_setfield(L, -2, ("Default"));
    lua_pushinteger(L, 1);
    lua_setfield(L, -2, ("SansSerif"));
    lua_pushinteger(L, 2);
    lua_setfield(L, -2, ("Monospace"));
    lua_pushinteger(L, 3);
    lua_setfield(L, -2, ("UI"));
    lua_pushinteger(L, 4);
    lua_setfield(L, -2, ("Code"));
    lua_setfield(L, -2, ("Fonts"));

    lua_setglobal(L, ("DrawingImmediate"));
}
} // namespace DrawingImmediate
