// Aurion V1 UI — native C++/Direct2D rebuild.
// Shared colour tokens and layout metrics, mirrored from the original app's theme variables.
#pragma once

#include <d2d1.h>
#include <dwrite.h>
#include <string>
#include <string_view>

using Color = D2D1_COLOR_F;
using RectF = D2D1_RECT_F;

inline Color Hex(unsigned rgb, float a = 1.0f) {
    return Color{ float((rgb >> 16) & 0xFF) / 255.0f, float((rgb >> 8) & 0xFF) / 255.0f, float(rgb & 0xFF) / 255.0f, a };
}
inline Color Alpha(Color c, float a) { c.a = a; return c; }

namespace Col {
    inline const Color Bg          = Hex(0x121212);
    inline const Color BgElev      = Hex(0x1A1A1A);
    inline const Color BgActive    = Hex(0x232323);
    inline const Color BgHover     = Hex(0x1F1F1F);
    inline const Color Line        = Hex(0x1E1E1E);
    inline const Color Border      = Hex(0x262626);
    inline const Color Border2     = Hex(0x2E2E2E);
    inline const Color Text        = Hex(0xF2F2F2);
    inline const Color Text2       = Hex(0xBDBDBD);
    inline const Color Text3       = Hex(0x8A8A8A);
    inline const Color TextDim     = Hex(0x9A9A9A);
    inline const Color Disabled    = Hex(0xBDBDBD, 0.35f);
    inline const Color Accent      = Hex(0xE6E6E6);
    inline const Color AccentFg    = Hex(0x121212);
    // Monochrome tokens: the whole shell reads in neutral greys, no colour
    // accents on status, log levels or script icons.
    inline const Color Success     = Hex(0xE0E0E0);
    inline const Color Warning     = Hex(0xBDBDBD);
    inline const Color Danger      = Hex(0xF2F2F2);
    inline const Color Info        = Hex(0x9A9A9A);
    inline const Color LuaBlue     = Hex(0xBDBDBD);
    inline const Color Clear       = Color{ 0, 0, 0, 0 };

    // Translucent smoke-grey glass: neutral dark-grey frosted layers with
    // partial alpha so the blurred desktop colours keep bleeding through the
    // whole shell, like the reference glass over the Roblox scene.
    inline const Color GlassTitle  = Color{ 0.10f, 0.10f, 0.10f, 0.34f };
    inline const Color GlassRail   = Color{ 0.09f, 0.09f, 0.09f, 0.28f };
    inline const Color GlassSide   = Color{ 0.11f, 0.11f, 0.11f, 0.30f };
    inline const Color GlassStrip  = Color{ 0.10f, 0.10f, 0.10f, 0.24f };
    inline const Color GlassCrumb  = Color{ 0.09f, 0.09f, 0.09f, 0.18f };
    inline const Color GlassCanvas = Color{ 0.10f, 0.10f, 0.10f, 0.22f };
    inline const Color GlassPanel  = Color{ 0.09f, 0.09f, 0.09f, 0.40f };
    // Frosted smoke-grey base painted over the blurred capture (or over the
    // transparent surface when capture is unavailable) so the shell reads as
    // grey smoked glass while the backdrop colours stay visible.
    inline const Color GlassFallback = Color{ 0.10f, 0.10f, 0.10f, 0.42f };
    inline const Color GlassPopup  = Color{ 0.10f, 0.10f, 0.10f, 0.90f };
    inline const Color GlassDialog = Color{ 0.11f, 0.11f, 0.11f, 0.92f };
    inline const Color GlassLine   = Color{ 1.0f, 1.0f, 1.0f, 0.08f };
    inline const Color GlassLineSoft = Color{ 1.0f, 1.0f, 1.0f, 0.05f };
    inline const Color Chip        = Color{ 1.0f, 1.0f, 1.0f, 0.05f };
    inline const Color ChipHot     = Color{ 1.0f, 1.0f, 1.0f, 0.09f };
    inline const Color ChipActive  = Color{ 1.0f, 1.0f, 1.0f, 0.13f };
}

namespace Metrics {
    // Global UI scale: layout and text stay at their designed logical sizes while the
    // whole interface renders at this fraction, keeping every page usable in a tiny window.
    constexpr float UiScale  = 1.0f;
    constexpr float TitleH    = 34.0f;
    constexpr float ActivityW = 46.0f;
    constexpr float SidebarW  = 214.0f;
    constexpr float TabH      = 40.0f;
    constexpr float CrumbH    = 26.0f;
    constexpr float StatusH   = 22.0f;
    constexpr float ActivityItemH = 36.0f;
    // Instance target menu keeps a bounded row count; the rest is summarised.
    constexpr int MaxInstanceRows = 10;

    // IBM Plex Sans (neutral engineering grotesque) for the chrome, bundled as
    // RCDATA resources 202-204 and 207 and registered in a private DirectWrite
    // collection, with Segoe UI as the fallback if extraction fails. IBM Plex
    // Mono ships as resources 205-206 for the editor; Cascadia Mono / Consolas
    // stay available as system choices.
    inline const wchar_t* UiFont         = L"IBM Plex Sans";
    inline const wchar_t* UiFontFallback = L"Segoe UI";
    inline const wchar_t* MonoFont       = L"IBM Plex Mono";
    inline const wchar_t* MonoFontFallback = L"Consolas";
}

// Top of the editor/home stage below the title bar, tab strip and breadcrumb.
inline float ContentTop() { return Metrics::TitleH + Metrics::TabH + Metrics::CrumbH; }

inline RectF R(float x, float y, float w, float h) { return RectF{ x, y, x + w, y + h }; }
inline float W(const RectF& r) { return r.right - r.left; }
inline float H(const RectF& r) { return r.bottom - r.top; }
inline float Cx(const RectF& r) { return (r.left + r.right) * 0.5f; }
inline float Cy(const RectF& r) { return (r.top + r.bottom) * 0.5f; }
inline bool InRect(const RectF& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
inline RectF Inset(const RectF& r, float d) { return RectF{ r.left + d, r.top + d, r.right - d, r.bottom - d }; }
inline RectF Offset(const RectF& r, float dx, float dy) { return RectF{ r.left + dx, r.top + dy, r.right + dx, r.bottom + dy }; }
inline float ClampF(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
