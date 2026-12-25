#pragma once

// BlazeUI redesign theme system for the internal ImGui UI.
// Palette data and derivation rules mirror mockups/blaze-redesign/tokens.json 1:1.
// Colors are stored as opaque IM_COL32(r,g,b,255) (pre-blended hex from tokens.json);
// glass surfaces carry explicit alpha values matching tokens.json -> glass.

#include "core/globals.hpp"

#include <imgui/imgui.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace module::core::graphics::ui::blaze
{
struct ThemeBase
{
    const char* name;
    ImU32 accent;
    ImU32 accent_hover;
    ImU32 accent_light;
    ImU32 on_accent;
    ImU32 main;
    ImU32 side;
    ImU32 popup;
    ImU32 text;
    ImU32 secondary;
    ImU32 muted;
};

inline constexpr ThemeBase kThemes[] = {
    {"Dark", IM_COL32(0xFF, 0xFF, 0xFF, 0xFF), IM_COL32(0xE4, 0xE6, 0xEF, 0xFF), IM_COL32(0xFF, 0xFF, 0xFF, 0xFF),
     IM_COL32(0x11, 0x12, 0x18, 0xFF), IM_COL32(0x0E, 0x0F, 0x13, 0xFF), IM_COL32(0x15, 0x16, 0x1C, 0xFF),
     IM_COL32(0x19, 0x1A, 0x22, 0xFF), IM_COL32(0xFF, 0xFF, 0xFF, 0xFF), IM_COL32(0xD2, 0xD3, 0xDC, 0xFF),
     IM_COL32(0x8E, 0x90, 0x9C, 0xFF)},
    {"Violet Blaze", IM_COL32(0x77, 0x65, 0xFF, 0xFF), IM_COL32(0x86, 0x75, 0xFF, 0xFF),
     IM_COL32(0xA0, 0x93, 0xFF, 0xFF), IM_COL32(0xFF, 0xFF, 0xFF, 0xFF), IM_COL32(0x18, 0x1A, 0x1E, 0xFF),
     IM_COL32(0x1D, 0x1E, 0x24, 0xFF), IM_COL32(0x20, 0x21, 0x2B, 0xFF), IM_COL32(0xF2, 0xF3, 0xF8, 0xFF),
     IM_COL32(0xC2, 0xC5, 0xD1, 0xFF), IM_COL32(0x8B, 0x8E, 0x9B, 0xFF)},
    {"Amethyst", IM_COL32(0xA8, 0x55, 0xF7, 0xFF), IM_COL32(0xB8, 0x6B, 0xFA, 0xFF), IM_COL32(0xC5, 0x8B, 0xFB, 0xFF),
     IM_COL32(0xFF, 0xFF, 0xFF, 0xFF), IM_COL32(0x17, 0x12, 0x1C, 0xFF), IM_COL32(0x1D, 0x15, 0x25, 0xFF),
     IM_COL32(0x22, 0x1A, 0x2B, 0xFF), IM_COL32(0xF6, 0xEE, 0xFB, 0xFF), IM_COL32(0xD4, 0xC4, 0xE4, 0xFF),
     IM_COL32(0x98, 0x8B, 0xA8, 0xFF)},
    {"Crimson", IM_COL32(0xEF, 0x47, 0x63, 0xFF), IM_COL32(0xFA, 0x5B, 0x77, 0xFF), IM_COL32(0xFF, 0x7A, 0x8C, 0xFF),
     IM_COL32(0xFF, 0xFF, 0xFF, 0xFF), IM_COL32(0x1F, 0x17, 0x1B, 0xFF), IM_COL32(0x26, 0x1B, 0x20, 0xFF),
     IM_COL32(0x2C, 0x20, 0x27, 0xFF), IM_COL32(0xFB, 0xF0, 0xF3, 0xFF), IM_COL32(0xD8, 0xC2, 0xCA, 0xFF),
     IM_COL32(0x9B, 0x84, 0x90, 0xFF)},
    {"Emerald", IM_COL32(0x34, 0xD3, 0x99, 0xFF), IM_COL32(0x4E, 0xE2, 0xA8, 0xFF), IM_COL32(0x6E, 0xE7, 0xB7, 0xFF),
     IM_COL32(0x0B, 0x1E, 0x16, 0xFF), IM_COL32(0x13, 0x1D, 0x1A, 0xFF), IM_COL32(0x18, 0x26, 0x22, 0xFF),
     IM_COL32(0x1D, 0x2E, 0x29, 0xFF), IM_COL32(0xED, 0xF9, 0xF4, 0xFF), IM_COL32(0xC2, 0xDC, 0xD2, 0xFF),
     IM_COL32(0x84, 0x9E, 0x94, 0xFF)},
    {"Ocean Cyan", IM_COL32(0x22, 0xD3, 0xEE, 0xFF), IM_COL32(0x38, 0xDE, 0xF7, 0xFF), IM_COL32(0x67, 0xE8, 0xF9, 0xFF),
     IM_COL32(0x0B, 0x1B, 0x22, 0xFF), IM_COL32(0x11, 0x1C, 0x24, 0xFF), IM_COL32(0x16, 0x23, 0x2E, 0xFF),
     IM_COL32(0x1B, 0x2B, 0x38, 0xFF), IM_COL32(0xEE, 0xF8, 0xFC, 0xFF), IM_COL32(0xBF, 0xD8, 0xE5, 0xFF),
     IM_COL32(0x7F, 0x9A, 0xA8, 0xFF)},
    {"Amber", IM_COL32(0xFB, 0xBF, 0x24, 0xFF), IM_COL32(0xFA, 0xCC, 0x3E, 0xFF), IM_COL32(0xFC, 0xD3, 0x4D, 0xFF),
     IM_COL32(0x23, 0x1A, 0x05, 0xFF), IM_COL32(0x1E, 0x1B, 0x15, 0xFF), IM_COL32(0x26, 0x21, 0x19, 0xFF),
     IM_COL32(0x2E, 0x27, 0x1D, 0xFF), IM_COL32(0xFB, 0xF6, 0xEC, 0xFF), IM_COL32(0xDC, 0xD2, 0xC0, 0xFF),
     IM_COL32(0x9E, 0x93, 0x7F, 0xFF)},
    {"Tokyo Night", IM_COL32(0x7A, 0xA2, 0xF7, 0xFF), IM_COL32(0x8D, 0xB3, 0xFF, 0xFF),
     IM_COL32(0xB4, 0xC8, 0xFF, 0xFF), IM_COL32(0x10, 0x15, 0x2B, 0xFF), IM_COL32(0x16, 0x16, 0x1E, 0xFF),
     IM_COL32(0x1A, 0x1B, 0x26, 0xFF), IM_COL32(0x1F, 0x20, 0x30, 0xFF), IM_COL32(0xE4, 0xEB, 0xFF, 0xFF),
     IM_COL32(0xB4, 0xC4, 0xEB, 0xFF), IM_COL32(0x7B, 0x87, 0xB3, 0xFF)},
    {"Catppuccin", IM_COL32(0xCB, 0xA6, 0xF7, 0xFF), IM_COL32(0xD8, 0xB8, 0xFA, 0xFF), IM_COL32(0xE3, 0xCE, 0xFF, 0xFF),
     IM_COL32(0x24, 0x18, 0x33, 0xFF), IM_COL32(0x1E, 0x1E, 0x2E, 0xFF), IM_COL32(0x18, 0x18, 0x25, 0xFF),
     IM_COL32(0x25, 0x25, 0x38, 0xFF), IM_COL32(0xCD, 0xD6, 0xF4, 0xFF), IM_COL32(0xBA, 0xC2, 0xDE, 0xFF),
     IM_COL32(0x7F, 0x84, 0x9C, 0xFF)},
    {"Rose Pine", IM_COL32(0xC4, 0xA7, 0xE7, 0xFF), IM_COL32(0xD4, 0xBD, 0xF0, 0xFF), IM_COL32(0xEB, 0xD6, 0xFF, 0xFF),
     IM_COL32(0x24, 0x1A, 0x33, 0xFF), IM_COL32(0x19, 0x17, 0x24, 0xFF), IM_COL32(0x1F, 0x1D, 0x2E, 0xFF),
     IM_COL32(0x26, 0x23, 0x3A, 0xFF), IM_COL32(0xE0, 0xDE, 0xF4, 0xFF), IM_COL32(0xCF, 0xCB, 0xE8, 0xFF),
     IM_COL32(0x90, 0x8C, 0xAA, 0xFF)},
    {"Sakura Night", IM_COL32(0xFF, 0x8F, 0xB1, 0xFF), IM_COL32(0xFF, 0xA6, 0xC3, 0xFF),
     IM_COL32(0xFF, 0xC2, 0xD5, 0xFF), IM_COL32(0x2E, 0x10, 0x20, 0xFF), IM_COL32(0x17, 0x10, 0x16, 0xFF),
     IM_COL32(0x1D, 0x14, 0x1C, 0xFF), IM_COL32(0x27, 0x1C, 0x26, 0xFF), IM_COL32(0xFC, 0xEA, 0xF0, 0xFF),
     IM_COL32(0xE8, 0xC9, 0xD6, 0xFF), IM_COL32(0xB8, 0x94, 0xA6, 0xFF)},
    {"Matrix Mint", IM_COL32(0x3B, 0xE4, 0x77, 0xFF), IM_COL32(0x58, 0xEC, 0x8D, 0xFF),
     IM_COL32(0x7E, 0xF5, 0xA6, 0xFF), IM_COL32(0x06, 0x22, 0x12, 0xFF), IM_COL32(0x10, 0x1A, 0x14, 0xFF),
     IM_COL32(0x14, 0x23, 0x1A, 0xFF), IM_COL32(0x19, 0x2B, 0x20, 0xFF), IM_COL32(0xEC, 0xFF, 0xF1, 0xFF),
     IM_COL32(0xBF, 0xE6, 0xCC, 0xFF), IM_COL32(0x79, 0xA4, 0x8B, 0xFF)},
};
inline constexpr int kThemeCount = static_cast<int>(sizeof(kThemes) / sizeof(kThemes[0]));
inline constexpr int kDefaultTheme = 0; // Dark

inline constexpr ImU32 kWhite = 0xFFFFFFFFu;
inline constexpr ImU32 kBlack = 0xFF000000u;

inline ImU32 mix(ImU32 a, ImU32 b, float t)
{
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    const int ar = (a >> IM_COL32_R_SHIFT) & 0xFF, ag = (a >> IM_COL32_G_SHIFT) & 0xFF,
              ab = (a >> IM_COL32_B_SHIFT) & 0xFF, aa = (a >> IM_COL32_A_SHIFT) & 0xFF;
    const int br = (b >> IM_COL32_R_SHIFT) & 0xFF, bg = (b >> IM_COL32_G_SHIFT) & 0xFF,
              bb = (b >> IM_COL32_B_SHIFT) & 0xFF, ba = (b >> IM_COL32_A_SHIFT) & 0xFF;
    return IM_COL32(static_cast<int>(ar + (br - ar) * t + 0.5f), static_cast<int>(ag + (bg - ag) * t + 0.5f),
                    static_cast<int>(ab + (bb - ab) * t + 0.5f), static_cast<int>(aa + (ba - aa) * t + 0.5f));
}

inline ImU32 with_alpha(ImU32 c, float a)
{
    const int alpha =
        static_cast<int>(((c >> IM_COL32_A_SHIFT) & 0xFF) * (a < 0.0f ? 0.0f : (a > 1.0f ? 1.0f : a)) + 0.5f);
    return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT);
}

