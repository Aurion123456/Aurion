#include "client/env/libs/drawing/drawing.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/drawing/helpers/drawfont.hpp"
#include "core/execution/execution.hpp"
#include "core/globals.hpp"
#include "renderer/graphics.hpp"
#include "utils/utils.hpp"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <imgui.h>

#pragma comment(lib, "d3dcompiler.lib")

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace Drawing
{
UploadImageFn g_UploadImageFn = nullptr;
ReleaseImageFn g_ReleaseImageFn = nullptr;
FetchUriFn g_FetchUriFn = nullptr;

std::recursive_mutex g_mutex;
std::vector<ObjectRef> g_objects;
std::unordered_map<std::uint64_t, ObjectRef> g_lookup;

float g_dpiScale = 1.0f;

ImFont* g_Fonts[4] = {nullptr, nullptr, nullptr, nullptr};

std::mutex g_pendingMutex;
std::vector<PendingImage> g_pending;

std::mutex g_releaseMutex;
std::vector<void*> g_pendingReleases;

std::atomic<std::uint64_t> g_nextId{1};

const char* kMetaName = ("ShitaroDrawing");
} // namespace Drawing

namespace Drawing
{
// Internal helpers and implementation

bool ImGuiReady()
{
    if (!ImGui::GetCurrentContext())
        return false;
    ImGuiIO& io = ImGui::GetIO();
    return io.Fonts != nullptr && io.Fonts->IsBuilt() && io.Fonts->Fonts.Size > 0;
}

ImFont* PickFont(int idx)
{
    if (idx < 0 || idx > 3)
        idx = 0;
    // The cached fonts can be measured from the Lua thread, where no ImGui
    // context exists; only fall back to the global font atlas on the render
    // thread.
    if (g_Fonts[idx] && g_Fonts[idx]->IsLoaded())
        return g_Fonts[idx];
    for (ImFont* candidate : g_Fonts)
        if (candidate && candidate->IsLoaded())
            return candidate;
    if (!ImGuiReady())
        return nullptr;
    return ImGui::GetIO().Fonts->Fonts[0];
}

void RecalcTextBounds(Object* o)
{
    if (!o || o->kind != Kind::Text)
        return;
    if (o->text.empty())
    {
        o->textBoundsX = 0.0f;
        o->textBoundsY = o->textSize;
        return;
    }
    // Measuring walks the baked glyph table; a concurrent atlas rebuild in
    // DrawFont.Register would invalidate it. Never block here (the caller may
    // hold g_mutex): fall back to the estimate when the rebuild is running.
    std::shared_lock<std::shared_mutex> fontLock(g_fontMutex, std::try_to_lock);
    if (!fontLock.owns_lock())
    {
        o->textBoundsX = (float)o->text.size() * o->textSize * 0.55f;
        o->textBoundsY = o->textSize;
        return;
    }
    ImFont* f = o->customFont ? o->customFont : PickFont(o->font);
    if (!f)
    {
        o->textBoundsX = (float)o->text.size() * o->textSize * 0.55f;
        o->textBoundsY = o->textSize;
        return;
    }
    float sz = o->textSize;
    if (!std::isfinite(sz) || sz < 1.0f)
        sz = 1.0f;
    if (sz > 1024.0f)
        sz = 1024.0f;
    sz *= (g_dpiScale > 0.0f ? g_dpiScale : 1.0f);
    ImVec2 v = f->CalcTextSizeA(sz, FLT_MAX, 0.0f, o->text.c_str());
    o->textBoundsX = v.x;
    o->textBoundsY = v.y;
}

int ParseKind(const char* s)
{
    if (!s)
        return (int)Kind::Invalid;
    if (!strcmp(s, ("Line")))
        return (int)Kind::Line;
    if (!strcmp(s, ("Text")))
        return (int)Kind::Text;
    if (!strcmp(s, ("Circle")))
        return (int)Kind::Circle;
    if (!strcmp(s, ("Square")) || !strcmp(s, ("Rectangle")))
        return (int)Kind::Square;
    if (!strcmp(s, ("Font")))
        return (int)Kind::Font;
    if (!strcmp(s, ("Shader")))
        return (int)Kind::Shader;
    if (!strcmp(s, ("Triangle")))
        return (int)Kind::Triangle;
    if (!strcmp(s, ("Quad")))
        return (int)Kind::Quad;
    if (!strcmp(s, ("Image")))
        return (int)Kind::Image;
    return (int)Kind::Invalid;
}

const char* KindName(Kind k)
{
    switch (k)
    {
    case Kind::Line:
        return ("Line");
    case Kind::Text:
        return ("Text");
    case Kind::Circle:
        return ("Circle");
    case Kind::Square:
        return ("Square");
    case Kind::Triangle:
        return ("Triangle");
    case Kind::Quad:
        return ("Quad");
    case Kind::Image:
        return ("Image");
    case Kind::Font:
        return ("Font");
    case Kind::Shader:
        return ("Shader");
    default:
        return ("Invalid");
    }
}

void PushColor3(lua_State* L, float r, float g, float b)
{
    lua_getglobal(L, ("Color3"));
    if (!lua_istable(L, -1) && !lua_isuserdata(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushnumber(L, r);
        lua_setfield(L, -2, ("R"));
        lua_pushnumber(L, g);
        lua_setfield(L, -2, ("G"));
        lua_pushnumber(L, b);
        lua_setfield(L, -2, ("B"));
        return;
    }
    lua_getfield(L, -1, ("new"));
    lua_remove(L, -2);
    lua_pushnumber(L, r);
    lua_pushnumber(L, g);
    lua_pushnumber(L, b);
    if (lua_pcall(L, 3, 1, 0) != 0)
    {
        lua_pop(L, 1);
        lua_pushnil(L);
    }
}

void PushVector2(lua_State* L, float x, float y)
{
    lua_getglobal(L, ("Vector2"));
    if (!lua_istable(L, -1) && !lua_isuserdata(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushnumber(L, x);
        lua_setfield(L, -2, ("X"));
        lua_pushnumber(L, y);
        lua_setfield(L, -2, ("Y"));
        return;
    }
    lua_getfield(L, -1, ("new"));
    lua_remove(L, -2);
    lua_pushnumber(L, x);
    lua_pushnumber(L, y);
    if (lua_pcall(L, 2, 1, 0) != 0)
    {
        lua_pop(L, 1);
        lua_pushnil(L);
    }
}

bool ReadColor3(lua_State* L, int idx, float& r, float& g, float& b)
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

bool ReadVector2(lua_State* L, int idx, float& x, float& y)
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

bool IsDrawingUdata(lua_State* L, int idx)
{
    if (!lua_isuserdata(L, idx))
        return false;
    if (!lua_getmetatable(L, idx))
        return false;
    luaL_getmetatable(L, kMetaName);
    int eq = lua_rawequal(L, -1, -2);
    lua_pop(L, 2);
    return eq != 0;
}

ObjectRef ResolveObject(lua_State* L, int idx)
{
    if (!IsDrawingUdata(L, idx))
        return nullptr;

    UdataPayload* p = static_cast<UdataPayload*>(lua_touserdata(L, idx));
    if (!p)
        return nullptr;

    std::lock_guard<std::recursive_mutex> lk(g_mutex);
    auto it = g_lookup.find(p->id);
    if (it == g_lookup.end())
        return nullptr;
    return it->second;
}

void ReleaseTexture(Object* o)
{
    if (!o || !o->texSrv)
        return;
    {
        std::lock_guard<std::mutex> lk(g_releaseMutex);
        g_pendingReleases.push_back(o->texSrv);
    }
    o->texSrv = nullptr;
    o->texW = 0;
    o->texH = 0;
}

void ReleaseShaderGraphics(Object* o)
{
    if (!o)
        return;
    if (o->shaderVS)
    {
        reinterpret_cast<IUnknown*>(o->shaderVS)->Release();
        o->shaderVS = nullptr;
    }
    if (o->shaderPS)
    {
        reinterpret_cast<IUnknown*>(o->shaderPS)->Release();
        o->shaderPS = nullptr;
    }
    if (o->shaderCB)
    {
        reinterpret_cast<IUnknown*>(o->shaderCB)->Release();
        o->shaderCB = nullptr;
    }
}

void DrainPendingReleases()
{
    std::vector<void*> local;
    {
        std::lock_guard<std::mutex> lk(g_releaseMutex);
        if (g_pendingReleases.empty())
            return;
        local.swap(g_pendingReleases);
    }
    if (g_ReleaseImageFn)
        for (void* srv : local)
            g_ReleaseImageFn(srv);
}

void EraseObject(const ObjectRef& target)
{
    if (!target)
        return;

    std::lock_guard<std::recursive_mutex> lk(g_mutex);

    const std::size_t slot = target->slot;
    if (slot < g_objects.size() && g_objects[slot] == target)
    {
        g_objects[slot] = g_objects.back();
        g_objects[slot]->slot = slot;
        g_objects.pop_back();
    }

    ReleaseTexture(target.get());
    ReleaseShaderGraphics(target.get());
    target->destroyed = true;
    target->visible = false;
    target->text.clear();
    target->text.shrink_to_fit();
    target->imageData.clear();
    target->imageData.shrink_to_fit();
    target->imageUri.clear();
    target->imageUri.shrink_to_fit();
    target->shaderVertex.clear();
    target->shaderVertex.shrink_to_fit();
    target->shaderPixel.clear();
    target->shaderPixel.shrink_to_fit();
    target->vsBytecode.clear();
    target->psBytecode.clear();
    target->shaderCompiled = false;

    g_lookup.erase(target->id);
}

void EnsureMetatable(lua_State* L)
{
    luaL_getmetatable(L, kMetaName);
    if (!lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    lua_pop(L, 1);

    luaL_newmetatable(L, kMetaName);

    lua_pushcfunction(L, Drawing::L_Index, ("__index"));
    lua_setfield(L, -2, ("__index"));

    lua_pushcfunction(L, Drawing::L_NewIndex, ("__newindex"));
    lua_setfield(L, -2, ("__newindex"));

    lua_pushcfunction(L, Drawing::L_ToString, ("__tostring"));
    lua_setfield(L, -2, ("__tostring"));

    lua_pushstring(L, ("Drawing"));
    lua_setfield(L, -2, ("__type"));

    lua_pushstring(L, ("The metatable is locked"));
    lua_setfield(L, -2, ("__metatable"));

    lua_pop(L, 1);
}

int PushProperty(lua_State* L, const ObjectRef& ref, const char* key)
{
    if (!strcmp(key, ("Remove")) || !strcmp(key, ("Destroy")))
    {
        lua_pushcfunction(L, Drawing::L_Destroy, key);
        return 1;
    }

    if (!ref)
    {
        if (!strcmp(key, ("__OBJECT_EXISTS")))
        {
            lua_pushboolean(L, 0);
            return 1;
        }
        lua_pushnil(L);
        return 1;
    }

    std::unique_lock<std::recursive_mutex> lk(g_mutex);
    Object* o = ref.get();

    if (!strcmp(key, ("Visible")))
    {
        lua_pushboolean(L, o->visible);
        return 1;
    }
    if (!strcmp(key, ("Transparency")))
    {
        lua_pushnumber(L, o->transparency);
        return 1;
    }
    if (!strcmp(key, ("ZIndex")))
    {
        lua_pushinteger(L, o->zindex);
        return 1;
    }
    if (!strcmp(key, ("Thickness")))
    {
        lua_pushnumber(L, o->thickness);
        return 1;
    }
    if (!strcmp(key, ("Color")))
    {
        { lk.unlock(); PushColor3(L, o->r, o->g, o->b); lk.lock(); }
        return 1;
    }
    if (!strcmp(key, ("__OBJECT_EXISTS")))
    {
        lua_pushboolean(L, !o->destroyed);
        return 1;
    }
    if (!strcmp(key, ("Class")) || !strcmp(key, ("ClassName")))
    {
        lua_pushstring(L, KindName(o->kind));
        return 1;
    }

    switch (o->kind)
    {
    case Kind::Line:
        if (!strcmp(key, ("From")))
        {
            { lk.unlock(); PushVector2(L, o->fromX, o->fromY); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("To")))
        {
            { lk.unlock(); PushVector2(L, o->toX, o->toY); lk.lock(); }
            return 1;
        }
        break;
    case Kind::Text:
        if (!strcmp(key, ("Text")))
        {
            lua_pushlstring(L, o->text.data(), o->text.size());
            return 1;
        }
        if (!strcmp(key, ("Size")))
        {
            lua_pushnumber(L, o->textSize);
            return 1;
        }
        if (!strcmp(key, ("Center")) || !strcmp(key, ("Centered")))
        {
            lua_pushboolean(L, o->center);
            return 1;
        }
        if (!strcmp(key, ("Outline")) || !strcmp(key, ("Outlined")))
        {
            lua_pushboolean(L, o->outline);
            return 1;
        }
        if (!strcmp(key, ("OutlineOpacity")))
        {
            lua_pushnumber(L, o->outlineOpacity);
            return 1;
        }
        if (!strcmp(key, ("OutlineColor")))
        {
            { lk.unlock(); PushColor3(L, o->outR, o->outG, o->outB); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Position")))
        {
            { lk.unlock(); PushVector2(L, o->posX, o->posY); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Font")))
        {
            if (o->customFont)
            {
                PushDrawFont(L, o->customFont, o->customFontSize);
                return 1;
            }
            lua_pushinteger(L, o->font);
            return 1;
        }
        if (!strcmp(key, ("TextBounds")))
        {
            RecalcTextBounds(o);
            { lk.unlock(); PushVector2(L, o->textBoundsX, o->textBoundsY); lk.lock(); }
            return 1;
        }
        break;
    case Kind::Circle:
        if (!strcmp(key, ("Position")))
        {
            { lk.unlock(); PushVector2(L, o->posX, o->posY); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Radius")))
        {
            lua_pushnumber(L, o->radius);
            return 1;
        }
        if (!strcmp(key, ("NumSides")))
        {
            lua_pushinteger(L, o->numSides);
            return 1;
        }
        if (!strcmp(key, ("Filled")))
        {
            lua_pushboolean(L, o->filled);
            return 1;
        }
        break;
    case Kind::Square:
        if (!strcmp(key, ("Position")))
        {
            { lk.unlock(); PushVector2(L, o->posX, o->posY); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Size")))
        {
            { lk.unlock(); PushVector2(L, o->sizeX, o->sizeY); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Filled")))
        {
            lua_pushboolean(L, o->filled);
            return 1;
        }
        break;
    case Kind::Triangle:
        if (!strcmp(key, ("PointA")))
        {
            { lk.unlock(); PushVector2(L, o->pAx, o->pAy); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("PointB")))
        {
            { lk.unlock(); PushVector2(L, o->pBx, o->pBy); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("PointC")))
        {
            { lk.unlock(); PushVector2(L, o->pCx, o->pCy); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Filled")))
        {
            lua_pushboolean(L, o->filled);
            return 1;
        }
        break;
    case Kind::Quad:
        if (!strcmp(key, ("PointA")))
        {
            { lk.unlock(); PushVector2(L, o->pAx, o->pAy); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("PointB")))
        {
            { lk.unlock(); PushVector2(L, o->pBx, o->pBy); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("PointC")))
        {
            { lk.unlock(); PushVector2(L, o->pCx, o->pCy); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("PointD")))
        {
            { lk.unlock(); PushVector2(L, o->pDx, o->pDy); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Filled")))
        {
            lua_pushboolean(L, o->filled);
            return 1;
        }
        break;
    case Kind::Image:
        if (!strcmp(key, ("Position")))
        {
            { lk.unlock(); PushVector2(L, o->posX, o->posY); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Size")))
        {
            { lk.unlock(); PushVector2(L, o->sizeX, o->sizeY); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Rounding")))
        {
            lua_pushnumber(L, o->rounding);
            return 1;
        }
        if (!strcmp(key, ("Rotation")))
        {
            lua_pushnumber(L, o->rotation);
            return 1;
        }
        if (!strcmp(key, ("Data")))
        {
            lua_pushlstring(L, o->imageData.data(), o->imageData.size());
            return 1;
        }
        if (!strcmp(key, ("Uri")) || !strcmp(key, ("Url")))
        {
            lua_pushlstring(L, o->imageUri.data(), o->imageUri.size());
            return 1;
        }
        if (!strcmp(key, ("Loaded")))
        {
            lua_pushboolean(L, (o->texSrv != nullptr || !o->imageData.empty()) ? 1 : 0);
            return 1;
        }
        break;
    case Kind::Font:
        if (!strcmp(key, ("Data")))
        {
            lua_pushlstring(L, o->imageData.data(), o->imageData.size());
            return 1;
        }
        if (!strcmp(key, ("Name")))
        {
            lua_pushliteral(L, "Font");
            return 1;
        }
        break;
    case Kind::Shader:
        if (!strcmp(key, ("Create")))
        {
            lua_pushcfunction(L, Drawing::L_ShaderCreate, ("Shader.Create"));
            return 1;
        }
        if (!strcmp(key, ("Vertex")))
        {
            lua_pushlstring(L, o->shaderVertex.data(), o->shaderVertex.size());
            return 1;
        }
        if (!strcmp(key, ("Pixel")))
        {
            lua_pushlstring(L, o->shaderPixel.data(), o->shaderPixel.size());
            return 1;
        }
        if (!strcmp(key, ("Position")))
        {
            const float x = o->posX, y = o->posY;
            { lk.unlock(); PushVector2(L, x, y); lk.lock(); }
            return 1;
        }
        if (!strcmp(key, ("Size")))
        {
            const float x = o->sizeX, y = o->sizeY;
            { lk.unlock(); PushVector2(L, x, y); lk.lock(); }
            return 1;
        }
        break;
    default:
        break;
    }

    lua_pushnil(L);
    return 1;
}

void AssignProperty(lua_State* L, const ObjectRef& ref, const char* key, int vidx)
{
    if (!ref || ref->destroyed)
        return;

    vidx = lua_absindex(L, vidx);

    std::unique_lock<std::recursive_mutex> lk(g_mutex);
    Object* o = ref.get();

    if (!strcmp(key, ("Visible")))
    {
        { lk.unlock(); luaL_checktype(L, vidx, LUA_TBOOLEAN); lk.lock(); }
        o->visible = lua_toboolean(L, vidx) != 0;
        return;
    }
    if (!strcmp(key, ("Transparency")))
    {
        float tmpF1;
        { lk.unlock(); tmpF1 = (float)luaL_checknumber(L, vidx); lk.lock(); }
        o->transparency = tmpF1;
        return;
    }
    if (!strcmp(key, ("ZIndex")))
    {
        int tmpI8;
        { lk.unlock(); tmpI8 = (int)luaL_checkinteger(L, vidx); lk.lock(); }
        o->zindex = tmpI8;
        return;
    }
    if (!strcmp(key, ("Thickness")))
    {
        float tmpF2;
        { lk.unlock(); tmpF2 = (float)luaL_checknumber(L, vidx); lk.lock(); }
        o->thickness = tmpF2;
        return;
    }
    if (!strcmp(key, ("Color")))
    {
        float r = o->r, g = o->g, b = o->b;
        bool okc11;
        { lk.unlock(); okc11 = ReadColor3(L, vidx, r, g, b); lk.lock(); }
        if (!okc11)
        { lk.unlock(); luaL_argerror(L, vidx, ("Color3 expected")); }
        o->r = r;
        o->g = g;
        o->b = b;
        return;
    }

    switch (o->kind)
    {
    case Kind::Line:
        if (!strcmp(key, ("From")))
        {
            float tmpX13, tmpY13;
            bool okv13;
            { lk.unlock(); okv13 = ReadVector2(L, vidx, tmpX13, tmpY13); lk.lock(); }
            if (!okv13)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->fromX = tmpX13;
            o->fromY = tmpY13;
            return;
        }
        if (!strcmp(key, ("To")))
        {
            float tmpX14, tmpY14;
            bool okv14;
            { lk.unlock(); okv14 = ReadVector2(L, vidx, tmpX14, tmpY14); lk.lock(); }
            if (!okv14)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->toX = tmpX14;
            o->toY = tmpY14;
            return;
        }
        break;
    case Kind::Text:
        if (!strcmp(key, ("TextBounds")))
            { lk.unlock(); luaL_error(L, ("'TextBounds' is read-only")); }
        if (!strcmp(key, ("Text")))
        {
            size_t n = 0;
            const char* s;
            { lk.unlock(); s = luaL_checklstring(L, vidx, &n); lk.lock(); }
            // Rendering and measurement pass c_str() to ImGui, so an embedded
            // NUL would silently truncate half the string.
            if (n > 16384 || (s && memchr(s, '\0', n) != nullptr))
            {
                lk.unlock();
                luaL_argerror(L, vidx, ("Text must be <= 16384 bytes without NUL"));
            }
            o->text.assign(s ? s : (""), n);
            return;
        }
        if (!strcmp(key, ("Size")))
        {
            float tmpF3;
            { lk.unlock(); tmpF3 = (float)luaL_checknumber(L, vidx); lk.lock(); }
            o->textSize = tmpF3;
            return;
        }
        if (!strcmp(key, ("Center")) || !strcmp(key, ("Centered")))
        {
            { lk.unlock(); luaL_checktype(L, vidx, LUA_TBOOLEAN); lk.lock(); }
            o->center = lua_toboolean(L, vidx) != 0;
            return;
        }
        if (!strcmp(key, ("Outline")) || !strcmp(key, ("Outlined")))
        {
            { lk.unlock(); luaL_checktype(L, vidx, LUA_TBOOLEAN); lk.lock(); }
            o->outline = lua_toboolean(L, vidx) != 0;
            return;
        }
        if (!strcmp(key, ("OutlineOpacity")))
        {
            float tmpF4;
            { lk.unlock(); tmpF4 = (float)luaL_checknumber(L, vidx); lk.lock(); }
            o->outlineOpacity = tmpF4;
            return;
        }
        if (!strcmp(key, ("OutlineColor")))
        {
            float r = o->outR, g = o->outG, b = o->outB;
            bool okc12;
            { lk.unlock(); okc12 = ReadColor3(L, vidx, r, g, b); lk.lock(); }
            if (!okc12)
            { lk.unlock(); luaL_argerror(L, vidx, ("Color3 expected")); }
            o->outR = r;
            o->outG = g;
            o->outB = b;
            return;
        }
        if (!strcmp(key, ("Position")))
        {
            float tmpX15, tmpY15;
            bool okv15;
            { lk.unlock(); okv15 = ReadVector2(L, vidx, tmpX15, tmpY15); lk.lock(); }
            if (!okv15)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->posX = tmpX15;
            o->posY = tmpY15;
            return;
        }
        if (!strcmp(key, ("Font")))
        {
            DrawFontUdata* df = ToDrawFont(L, vidx);
            if (df)
            {
                if (!df->alive || !df->font)
                    { lk.unlock(); luaL_argerror(L, vidx, ("invalid DrawFont")); }
                o->customFont = df->font;
                o->customFontSize = df->pixelSize;
                return;
            }
            if (IsDrawingUdata(L, vidx))
            {
                ObjectRef fontRef = ResolveObject(L, vidx);
                if (fontRef && fontRef->kind == Kind::Font)
                {
                    const std::string bytes = fontRef->imageData;
                    if (bytes.empty())
                    { lk.unlock(); luaL_argerror(L, vidx, ("Font has no Data")); }
                    lk.unlock();
                    ImFont* registered = RegisterFontBytes(bytes.data(), bytes.size(), 32.0f);
                    lk.lock();
                    if (!registered)
                    { lk.unlock(); luaL_argerror(L, vidx, ("invalid font data")); }
                    Object* live = ref.get();
                    live->customFont = registered;
                    live->customFontSize = 32.0f;
                    return;
                }
            }
            int tmpI9;
            { lk.unlock(); tmpI9 = (int)luaL_checkinteger(L, vidx); lk.lock(); }
            o->customFont = nullptr;
            o->customFontSize = 0.0f;
            o->font = tmpI9;
            return;
        }
        break;
    case Kind::Circle:
        if (!strcmp(key, ("Position")))
        {
            float tmpX16, tmpY16;
            bool okv16;
            { lk.unlock(); okv16 = ReadVector2(L, vidx, tmpX16, tmpY16); lk.lock(); }
            if (!okv16)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->posX = tmpX16;
            o->posY = tmpY16;
            return;
        }
        if (!strcmp(key, ("Radius")))
        {
            float tmpF5;
            { lk.unlock(); tmpF5 = (float)luaL_checknumber(L, vidx); lk.lock(); }
            o->radius = tmpF5;
            return;
        }
        if (!strcmp(key, ("NumSides")))
        {
            int tmpI10;
            { lk.unlock(); tmpI10 = (int)luaL_checkinteger(L, vidx); lk.lock(); }
            o->numSides = tmpI10;
            return;
        }
        if (!strcmp(key, ("Filled")))
        {
            { lk.unlock(); luaL_checktype(L, vidx, LUA_TBOOLEAN); lk.lock(); }
            o->filled = lua_toboolean(L, vidx) != 0;
            return;
        }
        break;
    case Kind::Square:
        if (!strcmp(key, ("Position")))
        {
            float tmpX17, tmpY17;
            bool okv17;
            { lk.unlock(); okv17 = ReadVector2(L, vidx, tmpX17, tmpY17); lk.lock(); }
            if (!okv17)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->posX = tmpX17;
            o->posY = tmpY17;
            return;
        }
        if (!strcmp(key, ("Size")))
        {
            float tmpX18, tmpY18;
            bool okv18;
            { lk.unlock(); okv18 = ReadVector2(L, vidx, tmpX18, tmpY18); lk.lock(); }
            if (!okv18)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->sizeX = tmpX18;
            o->sizeY = tmpY18;
            return;
        }
        if (!strcmp(key, ("Filled")))
        {
            { lk.unlock(); luaL_checktype(L, vidx, LUA_TBOOLEAN); lk.lock(); }
            o->filled = lua_toboolean(L, vidx) != 0;
            return;
        }
        break;
    case Kind::Triangle:
        if (!strcmp(key, ("PointA")))
        {
            float tmpX19, tmpY19;
            bool okv19;
            { lk.unlock(); okv19 = ReadVector2(L, vidx, tmpX19, tmpY19); lk.lock(); }
            if (!okv19)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->pAx = tmpX19;
            o->pAy = tmpY19;
            return;
        }
        if (!strcmp(key, ("PointB")))
        {
            float tmpX20, tmpY20;
            bool okv20;
            { lk.unlock(); okv20 = ReadVector2(L, vidx, tmpX20, tmpY20); lk.lock(); }
            if (!okv20)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->pBx = tmpX20;
            o->pBy = tmpY20;
            return;
        }
        if (!strcmp(key, ("PointC")))
        {
            float tmpX21, tmpY21;
            bool okv21;
            { lk.unlock(); okv21 = ReadVector2(L, vidx, tmpX21, tmpY21); lk.lock(); }
            if (!okv21)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->pCx = tmpX21;
            o->pCy = tmpY21;
            return;
        }
        if (!strcmp(key, ("Filled")))
        {
            { lk.unlock(); luaL_checktype(L, vidx, LUA_TBOOLEAN); lk.lock(); }
            o->filled = lua_toboolean(L, vidx) != 0;
            return;
        }
        break;
    case Kind::Quad:
        if (!strcmp(key, ("PointA")))
        {
            float tmpX22, tmpY22;
            bool okv22;
            { lk.unlock(); okv22 = ReadVector2(L, vidx, tmpX22, tmpY22); lk.lock(); }
            if (!okv22)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->pAx = tmpX22;
            o->pAy = tmpY22;
            return;
        }
        if (!strcmp(key, ("PointB")))
        {
            float tmpX23, tmpY23;
            bool okv23;
            { lk.unlock(); okv23 = ReadVector2(L, vidx, tmpX23, tmpY23); lk.lock(); }
            if (!okv23)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->pBx = tmpX23;
            o->pBy = tmpY23;
            return;
        }
        if (!strcmp(key, ("PointC")))
        {
            float tmpX24, tmpY24;
            bool okv24;
            { lk.unlock(); okv24 = ReadVector2(L, vidx, tmpX24, tmpY24); lk.lock(); }
            if (!okv24)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->pCx = tmpX24;
            o->pCy = tmpY24;
            return;
        }
        if (!strcmp(key, ("PointD")))
        {
            float tmpX25, tmpY25;
            bool okv25;
            { lk.unlock(); okv25 = ReadVector2(L, vidx, tmpX25, tmpY25); lk.lock(); }
            if (!okv25)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->pDx = tmpX25;
            o->pDy = tmpY25;
            return;
        }
        if (!strcmp(key, ("Filled")))
        {
            { lk.unlock(); luaL_checktype(L, vidx, LUA_TBOOLEAN); lk.lock(); }
            o->filled = lua_toboolean(L, vidx) != 0;
            return;
        }
        break;
    case Kind::Font:
        if (!strcmp(key, ("Data")))
        {
            size_t n = 0;
            const char* s = nullptr;
            { lk.unlock(); s = luaL_checklstring(L, vidx, &n); lk.lock(); }
            if (n > 64u * 1024u * 1024u)
            { lk.unlock(); luaL_argerror(L, vidx, ("Data exceeds 64 MB")); }
            o->imageData.assign(s ? s : "", n);
            return;
        }
        break;
    case Kind::Shader:
        if (!strcmp(key, ("Vertex")) || !strcmp(key, ("Pixel")))
        {
            size_t n = 0;
            const char* s = nullptr;
            { lk.unlock(); s = luaL_checklstring(L, vidx, &n); lk.lock(); }
            if (n > 1024u * 1024u)
            { lk.unlock(); luaL_argerror(L, vidx, ("shader source exceeds 1 MB")); }
            if (!strcmp(key, ("Vertex")))
                o->shaderVertex.assign(s ? s : "", n);
            else
                o->shaderPixel.assign(s ? s : "", n);
            ReleaseShaderGraphics(o);
            o->shaderCompiled = false;
            o->vsBytecode.clear();
            o->psBytecode.clear();
            return;
        }
        if (!strcmp(key, ("Position")))
        {
            float tmpX, tmpY;
            bool ok;
            { lk.unlock(); ok = ReadVector2(L, vidx, tmpX, tmpY); lk.lock(); }
            if (!ok)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->posX = tmpX;
            o->posY = tmpY;
            return;
        }
        if (!strcmp(key, ("Size")))
        {
            float tmpX, tmpY;
            bool ok;
            { lk.unlock(); ok = ReadVector2(L, vidx, tmpX, tmpY); lk.lock(); }
            if (!ok)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->sizeX = tmpX;
            o->sizeY = tmpY;
            return;
        }
        break;
    case Kind::Image:
        if (!strcmp(key, ("Position")))
        {
            float tmpX26, tmpY26;
            bool okv26;
            { lk.unlock(); okv26 = ReadVector2(L, vidx, tmpX26, tmpY26); lk.lock(); }
            if (!okv26)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->posX = tmpX26;
            o->posY = tmpY26;
            return;
        }
        if (!strcmp(key, ("Size")))
        {
            float tmpX27, tmpY27;
            bool okv27;
            { lk.unlock(); okv27 = ReadVector2(L, vidx, tmpX27, tmpY27); lk.lock(); }
            if (!okv27)
            { lk.unlock(); luaL_argerror(L, vidx, ("Vector2 expected")); }
            o->sizeX = tmpX27;
            o->sizeY = tmpY27;
            return;
        }
        if (!strcmp(key, ("Rounding")))
        {
            float tmpF6;
            { lk.unlock(); tmpF6 = (float)luaL_checknumber(L, vidx); lk.lock(); }
            o->rounding = tmpF6;
            return;
        }
        if (!strcmp(key, ("Rotation")))
        {
            float tmpF7;
            { lk.unlock(); tmpF7 = (float)luaL_checknumber(L, vidx); lk.lock(); }
            o->rotation = tmpF7;
            return;
        }
        if (!strcmp(key, ("Data")))
        {
            size_t n = 0;
            const char* s;
            { lk.unlock(); s = luaL_checklstring(L, vidx, &n); lk.lock(); }
            if (n > 64u * 1024u * 1024u)
            {
                lk.unlock();
                luaL_argerror(L, vidx, ("Data exceeds 64 MB"));
            }
            o->imageData.assign(s ? s : (""), n);
            o->texDirty = true;
            if (o->imageData.empty())
                ReleaseTexture(o);
            return;
        }
        if (!strcmp(key, ("Uri")) || !strcmp(key, ("Url")))
        {
            size_t n = 0;
            const char* s;
            { lk.unlock(); s = luaL_checklstring(L, vidx, &n); lk.lock(); }
            if (n > 4096)
            {
                lk.unlock();
                luaL_argerror(L, vidx, ("Uri exceeds 4096 bytes"));
            }
            o->imageUri.assign(s ? s : (""), n);
            if (g_FetchUriFn && !o->imageUri.empty())
                g_FetchUriFn(o, o->imageUri.c_str());
            return;
        }
        break;
    default:
        break;
    }
    { lk.unlock(); luaL_error(L, ("'%s' is not a valid member of Drawing"), key ? key : ("")); }
}

bool Finite2(float x, float y)
{
    return std::isfinite(x) && std::isfinite(y);
}

bool Culled(float minX, float minY, float maxX, float maxY, const ImVec2& display)
{
    const float pad = 128.0f;
    if (maxX < -pad || maxY < -pad)
        return true;
    if (minX > display.x + pad || minY > display.y + pad)
        return true;
    return false;
}

ImU32 PackColor(float r, float g, float b, float a)
{
    auto channel = [](float v) -> int
    {
        // NaN compares false in both checks, so it lands on 0 instead of the
        // undefined float -> int conversion.
        if (!(v > 0.0f))
            return 0;
        if (v >= 1.0f)
            return 255;
        return (int)(v * 255.0f + 0.5f);
    };
    return IM_COL32(channel(r), channel(g), channel(b), channel(a));
}
} // namespace Drawing

namespace Drawing
{
void ClearAll()
{
    {
        std::lock_guard<std::mutex> lk(g_pendingMutex);
        g_pending.clear();
    }

    std::lock_guard<std::recursive_mutex> lk(g_mutex);
    for (auto& u : g_objects)
    {
        if (!u)
            continue;
        ReleaseTexture(u.get());
        ReleaseShaderGraphics(u.get());
        u->destroyed = true;
        u->visible = false;
        u->text.clear();
        u->imageData.clear();
        u->imageUri.clear();
        u->shaderVertex.clear();
        u->shaderPixel.clear();
        u->vsBytecode.clear();
        u->psBytecode.clear();
        u->shaderCompiled = false;
    }
    g_objects.clear();
    g_lookup.clear();
}

void DrainPendingImages()
{
    std::vector<PendingImage> local;
    {
        std::lock_guard<std::mutex> lk(g_pendingMutex);
        if (g_pending.empty())
            return;
        local = std::move(g_pending);
        g_pending.clear();
    }

    std::lock_guard<std::recursive_mutex> lk(g_mutex);
    for (auto& p : local)
    {
        auto it = g_lookup.find(p.id);
        if (it == g_lookup.end() || !it->second)
            continue;
        Object* o = it->second.get();
        if (o->destroyed || o->kind != Kind::Image)
            continue;
        o->imageData = std::move(p.data);
        o->texDirty = true;
    }
}

void PushPendingImage(std::uint64_t id, std::string bytes)
{
    if (bytes.empty() || bytes.size() > 64u * 1024u * 1024u)
        return;
    // Pending images are drained once per frame; cap the queue so a stalled
    // fetcher cannot grow memory without bound.
    constexpr std::size_t kMaxPendingImages = 64;
    constexpr std::size_t kMaxPendingBytes = 256u * 1024u * 1024u;
    std::lock_guard<std::mutex> lk(g_pendingMutex);
    if (g_pending.size() >= kMaxPendingImages)
        return;
    std::size_t total = bytes.size();
    for (const auto& p : g_pending)
    {
        total += p.data.size();
        if (total > kMaxPendingBytes)
            return;
    }
    g_pending.push_back({id, std::move(bytes)});
}

int L_New(lua_State* L)
{
    const char* clsName = luaL_checkstring(L, 1);
    int kv = ParseKind(clsName);
    if (kv == (int)Kind::Invalid)
        luaL_error(L, ("invalid drawing class '%s'"), clsName ? clsName : (""));

    ObjectRef obj = std::make_shared<Object>();
    obj->id = g_nextId.fetch_add(1, std::memory_order_relaxed);
    obj->kind = (Kind)kv;

    {
        std::unique_lock<std::recursive_mutex> lk(g_mutex);
        constexpr size_t kMaxDrawings = 16384;
        if (g_objects.size() >= kMaxDrawings)
        {
            lk.unlock();
            luaL_error(L, ("drawing limit reached; remove drawings or call cleardrawcache"));
        }
        obj->slot = g_objects.size();
        g_objects.push_back(obj);
        g_lookup.emplace(obj->id, obj);
    }

    EnsureMetatable(L);

    UdataPayload* pd = static_cast<UdataPayload*>(lua_newuserdata(L, sizeof(UdataPayload)));
    pd->id = obj->id;

    luaL_getmetatable(L, kMetaName);
    lua_setmetatable(L, -2);

    return 1;
}

int L_Destroy(lua_State* L)
{
    ObjectRef o = ResolveObject(L, 1);
    if (o)
        EraseObject(o);
    return 0;
}

int L_ToString(lua_State* L)
{
    ObjectRef o = ResolveObject(L, 1);
    if (!o)
    {
        lua_pushstring(L, ("Drawing<destroyed>"));
        return 1;
    }
    lua_pushfstring(L, ("Drawing<%s>"), KindName(o->kind));
    return 1;
}

int L_Index(lua_State* L)
{
    const char* key = luaL_checkstring(L, 2);
    return PushProperty(L, ResolveObject(L, 1), key);
}

int L_NewIndex(lua_State* L)
{
    const char* key = luaL_checkstring(L, 2);
    AssignProperty(L, ResolveObject(L, 1), key, 3);
    return 0;
}

int L_ClearCache(lua_State* L)
{
    (void)L;
    ClearAll();
    return 0;
}

int L_IsRenderObj(lua_State* L)
{
    // A Drawing userdata outlives ClearAll/Destroy; only a live lookup entry
    // counts as a render object, otherwise cleared handles stay "valid".
    lua_pushboolean(L, ResolveObject(L, 1) ? 1 : 0);
    return 1;
}

int L_GetRenderProperty(lua_State* L)
{
    if (!IsDrawingUdata(L, 1))
        luaL_argerror(L, 1, ("Drawing object expected"));
    const char* key = luaL_checkstring(L, 2);
    return PushProperty(L, ResolveObject(L, 1), key);
}

int L_SetRenderProperty(lua_State* L)
{
    if (!IsDrawingUdata(L, 1))
        luaL_argerror(L, 1, ("Drawing object expected"));
    const char* key = luaL_checkstring(L, 2);
    AssignProperty(L, ResolveObject(L, 1), key, 3);
    return 0;
}

void RenderAll(ImDrawList* dl)
{
    DrainPendingReleases();
    if (!dl || !ImGuiReady())
        return;

    DrainPendingImages();

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (display.x <= 0.0f || display.y <= 0.0f)
        return;

    const float s = g_dpiScale > 0.0f ? g_dpiScale : 1.0f;

    static std::vector<Object*> ordered;
    ordered.clear();

    std::lock_guard<std::recursive_mutex> lk(g_mutex);

    if (g_objects.empty())
        return;

    ordered.reserve(g_objects.size());
    for (auto& u : g_objects)
        if (u && u->visible && !u->destroyed)
            ordered.push_back(u.get());

    if (ordered.empty())
        return;

    std::sort(ordered.begin(), ordered.end(),
              [](const Object* a, const Object* b)
              {
                  if (a->zindex != b->zindex)
                      return a->zindex < b->zindex;
                  return a->id < b->id;
              });

    for (Object* o : ordered)
    {
        // Transparency is true transparency: 0 is fully opaque, 1 is fully
        // transparent. Convert it to the alpha used by the renderer.
        float transparency = o->transparency;
        if (!std::isfinite(transparency))
            continue;
        if (transparency < 0.0f)
            transparency = 0.0f;
        if (transparency > 1.0f)
            transparency = 1.0f;
        const float alpha = 1.0f - transparency;
        if (alpha <= 0.0f)
            continue;

        const ImU32 col = PackColor(o->r, o->g, o->b, alpha);
        float thickness = (o->thickness < 1.0f || !std::isfinite(o->thickness)) ? 1.0f : o->thickness;
        if (thickness > 1024.0f)
            thickness = 1024.0f;

        switch (o->kind)
        {
        case Kind::Line:
        {
            if (!Finite2(o->fromX, o->fromY) || !Finite2(o->toX, o->toY))
                break;
            const float fx = o->fromX * s, fy = o->fromY * s;
            const float tx = o->toX * s, ty = o->toY * s;
            if (Culled((std::min)(fx, tx), (std::min)(fy, ty), (std::max)(fx, tx), (std::max)(fy, ty), display))
                break;
            dl->AddLine(ImVec2(fx, fy), ImVec2(tx, ty), col, thickness * s);
            break;
        }
        case Kind::Text:
        {
            if (o->text.empty())
                break;
            if (!Finite2(o->posX, o->posY))
                break;

            ImFont* font = o->customFont ? o->customFont : PickFont(o->font);
            if (!font)
                break;

            float renderSize = o->textSize * s;
            if (!std::isfinite(renderSize) || renderSize < 1.0f)
                renderSize = 1.0f;
            if (renderSize > 1024.0f)
                renderSize = 1024.0f;

            const ImVec2 measured = font->CalcTextSizeA(renderSize, FLT_MAX, 0.0f, o->text.c_str());
            o->textBoundsX = measured.x;
            o->textBoundsY = measured.y;

            const float bx = o->posX * s, by = o->posY * s;
            float px = o->center ? (bx - measured.x * 0.5f) : bx;
            float py = by;
            if (Culled(px, py, px + measured.x, py + measured.y, display))
                break;

            px = floorf(px + 0.5f);
            py = floorf(py + 0.5f);

            if (o->outline)
            {
                const ImU32 oc = PackColor(o->outR, o->outG, o->outB, alpha);
                const float ox = 1.0f * s;
                dl->AddText(font, renderSize, ImVec2(px - ox, py), oc, o->text.c_str());
                dl->AddText(font, renderSize, ImVec2(px + ox, py), oc, o->text.c_str());
                dl->AddText(font, renderSize, ImVec2(px, py - ox), oc, o->text.c_str());
                dl->AddText(font, renderSize, ImVec2(px, py + ox), oc, o->text.c_str());
            }
            dl->AddText(font, renderSize, ImVec2(px, py), col, o->text.c_str());
            break;
        }
        case Kind::Circle:
        {
            if (!Finite2(o->posX, o->posY) || !std::isfinite(o->radius))
                break;
            if (o->radius <= 0.0f)
                break;
            const float cx = o->posX * s, cy = o->posY * s;
            const float rad = o->radius * s;
            if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(rad) || rad <= 0.0f)
                break;
            if (Culled(cx - rad, cy - rad, cx + rad, cy + rad, display))
                break;

            int n = o->numSides;
            if (n < 3)
                n = 3;
            if (n > 512)
                n = 512;

            if (o->filled)
                dl->AddCircleFilled(ImVec2(cx, cy), rad, col, n);
            else
                dl->AddCircle(ImVec2(cx, cy), rad, col, n, thickness * s);
            break;
        }
        case Kind::Square:
        {
            if (!Finite2(o->posX, o->posY) || !Finite2(o->sizeX, o->sizeY))
                break;
            const ImVec2 a(o->posX * s, o->posY * s);
            const ImVec2 b((o->posX + o->sizeX) * s, (o->posY + o->sizeY) * s);
            if (Culled((std::min)(a.x, b.x), (std::min)(a.y, b.y), (std::max)(a.x, b.x), (std::max)(a.y, b.y), display))
                break;

            if (o->filled)
                dl->AddRectFilled(a, b, col);
            else
                dl->AddRect(a, b, col, 0.0f, 0, thickness * s);
            break;
        }
        case Kind::Triangle:
        {
            if (!Finite2(o->pAx, o->pAy) || !Finite2(o->pBx, o->pBy) || !Finite2(o->pCx, o->pCy))
                break;
            const float minX = (std::min)(o->pAx, (std::min)(o->pBx, o->pCx)) * s;
            const float minY = (std::min)(o->pAy, (std::min)(o->pBy, o->pCy)) * s;
            const float maxX = (std::max)(o->pAx, (std::max)(o->pBx, o->pCx)) * s;
            const float maxY = (std::max)(o->pAy, (std::max)(o->pBy, o->pCy)) * s;
            if (Culled(minX, minY, maxX, maxY, display))
                break;

            const ImVec2 A(o->pAx * s, o->pAy * s), B(o->pBx * s, o->pBy * s), C(o->pCx * s, o->pCy * s);
            if (o->filled)
                dl->AddTriangleFilled(A, B, C, col);
            else
                dl->AddTriangle(A, B, C, col, thickness * s);
            break;
        }
        case Kind::Quad:
        {
            if (!Finite2(o->pAx, o->pAy) || !Finite2(o->pBx, o->pBy) || !Finite2(o->pCx, o->pCy) ||
                !Finite2(o->pDx, o->pDy))
                break;
            const float minX = (std::min)((std::min)(o->pAx, o->pBx), (std::min)(o->pCx, o->pDx)) * s;
            const float minY = (std::min)((std::min)(o->pAy, o->pBy), (std::min)(o->pCy, o->pDy)) * s;
            const float maxX = (std::max)((std::max)(o->pAx, o->pBx), (std::max)(o->pCx, o->pDx)) * s;
            const float maxY = (std::max)((std::max)(o->pAy, o->pBy), (std::max)(o->pCy, o->pDy)) * s;
            if (Culled(minX, minY, maxX, maxY, display))
                break;

            const ImVec2 A(o->pAx * s, o->pAy * s), B(o->pBx * s, o->pBy * s), C(o->pCx * s, o->pCy * s),
                D(o->pDx * s, o->pDy * s);
            if (o->filled)
                dl->AddQuadFilled(A, B, C, D, col);
            else
                dl->AddQuad(A, B, C, D, col, thickness * s);
            break;
        }
        case Kind::Image:
        {
            if (!Finite2(o->posX, o->posY) || !Finite2(o->sizeX, o->sizeY))
                break;
            if (o->sizeX <= 0.0f || o->sizeY <= 0.0f)
                break;

            const ImVec2 a(o->posX * s, o->posY * s);
            const ImVec2 b((o->posX + o->sizeX) * s, (o->posY + o->sizeY) * s);
            if (Culled(a.x, a.y, b.x, b.y, display))
                break;

            if (o->texDirty)
            {
                if (o->imageData.empty())
                {
                    ReleaseTexture(o);
                }
                else if (g_UploadImageFn)
                {
                    ReleaseTexture(o);
                    int w = 0, h = 0;
                    o->texSrv = g_UploadImageFn(o->imageData.data(), o->imageData.size(), &w, &h);
                    o->texW = w;
                    o->texH = h;
                }
                o->texDirty = false;
            }

            ImU32 tint = PackColor(1.0f, 1.0f, 1.0f, alpha);
            if (o->r != 1.0f || o->g != 1.0f || o->b != 1.0f)
                tint = PackColor(o->r, o->g, o->b, alpha);

            if (o->texSrv)
            {
                ImTextureID tid = (ImTextureID)o->texSrv;
                if (o->rotation != 0.0f && std::isfinite(o->rotation))
                {
                    const float cx = (a.x + b.x) * 0.5f;
                    const float cy = (a.y + b.y) * 0.5f;
                    const float rad = o->rotation * 3.14159265358979323846f / 180.0f;
                    const float cs = cosf(rad);
                    const float sn = sinf(rad);
                    auto rot = [&](float x, float y) -> ImVec2
                    {
                        const float dx = x - cx;
                        const float dy = y - cy;
                        return ImVec2(cx + dx * cs - dy * sn, cy + dx * sn + dy * cs);
                    };
                    dl->AddImageQuad(tid, rot(a.x, a.y), rot(b.x, a.y), rot(b.x, b.y), rot(a.x, b.y), ImVec2(0, 0),
                                     ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1), tint);
                }
                else if (o->rounding > 0.0f)
                {
                    dl->AddImageRounded(tid, a, b, ImVec2(0, 0), ImVec2(1, 1), tint, o->rounding * s);
                }
                else
                {
                    dl->AddImage(tid, a, b, ImVec2(0, 0), ImVec2(1, 1), tint);
                }
            }
            else if (!o->imageData.empty() || !o->imageUri.empty())
            {
                const ImU32 loading = PackColor(0.7f, 0.7f, 0.7f, alpha * 0.25f);
                if (o->rounding > 0.0f)
                    dl->AddRectFilled(a, b, loading, o->rounding * s);
                else
                    dl->AddRectFilled(a, b, loading);
            }
            break;
        }
        default:
            break;
        }
    }
}

namespace
{
bool CompileShaderStage(const std::string& src, const char* target, const char* label, std::vector<uint8_t>& out,
                        std::string& errorOut)
{
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    const HRESULT hr =
        D3DCompile(src.data(), src.size(), label, nullptr, nullptr, "main", target, 0, 0, &blob, &errors);
    if (FAILED(hr) || !blob)
    {
        if (errors && errors->GetBufferPointer() && errors->GetBufferSize() > 0)
        {
            errorOut.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            while (!errorOut.empty() && (errorOut.back() == '\0' || errorOut.back() == '\n' || errorOut.back() == '\r'))
                errorOut.pop_back();
        }
        else
        {
            errorOut = "D3DCompile failed";
        }
        if (errors)
            errors->Release();
        if (blob)
            blob->Release();
        return false;
    }
    if (errors)
        errors->Release();
    const uint8_t* bytes = static_cast<const uint8_t*>(blob->GetBufferPointer());
    out.assign(bytes, bytes + blob->GetBufferSize());
    blob->Release();
    return true;
}
} // namespace

int L_ShaderCreate(lua_State* L)
{
    ObjectRef ref = ResolveObject(L, 1);
    if (!ref || ref->kind != Kind::Shader)
    {
        luaL_error(L, ("Create: invalid shader"));
        return 0;
    }
    std::string vsSource, psSource;
    std::uint64_t id = ref->id;
    {
        std::lock_guard<std::recursive_mutex> lk(g_mutex);
        vsSource = ref->shaderVertex;
        psSource = ref->shaderPixel;
    }
    if (vsSource.empty() || psSource.empty())
    {
        luaL_error(L, ("Shader:Create: Vertex and Pixel must be set"));
        return 0;
    }

    std::vector<uint8_t> vsBytes, psBytes;
    std::string err;
    if (!CompileShaderStage(vsSource, "vs_5_0", "Vertex", vsBytes, err))
    {
        luaL_error(L, ("Shader:Create failed (Vertex): %s"), err.c_str());
        return 0;
    }
    if (!CompileShaderStage(psSource, "ps_5_0", "Pixel", psBytes, err))
    {
        luaL_error(L, ("Shader:Create failed (Pixel): %s"), err.c_str());
        return 0;
    }

    bool missing = false;
    {
        std::lock_guard<std::recursive_mutex> lk(g_mutex);
        auto it = g_lookup.find(id);
        if (it == g_lookup.end() || !it->second || it->second->destroyed)
        {
            missing = true;
        }
        else
        {
            Object* o = it->second.get();
            ReleaseShaderGraphics(o);
            o->vsBytecode = std::move(vsBytes);
            o->psBytecode = std::move(psBytes);
            o->shaderCompiled = true;
        }
    }
    if (missing)
        luaL_error(L, ("Shader:Create: shader no longer exists"));
    return 0;
}

void RenderShaders()
{
    auto* g = module::core::graphics::graphics.get();
    if (!g || !g->d3d11_device || !g->d3d11_devicecontext)
        return;
    if (!ImGui::GetCurrentContext())
        return;
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 display = io.DisplaySize;
    if (display.x <= 0.0f || display.y <= 0.0f)
        return;

    ID3D11Device* device = g->d3d11_device;
    ID3D11DeviceContext* ctx = g->d3d11_devicecontext;
    const ImVec2 mouse = io.MousePos;
    static const auto startTime = std::chrono::steady_clock::now();
    const float time = std::chrono::duration<float>(std::chrono::steady_clock::now() - startTime).count();

    struct ShaderParams
    {
        float time;
        float pad0;
        float resolution[2];
        float mouse[2];
        float pad1[2];
    };
    static_assert(sizeof(ShaderParams) == 32, "cbuffer Params layout");

    std::lock_guard<std::recursive_mutex> lk(g_mutex);
    for (auto& u : g_objects)
    {
        if (!u || u->kind != Kind::Shader || !u->visible || u->destroyed || !u->shaderCompiled)
            continue;
        Object* o = u.get();
        if (o->vsBytecode.empty() || o->psBytecode.empty())
            continue;
        if (!std::isfinite(o->posX) || !std::isfinite(o->posY) || !std::isfinite(o->sizeX) ||
            !std::isfinite(o->sizeY))
            continue;

        if (!o->shaderVS)
        {
            ID3D11VertexShader* vs = nullptr;
            if (SUCCEEDED(device->CreateVertexShader(o->vsBytecode.data(), o->vsBytecode.size(), nullptr, &vs)))
                o->shaderVS = vs;
        }
        if (!o->shaderPS)
        {
            ID3D11PixelShader* ps = nullptr;
            if (SUCCEEDED(device->CreatePixelShader(o->psBytecode.data(), o->psBytecode.size(), nullptr, &ps)))
                o->shaderPS = ps;
        }
        if (!o->shaderCB)
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = sizeof(ShaderParams);
            bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            ID3D11Buffer* cb = nullptr;
            if (SUCCEEDED(device->CreateBuffer(&bd, nullptr, &cb)))
                o->shaderCB = cb;
        }
        if (!o->shaderVS || !o->shaderPS || !o->shaderCB)
            continue;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(static_cast<ID3D11Buffer*>(o->shaderCB), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            ShaderParams params{};
            params.time = time;
            params.resolution[0] = display.x;
            params.resolution[1] = display.y;
            params.mouse[0] = mouse.x;
            params.mouse[1] = mouse.y;
            memcpy(mapped.pData, &params, sizeof(params));
            ctx->Unmap(static_cast<ID3D11Buffer*>(o->shaderCB), 0);
        }

        float w = o->sizeX > 0.0f ? o->sizeX : display.x;
        float h = o->sizeY > 0.0f ? o->sizeY : display.y;
        if (w <= 0.0f || h <= 0.0f)
            continue;
        if (w > 16384.0f)
            w = 16384.0f;
        if (h > 16384.0f)
            h = 16384.0f;

        D3D11_VIEWPORT vp{};
        vp.TopLeftX = o->posX;
        vp.TopLeftY = o->posY;
        vp.Width = w;
        vp.Height = h;
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;

        ID3D11Buffer* cb = static_cast<ID3D11Buffer*>(o->shaderCB);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(static_cast<ID3D11VertexShader*>(o->shaderVS), nullptr, 0);
        ctx->PSSetShader(static_cast<ID3D11PixelShader*>(o->shaderPS), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &cb);
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(nullptr);
        D3D11_RECT scissor{0, 0, (LONG)display.x, (LONG)display.y};
        ctx->RSSetScissorRects(1, &scissor);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->Draw(3, 0);
    }
}

void ResetLibraryState()
{
    ClearAll();
}

void register_lib(lua_State* L)
{
    funcnameinc = 0;

    ClearAll();
    EnsureMetatable(L);

    lua_newtable(L);
    lua_pushcfunction(L, L_New, ("new"));
    lua_setfield(L, -2, ("new"));

    lua_newtable(L);
    lua_pushinteger(L, 0);
    lua_setfield(L, -2, ("UI"));
    lua_pushinteger(L, 1);
    lua_setfield(L, -2, ("System"));
    lua_pushinteger(L, 2);
    lua_setfield(L, -2, ("Plex"));
    lua_pushinteger(L, 3);
    lua_setfield(L, -2, ("Monospace"));
    // `Drawing.Fonts` is the standard font enum table; `Drawing.Font` is kept
    // as an alias for implementations that expose the singular name.
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, ("Fonts"));
    lua_setfield(L, -2, ("Font"));

    lua_setglobal(L, ("Drawing"));

    RegisterDrawFontGlobal(L);

    Environment->make_global(L, ("cleardrawcache"), L_ClearCache, funcnameinc++);
    Environment->make_global(L, ("clear_draw_cache"), L_ClearCache, funcnameinc++);
    Environment->make_global(L, ("isrenderobj"), L_IsRenderObj, funcnameinc++);
    Environment->make_global(L, ("isrenderobject"), L_IsRenderObj, funcnameinc++);
    Environment->make_global(L, ("is_render_obj"), L_IsRenderObj, funcnameinc++);
    Environment->make_global(L, ("getrenderproperty"), L_GetRenderProperty, funcnameinc++);
    Environment->make_global(L, ("get_render_property"), L_GetRenderProperty, funcnameinc++);
    Environment->make_global(L, ("setrenderproperty"), L_SetRenderProperty, funcnameinc++);
    Environment->make_global(L, ("set_render_property"), L_SetRenderProperty, funcnameinc++);
}
} // namespace Drawing