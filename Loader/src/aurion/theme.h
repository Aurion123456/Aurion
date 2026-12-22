// Aurion V1 UI — native C++/Direct2D rebuild.
// Shared colour tokens and layout metrics, mirrored from the original app's theme variables.
#pragma once

#include <d2d1.h>
#include <dwrite.h>
#include <string>
#include <string_view>

using Color = D2D1_COLOR_F;
using RectF = D2D1_RECT_F;

// Raw sRGB hex, never touched by the active theme. Used to build palettes and
// theme previews; ordinary UI code calls Hex(), which remaps neutral greys
// through the active theme so every widget follows the selected palette.
inline Color RawHex(unsigned rgb, float a = 1.0f) {
    return Color{ float((rgb >> 16) & 0xFF) / 255.0f, float((rgb >> 8) & 0xFF) / 255.0f, float(rgb & 0xFF) / 255.0f, a };
}
inline Color Alpha(Color c, float a) { c.a = a; return c; }

namespace Col {
    inline Color Bg          = RawHex(0x121212);
    inline Color BgElev      = RawHex(0x1A1A1A);
    inline Color BgActive    = RawHex(0x232323);
    inline Color BgHover     = RawHex(0x1F1F1F);
    inline Color Line        = RawHex(0x1E1E1E);
    inline Color Border      = RawHex(0x262626);
    inline Color Border2     = RawHex(0x2E2E2E);
    inline Color Text        = RawHex(0xF2F2F2);
    inline Color Text2       = RawHex(0xBDBDBD);
    inline Color Text3       = RawHex(0x8A8A8A);
    inline Color TextDim     = RawHex(0x9A9A9A);
    inline Color Disabled    = RawHex(0xBDBDBD, 0.35f);
    inline Color Accent      = RawHex(0xE6E6E6);
    inline Color AccentFg    = RawHex(0x121212);
    // Monochrome tokens: the whole shell reads in neutral greys, no colour
    // accents on status, log levels or script icons.
    inline Color Success     = RawHex(0xE0E0E0);
    inline Color Warning     = RawHex(0xBDBDBD);
    inline Color Danger      = RawHex(0xF2F2F2);
    inline Color Info        = RawHex(0x9A9A9A);
    inline Color LuaBlue     = RawHex(0xBDBDBD);
    inline Color Clear       = Color{ 0, 0, 0, 0 };
    // Set by App::ApplyThemePalette; while true, neutral hex literals in the
    // UI are resolved against the live theme tokens instead of fixed greys.
    inline bool LegacyRemap   = false;

    inline Color MixLocal(Color a, Color b, float t) {
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        return Color{ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                      a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
    }

    // Maps the legacy dark-shell neutral ramp (0x121212 surfaces .. 0xF2F2F2
    // text) onto the active palette's surfaces, borders and text tokens.
    inline Color RemapNeutral(float v, float alpha) {
        Color c;
        if (v <= 0.075f) c = Bg;
        else if (v <= 0.105f) c = MixLocal(Bg, BgElev, (v - 0.075f) / 0.030f);
        else if (v <= 0.145f) c = MixLocal(BgElev, BgActive, (v - 0.105f) / 0.040f);
        else if (v <= 0.200f) c = MixLocal(BgActive, Border2, (v - 0.145f) / 0.055f);
        else if (v <= 0.300f) c = MixLocal(Border2, MixLocal(Border2, Text3, 0.55f), (v - 0.200f) / 0.100f);
        else if (v <= 0.480f) c = MixLocal(MixLocal(Border2, Text3, 0.55f), Text3, (v - 0.300f) / 0.180f);
        else if (v <= 0.600f) c = MixLocal(Text3, Text2, (v - 0.480f) / 0.120f);
        else if (v <= 0.780f) c = MixLocal(Text2, Text, (v - 0.600f) / 0.180f);
        else c = Text;
        c.a = alpha;
        return c;
    }

    // Translucent smoke-grey glass: neutral dark-grey frosted layers with
    // partial alpha so the blurred desktop colours keep bleeding through the
    // whole shell, like the reference glass over the Roblox scene.
    inline Color GlassTitle  = Color{ 0.10f, 0.10f, 0.10f, 0.34f };
    inline Color GlassRail   = Color{ 0.09f, 0.09f, 0.09f, 0.28f };
    inline Color GlassSide   = Color{ 0.11f, 0.11f, 0.11f, 0.30f };
    inline Color GlassStrip  = Color{ 0.10f, 0.10f, 0.10f, 0.24f };
    inline Color GlassCrumb  = Color{ 0.09f, 0.09f, 0.09f, 0.18f };
    inline Color GlassCanvas = Color{ 0.10f, 0.10f, 0.10f, 0.22f };
    inline Color GlassPanel  = Color{ 0.09f, 0.09f, 0.09f, 0.40f };
    // Frosted smoke-grey base painted over the blurred capture (or over the
    // transparent surface when capture is unavailable) so the shell reads as
    // grey smoked glass while the backdrop colours stay visible.
    inline Color GlassFallback = Color{ 0.10f, 0.10f, 0.10f, 0.42f };
    inline Color GlassPopup  = Color{ 0.10f, 0.10f, 0.10f, 0.90f };
    inline Color GlassDialog = Color{ 0.11f, 0.11f, 0.11f, 0.92f };
    inline Color GlassLine   = Color{ 1.0f, 1.0f, 1.0f, 0.08f };
    inline Color GlassLineSoft = Color{ 1.0f, 1.0f, 1.0f, 0.05f };
    inline Color Chip        = Color{ 1.0f, 1.0f, 1.0f, 0.05f };
    inline Color ChipHot     = Color{ 1.0f, 1.0f, 1.0f, 0.09f };
    inline Color ChipActive  = Color{ 1.0f, 1.0f, 1.0f, 0.13f };
}

// Theme-aware hex: neutral values follow the active palette, saturated colours
// (Roblox blue, error reds, theme previews via RawHex) pass through untouched.
inline Color Hex(unsigned rgb, float a = 1.0f) {
    const unsigned r = (rgb >> 16) & 0xFF;
    const unsigned g = (rgb >> 8) & 0xFF;
    const unsigned b = rgb & 0xFF;
    if (Col::LegacyRemap && r == g && g == b) {
        return Col::RemapNeutral(float(r) / 255.0f, a);
    }
    return RawHex(rgb, a);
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