struct Derived
{
    const char* name = "";
    ImU32 accent = 0, accent_hover = 0, accent_pressed = 0, accent_light = 0, on_accent = 0;
    ImU32 main = 0, side = 0, popup = 0, text = 0, secondary = 0, muted = 0;
    ImU32 accent_soft = 0, accent_track = 0;
    ImU32 bg_control = 0, bg_control_hover = 0, bg_row_hover = 0, bg_row_active = 0, bg_popup_inner = 0;
    ImU32 bg_drawer = 0, card_dark = 0, editor_dark = 0;
    ImU32 toggle_track_off = 0, toggle_knob_off = 0, slider_track = 0;
    ImU32 border_subtle = 0, border_control = 0, border_popup = 0, row_line = 0;
    ImU32 shell_glass = 0, main_glass = 0, sidebar_glass = 0, drawer_glass = 0, card_glass = 0, editor_glass = 0,
          control_glass = 0, popup_glass = 0;
    int theme_index = kDefaultTheme;
    float blur_radius = 28.0f;
    int panel_alpha_pct = 76;
};

inline Derived g{};

inline void recompute(int index, float blur_radius, int panel_alpha_pct)
{
    index = index < 0 ? 0 : (index >= kThemeCount ? kThemeCount - 1 : index);
    blur_radius = blur_radius < 10.0f ? 10.0f : (blur_radius > 50.0f ? 50.0f : blur_radius);
    panel_alpha_pct = panel_alpha_pct < 40 ? 40 : (panel_alpha_pct > 100 ? 100 : panel_alpha_pct);
    const ThemeBase& th = kThemes[index];
    Derived& d = g;
    d.theme_index = index;
    d.blur_radius = blur_radius;
    d.panel_alpha_pct = panel_alpha_pct;
    d.name = th.name;
    d.accent = th.accent;
    d.accent_hover = th.accent_hover;
    d.accent_light = th.accent_light;
    d.on_accent = th.on_accent;
    d.main = th.main;
    d.side = th.side;
    d.popup = th.popup;
    d.text = th.text;
    d.secondary = th.secondary;
    d.muted = th.muted;
    d.accent_pressed = mix(d.accent, kBlack, 0.12f);
    d.bg_control = mix(d.side, d.accent, 0.07f);
    d.bg_control_hover = mix(d.side, d.accent, 0.13f);
    d.bg_row_hover = mix(d.side, d.accent, 0.09f);
    d.bg_row_active = mix(d.side, d.accent, 0.16f);
    d.accent_soft = mix(d.side, d.accent, 0.20f);
    d.accent_track = mix(d.side, d.accent, 0.28f);
    d.toggle_track_off = mix(d.main, kWhite, 0.055f);
    d.toggle_knob_off = mix(d.muted, d.main, 0.42f);
    d.slider_track = mix(d.main, kWhite, 0.08f);
    d.border_subtle = mix(d.main, kWhite, 0.035f);
    d.border_control = mix(d.main, kWhite, 0.05f);
    d.border_popup = mix(d.popup, d.accent, 0.13f);
    d.bg_drawer = mix(d.side, d.main, 0.45f);
    d.bg_popup_inner = mix(d.popup, kWhite, 0.06f);
    d.row_line = mix(d.main, d.accent, 0.045f);
    d.card_dark = mix(d.main, kBlack, 0.20f);
    d.editor_dark = mix(d.main, kBlack, 0.34f);
    const float main_alpha = static_cast<float>(panel_alpha_pct) / 100.0f;
    d.shell_glass = with_alpha(d.card_dark, 0.62f);
    d.main_glass = with_alpha(d.main, main_alpha);
    d.sidebar_glass = with_alpha(d.side, 0.84f);
    d.drawer_glass = with_alpha(d.bg_drawer, 0.78f);
    d.card_glass = with_alpha(d.card_dark, 0.82f);
    d.editor_glass = with_alpha(d.editor_dark, 0.86f);
    d.control_glass = with_alpha(d.bg_control, 0.88f);
    d.popup_glass = with_alpha(d.popup, 0.88f);
}

inline std::filesystem::path config_path()
{
    if (!Shared::workspace_folder.empty())
        return Shared::workspace_folder.parent_path() / "ui_theme.cfg";
    return {};
}

inline void load()
{
    int index = kDefaultTheme;
    float blur = 28.0f;
    int alpha = 76;
    const auto path = config_path();
    if (!path.empty())
    {
        std::ifstream in(path);
        std::string key;
        while (in >> key)
        {
            if (key == "theme")
                in >> index;
            else if (key == "blur")
                in >> blur;
            else if (key == "alpha")
                in >> alpha;
            else
            {
                std::string skip;
                in >> skip;
            }
        }
    }
    recompute(index, blur, alpha);
}

inline void save()
{
    const auto path = config_path();
    if (path.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::trunc);
    if (out)
        out << "theme " << g.theme_index << "\nblur " << static_cast<int>(g.blur_radius + 0.5f) << "\nalpha "
            << g.panel_alpha_pct << "\n";
}

inline void set_theme(int index)
{
    recompute(index, g.blur_radius, g.panel_alpha_pct);
    save();
}

inline void set_blur(float radius)
{
    recompute(g.theme_index, radius, g.panel_alpha_pct);
    save();
}

inline void set_panel_alpha(int pct)
{
    recompute(g.theme_index, g.blur_radius, pct);
    save();
}

// Monaco theme JSON for the active palette (pushed into the WebView2 editor).
inline std::string monaco_theme_json()
{
    auto hex = [](ImU32 c)
    {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%02X%02X%02X", (c >> IM_COL32_R_SHIFT) & 0xFF, (c >> IM_COL32_G_SHIFT) & 0xFF,
                      (c >> IM_COL32_B_SHIFT) & 0xFF);
        return std::string(buf);
    };
    const Derived& d = g;
    const std::string kw = hex(d.accent_light);
    const std::string fn = hex(mix(d.accent_light, d.text, 0.35f));
    const std::string bg = hex(d.editor_dark);
    const std::string hl = hex(mix(d.editor_dark, d.accent, 0.10f));
    const std::string ln = hex(d.muted);
    const std::string sel = hex(d.accent_soft);
    const std::string cur = hex(d.accent_light);
    const std::string txt = hex(mix(d.text, d.main, 0.12f));
    return std::string("{\"base\":\"vs-dark\",\"inherit\":true,\"rules\":[") + "{\"token\":\"\",\"foreground\":\"" +
           txt + "\"}," + "{\"token\":\"comment\",\"foreground\":\"" + hex(d.muted) + "\",\"fontStyle\":\"italic\"}," +
           "{\"token\":\"keyword\",\"foreground\":\"" + kw + "\"}," +
           "{\"token\":\"string\",\"foreground\":\"9EE6B0\"}," + "{\"token\":\"number\",\"foreground\":\"F5C97B\"}," +
           "{\"token\":\"type\",\"foreground\":\"84D6F7\"}," + "{\"token\":\"identifier\",\"foreground\":\"" + txt +
           "\"}," + "{\"token\":\"delimiter\",\"foreground\":\"" + hex(d.secondary) + "\"}," +
           "{\"token\":\"operator\",\"foreground\":\"" + hex(d.secondary) +
           "\"}],\"colors\":{"
           "\"editor.background\":\"#00000000\",\"editorGutter.background\":\"#00000000\","
           "\"editorLineNumber.foreground\":\"#" +
           ln + "\",\"editorLineNumber.activeForeground\":\"#" + hex(d.text) +
           "\","
           "\"editor.selectionBackground\":\"#" +
           sel + "\",\"editor.inactiveSelectionBackground\":\"#" + sel +
           "\","
           "\"editor.lineHighlightBackground\":\"#" +
           hl + "\",\"editorCursor.foreground\":\"#" + cur +
           "\","
           "\"editorWidget.background\":\"#" +
           hex(d.popup) + "\",\"editorWidget.border\":\"#" + hex(d.border_popup) + "\"}}";
}
} // namespace module::core::graphics::ui::blaze
