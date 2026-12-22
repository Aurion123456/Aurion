#include "app.h"
#include "../install_layout.hpp"
#include "payload.hpp"
#include "text_util.hpp"
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>

// =====================================================================
// Frame orchestration
// =====================================================================

void App::Render(Gfx& g) {
    hits.clear();
    iBeamRects.clear();
    sliderTracks.clear();
    menuButtonRects.assign(12, RectF{ 0, 0, 0, 0 });
    overflowTabIndices.clear();
    tabOverflowRect = RectF{ 0, 0, 0, 0 };
    navTipText.clear();

    {
        int fontIdx = Num(L"editorFontFamily");
        static const wchar_t* fonts[] = { L"IBM Plex Mono", L"Cascadia Mono", L"Consolas" };
        if (fontIdx < 0 || fontIdx > 2) fontIdx = 0;
        editorFont = fonts[fontIdx];
        g.SetMonoFont(editorFont);
        editorFontSize = static_cast<float>(std::clamp(Num(L"editorFontSize"), 10, 28));
    }

    RenderBackground(g);
    RenderTitleBar(g);

    // Volt-style workspace shell: icon rail on the far left, tabs + Run/Layout/
    // Instance strip, breadcrumb row, editor (or Home welcome), and the
    // Terminals panel docked underneath. Page::Hub keeps its own catalogue
    // sidebar beside the rail. All panels stay translucent so the live blurred
    // backdrop keeps reading through the window.
    if (showActivityBar) RenderActivityBar(g);
    if (page == Page::Hub) {
        RenderHub(g);
    } else if (page == Page::Editor) {
        if (IsOn(L"showScriptExplorer")) RenderExplorerSidebar(g);
        RenderTabsAndToolbar(g);
        RenderCrumbBar(g);
        if (showHome) RenderWelcome(g);
        else if (ActiveIsScript()) RenderEditor(g);
        if (showConsole) RenderConsole(g);
    } else if (page == Page::Settings) {
        RenderSettings(g);
    } else if (page == Page::Accounts) {
        RenderAccounts(g);
    } else if (page == Page::Versions) {
        RenderVersions(g);
    }
    if (showStatusBar) RenderStatusBar(g);
    if (showActivityBar && !navTipText.empty()) {
        float tw = g.MeasureW(navTipText, 11.0f, 500, false);
        RectF tr = R(Metrics::ActivityW + 8.0f, navTipY - 14.0f, tw + 20.0f, 28.0f);
        g.FillRound(tr, 7.0f, Col::GlassPopup);
        g.StrokeRound(tr, 7.0f, Col::GlassLine, 1.0f);
        g.Text(R(tr.left + 10.0f, tr.top, tw + 4.0f, H(tr)), navTipText, 11.0f, Col::Text, 500, false, Align::Near, Align::Center);
    }
    RenderPopups(g);
    if (confirmKind != ConfirmKind::None) RenderConfirmModal(g);
    if (startupPopup && !StartupAnimating()) {
        hits.clear();
        RenderStartupPopup(g);
    }
    RenderToast(g);
    if (StartupAnimating()) {
        hits.clear();
        RenderStartupAnimation(g);
    }
    UpdateCursor();
}

// =====================================================================
// Background
// =====================================================================

void App::RenderBackground(Gfx& g) {
    // Neutral smoke-grey wash over the blurred desktop capture so the shell
    // reads as grey smoked glass with the backdrop colours bleeding through.
    const uint64_t now = GetTickCount64();
    const float t = backgroundAnimStart ? static_cast<float>(now - backgroundAnimStart) / 1000.0f : 0.0f;
    const float drift = IsOn(L"bgAnimated") ? t : 0.0f;
    g.FillRect(R(0, 0, winW, winH), Alpha(Col::Bg, 0.22f));

    if (IsOn(L"bgEnable")) {
        const float intensity = std::clamp(static_cast<float>(Num(L"bgIntensity")), 10.0f, 100.0f) / 100.0f;
        const float radiusScale = std::clamp(static_cast<float>(Num(L"fxRadius")), 40.0f, 140.0f) / 100.0f;
        const float glowR = std::max(winW, winH) * 0.55f * radiusScale;
        const Color accent = Col::Accent;
        const float cx1 = winW * (0.24f + 0.07f * std::sin(drift * 0.33f));
        const float cy1 = winH * (0.20f + 0.06f * std::cos(drift * 0.27f));
        g.RadialGlow(cx1, cy1, glowR, Alpha(accent, 0.16f * intensity), 0.45f, 0.22f);
        const float cx2 = winW * (0.80f + 0.06f * std::cos(drift * 0.29f));
        const float cy2 = winH * (0.78f + 0.07f * std::sin(drift * 0.23f));
        g.RadialGlow(cx2, cy2, glowR * 0.9f, Alpha(Col::MixLocal(accent, Col::Bg, 0.4f), 0.14f * intensity), 0.5f, 0.25f);
        if (IsOn(L"bgTexture")) {
            const float markSize = std::min(winW, winH) * 0.46f;
            const float pulse = 0.035f + 0.01f * std::sin(drift * 0.6f);
            DrawLogo(g, R((winW - markSize) * 0.5f, (winH - markSize) * 0.5f, markSize, markSize),
                     Alpha(Col::Text, pulse * intensity));
        }
        if (noelTheme) {
            for (int i = 0; i < 56; ++i) {
                const float fx = static_cast<float>((i * 73) % 101) / 100.0f;
                const float speed = 18.0f + static_cast<float>((i * 29) % 37);
                const float phase = static_cast<float>(i) * 0.61f;
                const float y = std::fmod(static_cast<float>((i * 47) % 97) / 97.0f * (winH + 40.0f) + drift * speed,
                                          winH + 40.0f) - 20.0f;
                const float x = fx * winW + std::sin(drift * 0.7f + phase) * 26.0f;
                const float r = 1.0f + static_cast<float>((i * 13) % 5) * 0.35f;
                const float a = 0.14f + 0.20f * (0.5f + 0.5f * std::sin(drift * 0.9f + phase));
                g.Circle(x, y, r, Color{ 1.0f, 1.0f, 1.0f, a * intensity });
            }
        }
    }

    if (IsOn(L"fxGlow")) {
        const float radiusScale = std::clamp(static_cast<float>(Num(L"fxRadius")), 40.0f, 140.0f) / 100.0f;
        const float gh = 150.0f * radiusScale;
        g.FillGradient(R(0, 0, winW, gh), 0.0f,
                       { { 0.0f, Alpha(Col::Text, 0.075f) }, { 1.0f, Alpha(Col::Text, 0.0f) } },
                       D2D1::Point2F(0, 0), D2D1::Point2F(0, gh));
    }
    if (IsOn(L"fxVignette")) {
        const Color dark = Alpha(Col::MixLocal(Col::Bg, RawHex(0x000000), 0.65f), 0.42f);
        const Color clear = Alpha(dark, 0.0f);
        g.FillGradient(R(0, 0, 120, winH), 0.0f, { { 0.0f, dark }, { 1.0f, clear } },
                       D2D1::Point2F(0, 0), D2D1::Point2F(120, 0));
        g.FillGradient(R(winW - 120, 0, 120, winH), 0.0f, { { 0.0f, clear }, { 1.0f, dark } },
                       D2D1::Point2F(winW - 120, 0), D2D1::Point2F(winW, 0));
        g.FillGradient(R(0, winH - 110, winW, 110), 0.0f, { { 0.0f, clear }, { 1.0f, dark } },
                       D2D1::Point2F(0, winH - 110), D2D1::Point2F(0, winH));
    }
    if (IsOn(L"fxNoise")) {
        const uint32_t phase = static_cast<uint32_t>((now / 125) & 0xFFFF);
        for (int i = 0; i < 160; ++i) {
            const uint32_t h = static_cast<uint32_t>(i + 1) * 2654435761u ^ (phase * 40503u);
            const float x = static_cast<float>((h >> 8) % 10007u) / 10007.0f * winW;
            const float y = static_cast<float>((h >> 20) % 10007u) / 10007.0f * winH;
            const float a = 0.012f + 0.016f * (static_cast<float>((h >> 4) & 0xFF) / 255.0f);
            g.FillRect(R(x, y, 1.6f, 1.6f), Color{ 1.0f, 1.0f, 1.0f, a });
        }
    }

    g.FillGradient(R(0, winH - 140, winW, 140), 0.0f,
                   { { 0.0f, Color{ 1.0f, 1.0f, 1.0f, 0.0f } }, { 1.0f, Color{ 1.0f, 1.0f, 1.0f, 0.10f } } },
                   D2D1::Point2F(0, winH - 140), D2D1::Point2F(0, winH));
}

bool App::StartupAnimating() const {
    return !startupAnimDone;
}

void App::FinishStartupAnimation() {
    startupAnimDone = true;
    UpdateCursor();
    Invalidate();
}

bool App::BackgroundAnimating() const {
    if (hwnd && GetForegroundWindow() != hwnd) return false;
    return IsOn(L"bgEnable") && (IsOn(L"bgAnimated") || noelTheme || IsOn(L"fxNoise"));
}

void App::RenderStartupAnimation(Gfx& g) {
    const uint64_t now = GetTickCount64();
    const float elapsed = startupAnimStart ? static_cast<float>(now - startupAnimStart) : 2500.0f;
    if (elapsed >= 2400.0f) {
        startupAnimDone = true;
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    const float intro = std::clamp(elapsed / 650.0f, 0.0f, 1.0f);
    const float ease = 1.0f - std::pow(1.0f - intro, 3.0f);
    const float fade = elapsed > 1900.0f ? std::clamp(1.0f - (elapsed - 1900.0f) / 500.0f, 0.0f, 1.0f) : 1.0f;
    const float cx = winW * 0.5f;
    const float cy = winH * 0.5f;
    g.FillRect(R(0, 0, winW, winH), Alpha(Col::Bg, 0.97f * fade));
    g.RadialGlow(cx, cy - 26.0f, 220.0f * (0.7f + 0.3f * ease), Alpha(Col::Accent, 0.22f * fade * ease), 0.4f, 0.2f);
    if (noelTheme) {
        const float t = elapsed / 1000.0f;
        for (int i = 0; i < 32; ++i) {
            const float fx = static_cast<float>((i * 61) % 97) / 97.0f;
            const float y = std::fmod(static_cast<float>((i * 41) % 89 + 1) * 13.0f + t * (22.0f + (i % 5) * 8.0f),
                                      winH + 30.0f) - 15.0f;
            const float x = fx * winW + std::sin(t * 0.8f + i) * 18.0f;
            g.Circle(x, y, 1.2f + static_cast<float>((i * 7) % 4) * 0.45f,
                     Color{ 1.0f, 1.0f, 1.0f, (0.22f + 0.18f * std::sin(t + i)) * fade });
        }
    }
    const float markSize = 76.0f * (0.72f + 0.28f * ease);
    DrawLogo(g, R(cx - markSize * 0.5f, cy - 74.0f - markSize * 0.5f, markSize, markSize),
             Alpha(Col::Text, fade * (0.35f + 0.65f * ease)));
    const float ringR = 46.0f + 70.0f * ease;
    g.Ring(cx, cy - 74.0f, ringR, Alpha(Col::Text, 0.16f * (1.0f - ease * 0.65f) * fade), 1.4f);
    g.Text(R(0, cy + 12.0f, winW, 34.0f), L"Aurion V1", 24.0f, Alpha(Col::Text, ease * fade), 700, false,
           Align::Center, Align::Center);
    g.TextSpaced(R(0, cy + 46.0f, winW, 18.0f), L"LOADER", 10.5f, Alpha(Col::Text3, 0.9f * ease * fade), 600, 0.28f,
                 Align::Center, Align::Center);
    const float barW = 190.0f;
    const float barX = cx - barW * 0.5f;
    const float barY = cy + 86.0f;
    const float progress = std::clamp(elapsed / 2200.0f, 0.0f, 1.0f);
    g.FillRound(R(barX, barY, barW, 3.0f), 1.5f, Alpha(Col::Text, 0.12f * fade));
    g.FillRound(R(barX, barY, barW * progress, 3.0f), 1.5f, Alpha(Col::Text, 0.85f * fade));
}

// =====================================================================
// Title bar
// =====================================================================

void App::RenderTitleBar(Gfx& g) {
    float h = Metrics::TitleH;
    g.FillRect(R(0, 0, winW, h), Col::GlassTitle);
    g.FillRect(R(0, h - 1.0f, winW, 1.0f), Col::GlassLine);

    // Brand strip: drag area above the tab row with the Aurion V1 mark at the
    // top-left; the window controls stay so the borderless window can still
    // be minimized, maximized and closed.
    DrawLogo(g, R(10, 4, 24, 24), Col::Text);
    g.Text(R(42, 0, 180, h), L"Aurion V1", 12.0f, Col::Text, 600, false, Align::Near, Align::Center);
    g.Text(R(42 + g.MeasureW(L"Aurion V1", 12.0f, 600, false) + 10, 0, 120, h), L"Loader", 11.0f, Hex(0x6A6A6A), 500, false, Align::Near, Align::Center);

    // Window controls
    float cw = 46.0f;
    RectF rClose = R(winW - cw, 0, cw, h);
    RectF rMax = R(winW - cw * 2, 0, cw, h);
    RectF rMin = R(winW - cw * 3, 0, cw, h);
    auto winBtn = [&](const RectF& r, Icon icon, int action, bool close) {
        bool hot = Hover(r);
        if (hot) g.FillRect(r, close ? Hex(0x3A3A3A) : Col::BgActive);
        DrawIcon(g, icon, R(Cx(r) - 5, Cy(r) - 5, 10, 10), hot ? Col::Text : Hex(0xBDBDBD), close ? 1.0f : 1.0f);
        AddHit(action, 0, r);
    };
    winBtn(rMin, Icon::Minus, ActWinMin, false);
    winBtn(rMax, IsZoomed(hwnd) ? Icon::Restore : Icon::Maximize, ActWinMax, false);
    winBtn(rClose, Icon::X, ActWinClose, true);
}

// =====================================================================
// Activity bar
// =====================================================================

void App::RenderActivityBar(Gfx& g) {
    float bottom = AppBottom(*this);
    float top = Metrics::TitleH;
    float aw = Metrics::ActivityW;
    g.FillRect(R(0, top, aw, bottom - top), Col::GlassRail);
    g.FillRect(R(aw - 1.0f, top, 1.0f, bottom - top), Col::GlassLine);

    struct NavDef { Icon icon; int act; int arg; const wchar_t* tip; };
    const NavDef defs[5] = {
        { Icon::Home, ActGoHome, 0, L"Home" },
        { Icon::FilePen, ActNavEditor, 0, L"Scripts" },
        { Icon::Compass, ActNavHub, 0, L"Hub" },
        { Icon::User, ActNavAccounts, 0, L"Accounts" },
        { Icon::Download, ActNavVersions, 0, L"Versions" },
    };
    for (int i = 0; i < 5; ++i) {
        bool active = false;
        switch (i) {
        case 0: active = page == Page::Editor && showHome; break;
        case 1: active = page == Page::Editor && !showHome; break;
        case 2: active = page == Page::Hub; break;
        case 3: active = page == Page::Accounts; break;
        case 4: active = page == Page::Versions; break;
        default: break;
        }
        RectF r = R(6, top + 10 + i * 40, aw - 13, 34);
        bool hot = Hover(r);
        if (active) {
            g.FillRound(r, 8.0f, Col::ChipActive);
            g.StrokeRound(r, 8.0f, Col::GlassLineSoft, 1.0f);
            g.FillRound(R(0, Cy(r) - 10, 2.5f, 20), 1.25f, Col::Text);
        } else if (hot) {
            g.FillRound(r, 8.0f, Col::Chip);
        }
        Color c = active ? Col::Text : (hot ? Hex(0xC8C8C8) : Hex(0x808080));
        DrawIcon(g, defs[i].icon, R(Cx(r) - 9, Cy(r) - 9, 18, 18), c, 1.6f);
        if (hot) {
            navTipText = defs[i].tip;
            navTipY = Cy(r);
        }
        AddHit(defs[i].act, defs[i].arg, r);
    }

    // Bottom gear
    RectF gr = R(6, bottom - 44, aw - 13, 34);
    bool gActive = page == Page::Settings;
    bool gHot = Hover(gr);
    if (gActive) {
        g.FillRound(gr, 8.0f, Col::ChipActive);
        g.StrokeRound(gr, 8.0f, Col::GlassLineSoft, 1.0f);
        g.FillRound(R(0, Cy(gr) - 10, 2.5f, 20), 1.25f, Col::Text);
    } else if (gHot) {
        g.FillRound(gr, 8.0f, Col::Chip);
    }
    Color gc = gActive ? Col::Text : (gHot ? Hex(0xC8C8C8) : Hex(0x808080));
    DrawIcon(g, Icon::Gear, R(Cx(gr) - 9, Cy(gr) - 9, 18, 18), gc, 1.5f);
    if (gHot) {
        navTipText = L"Settings";
        navTipY = Cy(gr);
    }
    AddHit(ActNavSettings, 0, gr);
}

// =====================================================================
// Status bar
// =====================================================================

void App::RenderStatusBar(Gfx& g) {
    float y = winH - Metrics::StatusH;
    g.FillRect(R(0, y, winW, 1.0f), Col::Line);
    float cy = y + Metrics::StatusH * 0.5f;

    // Left cluster: worker state, selected process, execution targets.
    bool busy = shared && shared->busy.load();
    std::wstring status = BusyText();
    float x = 10.0f;
    g.Circle(x + 4.0f, cy, 3.2f, busy ? Col::Warning : Hex(0x5E5E5E));
    x += 14.0f;
    {
        float tw = g.MeasureW(status, 11.0f, 500, false);
        g.Text(R(x, y, tw + 8, Metrics::StatusH), status, 11.0f, busy ? Col::Text : Hex(0x9A9A9A), 500, false, Align::Near, Align::Center);
        x += tw + 14.0f;
    }
    auto sep = [&]() {
        g.Text(R(x, y, 12, Metrics::StatusH), L"\u00B7", 11.0f, Hex(0x4E4E4E), 400, false, Align::Center, Align::Center);
        x += 13.0f;
    };
    sep();
    {
        std::wstring proc;
        Color pc = Hex(0x7C7C7C);
        if (selectedPid == 0) {
            proc = processes.empty() ? L"No Roblox process" : L"No process selected";
        } else {
            proc = L"PID " + std::to_wstring(selectedPid);
            if (IsPidInjected(selectedPid)) {
                proc += L" \u00B7 injected";
                pc = Col::Success;
            } else {
                proc += L" \u00B7 not injected";
                pc = Hex(0xBDBDBD);
            }
        }
        float tw = g.MeasureW(proc, 11.0f, 400, false);
        g.Text(R(x, y, tw + 8, Metrics::StatusH), proc, 11.0f, pc, 400, false, Align::Near, Align::Center);
        x += tw + 14.0f;
    }
    sep();
    {
        std::wstring targets;
        const size_t total = instances.size();
        if (total == 0) {
            targets = L"Targets: none online";
        } else if (targetAll) {
            targets = L"Targets: all (" + std::to_wstring(total) + L")";
        } else {
            size_t sel = 0;
            for (const InstanceRecord& inst : instances) if (selectedInstances.count(inst.id) != 0) ++sel;
            targets = L"Targets: " + std::to_wstring(sel) + L" of " + std::to_wstring(total);
        }
        float tw = g.MeasureW(targets, 11.0f, 400, false);
        g.Text(R(x, y, tw + 8, Metrics::StatusH), targets, 11.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
    }

    // Right cluster, laid out right-to-left: version, elevation, Module.dll.
    float rightX = winW - 10.0f;
    auto rightItem = [&](const std::wstring& text, Color c) {
        float tw = g.MeasureW(text, 11.0f, 400, false);
        float rx = rightX - tw;
        g.Text(R(rx, y, tw + 6, Metrics::StatusH), text, 11.0f, c, 400, false, Align::Near, Align::Center);
        rightX = rx - 14.0f;
    };
    rightItem(L"Aurion V1 Loader v1.0.7", Hex(0x5E5E5E));
    rightItem(IsProcessElevated() ? L"Elevated" : L"Standard user", IsProcessElevated() ? Hex(0xBDBDBD) : Hex(0x8A8A8A));
    rightItem(L"Auto-download", Hex(0x7C7C7C));
}

// =====================================================================
// Explorer sidebar
// =====================================================================

void App::RenderExplorerSidebar(Gfx& g) {
    float left = AppLeft(*this);
    float top = Metrics::TitleH;
    float bottom = AppBottom(*this);
    float right = left + Metrics::SidebarW;
    float width = Metrics::SidebarW;
    float viewH = bottom - top;
    g.FillRect(R(left, top, width, viewH), Col::GlassSide);
    g.FillRect(R(right - 1.0f, top, 1.0f, viewH), Col::GlassLine);

    const float padX = 10.0f;
    const float contentW = width - 1.0f - padX * 2.0f;

    // ---- Search field ----
    RectF searchR = R(left + padX, top + 10, contentW, 30);
    bool sf = focus == Focus::ExplorerSearch;
    bool sh = Hover(searchR);
    g.FillRound(searchR, 8.0f, sf ? Color{ 0.0f, 0.0f, 0.0f, 0.075f } : (sh ? Col::ChipHot : Col::Chip));
    g.StrokeRound(searchR, 8.0f, sf ? Hex(0x4A4A4A) : Col::GlassLineSoft, 1.0f);
    DrawIcon(g, Icon::Search, R(searchR.left + 9, Cy(searchR) - 6, 12, 12), sf ? Hex(0xD0D0D0) : Hex(0x7E7E7E), 1.5f);
    {
        float tx = searchR.left + 28.0f;
        float maxW = W(searchR) - 38.0f;
        if (explorerSearch.empty()) {
            g.Text(R(tx, searchR.top, maxW, H(searchR)), L"Search scripts", 12.0f, Hex(0x747474), 400, false, Align::Near, Align::Center);
            if (sf) {
                uint64_t now = GetTickCount64();
                if (((now - caretResetTick) % 1060) < 560) g.FillRect(R(tx, Cy(searchR) - 7, 1.3f, 14), Col::Text);
            }
        } else {
            g.Text(R(tx, searchR.top, maxW, H(searchR)), explorerSearch, 12.0f, Col::Text, 400, false, Align::Near, Align::Center, true);
            if (sf) {
                float tw = g.MeasureW(explorerSearch, 12.0f, 400, false);
                uint64_t now = GetTickCount64();
                if (((now - caretResetTick) % 1060) < 560 && tw < maxW - 4) g.FillRect(R(tx + tw + 1, Cy(searchR) - 7, 1.3f, 14), Col::Text);
            }
        }
    }
    AddHit(ActExplorerSearch, 0, searchR);
    iBeamRects.push_back(searchR);

    // ---- data ----
    std::vector<int> scriptIdx;
    for (size_t i = 0; i < tabs.size(); ++i) {
        if (tabs[i].kind != TabKind::Script) continue;
        if (!explorerSearch.empty() && !ContainsStr(tabs[i].title, explorerSearch) && !ContainsStr(tabs[i].path, explorerSearch)) continue;
        scriptIdx.push_back(static_cast<int>(i));
    }

    std::vector<std::wstring> shownFiles;
    for (const std::wstring& path : AurionInstall::ListLuaFiles(AurionInstall::ScriptDirectory(), 24)) {
        const size_t slash = path.find_last_of(L"\\/");
        const std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
        if (!explorerSearch.empty() && !ContainsStr(name, explorerSearch)) continue;
        shownFiles.push_back(path);
    }
    explorerFiles = shownFiles;

    // ---- scroll view ----
    RectF view = R(left, top + 48.0f, width - 1.0f, bottom - top - 48.0f);
    sidebarScrollArea = view;

    const float secHeadH = 26.0f;
    const float rowH = 28.0f;
    const float procH = 30.0f;
    const float instH = 26.0f;
    const float hairH = 13.0f; // 6 above + 1 line + 6 below

    auto sectionHeight = [&]() -> float {
        float total = 6.0f;
        total += secHeadH + rowH * static_cast<float>(std::max<size_t>(1, scriptIdx.size())) + 4.0f;
        total += secHeadH + rowH * 2.0f + 4.0f;
        total += secHeadH + rowH * static_cast<float>(std::max<size_t>(1, shownFiles.size())) + 4.0f;
        total += hairH;
        total += secHeadH + (processes.empty() ? 24.0f : procH * static_cast<float>(processes.size())) + 4.0f;
        total += hairH;
        total += secHeadH + (instances.empty() ? 24.0f : instH * static_cast<float>(instances.size())) + 32.0f + 4.0f;
        return total;
    };
    sidebarMaxScroll = std::max(0.0f, sectionHeight() - H(view));
    sidebarScroll = std::clamp(sidebarScroll, 0.0f, sidebarMaxScroll);

    g.PushClip(view);
    auto clipRect = [&](const RectF& r) -> RectF {
        return RectF{ std::max(r.left, view.left), std::max(r.top, view.top),
                      std::min(r.right, view.right), std::min(r.bottom, view.bottom) };
    };
    auto hoverIn = [&](const RectF& r) { return InRect(view, mx, my) && InRect(r, mx, my); };
    auto hitIn = [&](int action, int arg, const RectF& r) {
        RectF c = clipRect(r);
        if (c.right > c.left && c.bottom > c.top) AddHit(action, arg, c);
    };
    auto sectionLabel = [&](float y, const wchar_t* label) {
        g.TextSpaced(R(left + padX + 2, y, contentW - 4, secHeadH), label, 10.5f, Hex(0x8A8A8A), 600, 0.09f, Align::Near, Align::Center);
    };
    auto countLabel = [&](float y, size_t n, float rightEdge) {
        std::wstring cnt = std::to_wstring(n);
        g.Text(R(rightEdge - 20, y, 20, secHeadH), cnt, 11.0f, Hex(0x6E6E6E), 500, false, Align::Far, Align::Center);
    };
    auto hairline = [&](float& y) {
        y += 6.0f;
        g.FillRect(R(left + padX, y, contentW, 1.0f), Col::GlassLineSoft);
        y += 7.0f;
    };

    float y = view.top + 6.0f - sidebarScroll;

    // ---- Scripts ----
    sectionLabel(y, L"SCRIPTS");
    {
        RectF plusR = R(right - 26, y + 3, 20, 20);
        bool ph = hoverIn(plusR);
        if (ph) g.FillRound(plusR, 5.0f, Col::Chip);
        DrawIcon(g, Icon::Plus, R(Cx(plusR) - 5.5f, Cy(plusR) - 5.5f, 11, 11), ph ? Col::Text : Hex(0x9A9A9A), 1.6f);
        hitIn(ActNewScript, 0, plusR);
        countLabel(y, scriptIdx.size(), right - 30);
    }
    y += secHeadH;
    if (scriptIdx.empty()) {
        g.Text(R(left + padX + 4, y, contentW - 8, rowH), explorerSearch.empty() ? L"No scripts open" : L"No matches", 12.0f, Hex(0x747474), 400, false, Align::Near, Align::Center, true);
        y += rowH;
    } else {
        for (int idx : scriptIdx) {
            const Tab& t = tabs[static_cast<size_t>(idx)];
            bool active = !showHome && idx == activeTab;
            RectF row = R(left + 6, y, width - 13, rowH - 2);
            bool hot = hoverIn(row);
            if (active) {
                g.FillRound(row, 6.0f, Col::ChipActive);
                g.FillRound(R(row.left, row.top + 5, 2.2f, H(row) - 10), 1.1f, Col::Text);
            } else if (hot) {
                g.FillRound(row, 6.0f, Col::Chip);
            }
            DrawIcon(g, Icon::Script, R(row.left + 10, Cy(row) - 6, 12, 12), active ? Col::Text : (hot ? Hex(0xDCDCDC) : Hex(0x848484)), 1.5f);
            g.Text(R(row.left + 28, row.top, W(row) - 42, H(row)), t.title, 12.5f,
                   active ? Col::Text : (hot ? Hex(0xE2E2E2) : Hex(0xB8B8B8)), active ? 600 : 400, false, Align::Near, Align::Center, true);
            if (t.dirty) g.Circle(row.right - 10, Cy(row), 2.4f, Hex(0xE6E6E6));
            hitIn(ActTabSelect, idx, row);
            y += rowH;
        }
    }
    y += 4.0f;

    // ---- Auto Execute ----
    sectionLabel(y, L"AUTO EXECUTE");
    y += secHeadH;
    {
        struct AutoDef { const wchar_t* id; const wchar_t* label; };
        const AutoDef autos[2] = {
            { L"autoExecutePrimary", L"Auto-execute primary" },
            { L"executeOnJoin", L"Execute on join" },
        };
        for (int i = 0; i < 2; ++i) {
            bool on = IsOn(autos[i].id);
            RectF row = R(left + 6, y, width - 13, rowH - 2);
            bool hot = hoverIn(row);
            if (hot) g.FillRound(row, 6.0f, Col::Chip);
            g.Text(R(row.left + 10, row.top, W(row) - 58, H(row)), autos[i].label, 12.0f, on ? Col::Text : Hex(0xB0B0B0), 400, false, Align::Near, Align::Center, true);
            RectF tr = R(row.right - 42, Cy(row) - 8, 30, 16);
            g.FillRound(tr, 8.0f, on ? (hot ? Hex(0xFFFFFF) : Col::Text) : (hot ? Hex(0x343434) : Hex(0x262626)));
            g.StrokeRound(tr, 8.0f, on ? Col::Text : Col::GlassLine, 1.0f);
            g.Circle(on ? tr.right - 8 : tr.left + 8, Cy(tr), 5.5f, on ? Hex(0x121212) : (hot ? Hex(0xAAAAAA) : Hex(0x7E7E7E)));
            hitIn(ActAutoToggle, i, row);
            y += rowH;
        }
    }
    y += 4.0f;

    // ---- Files (installed script folder) ----
    sectionLabel(y, L"FILES");
    {
        RectF folderR = R(right - 26, y + 3, 20, 20);
        bool fh = hoverIn(folderR);
        if (fh) g.FillRound(folderR, 5.0f, Col::Chip);
        DrawIcon(g, Icon::Folder, R(Cx(folderR) - 5.5f, Cy(folderR) - 5.5f, 11, 11), fh ? Col::Text : Hex(0x9A9A9A), 1.5f);
        hitIn(ActExplorerFolder, 0, folderR);
        countLabel(y, shownFiles.size(), right - 30);
    }
    y += secHeadH;
    if (shownFiles.empty()) {
        g.Text(R(left + padX + 4, y, contentW - 8, rowH), explorerSearch.empty() ? L"No script files" : L"No matches", 12.0f, Hex(0x747474), 400, false, Align::Near, Align::Center, true);
        y += rowH;
    } else {
        for (size_t i = 0; i < shownFiles.size(); ++i) {
            const size_t slash = shownFiles[i].find_last_of(L"\\/");
            const std::wstring name = slash == std::wstring::npos ? shownFiles[i] : shownFiles[i].substr(slash + 1);
            RectF row = R(left + 6, y, width - 13, rowH - 2);
            bool hot = hoverIn(row);
            if (hot) g.FillRound(row, 6.0f, Col::Chip);
            DrawIcon(g, Icon::File, R(row.left + 10, Cy(row) - 6, 12, 12), hot ? Hex(0xDCDCDC) : Hex(0x848484), 1.5f);
            g.Text(R(row.left + 28, row.top, W(row) - 40, H(row)), name, 12.0f,
                   hot ? Hex(0xE2E2E2) : Hex(0xB0B0B0), 400, false, Align::Near, Align::Center, true);
            hitIn(ActExplorerFile, static_cast<int>(i), row);
            y += rowH;
        }
    }
    y += 4.0f;
    hairline(y);

    // ---- Roblox ----
    sectionLabel(y, L"ROBLOX");
    {
        RectF refR = R(right - 26, y + 3, 20, 20);
        bool rh = hoverIn(refR);
        if (rh) g.FillRound(refR, 5.0f, Col::Chip);
        DrawIcon(g, Icon::Refresh, R(Cx(refR) - 5.5f, Cy(refR) - 5.5f, 11, 11), rh ? Col::Text : Hex(0x9A9A9A), 1.5f);
        hitIn(ActLoaderRefresh, 0, refR);
        countLabel(y, processes.size(), right - 30);
    }
    y += secHeadH;
    if (processes.empty()) {
        g.Text(R(left + padX + 4, y, contentW - 8, 24.0f), L"No client running", 12.0f, Hex(0x7A7A7A), 400, false, Align::Near, Align::Center, true);
        y += 24.0f;
    } else {
        for (size_t i = 0; i < processes.size(); ++i) {
            const RobloxProcess& p = processes[i];
            const bool sel = p.pid == selectedPid;
            const bool injected = IsPidInjected(p.pid);
            RectF row = R(left + 6, y, width - 13, procH - 2);
            const bool hot = hoverIn(row);
            if (sel) {
                g.FillRound(row, 6.0f, Col::ChipActive);
                g.FillRound(R(row.left, row.top + 5, 2.2f, H(row) - 10), 1.1f, Col::Text);
            } else if (hot) {
                g.FillRound(row, 6.0f, Col::Chip);
            }
            g.Circle(row.left + 12, Cy(row), 3.2f, injected ? Col::Text : (sel ? Hex(0xD0D0D0) : Hex(0x6E6E6E)));
            g.Text(R(row.left + 24, row.top, W(row) - 86, H(row)), L"PID " + std::to_wstring(p.pid), 12.0f,
                   sel ? Col::Text : Hex(0xD0D0D0), sel ? 600 : 400, false, Align::Near, Align::Center);
            std::wstring chip = injected ? L"Injected" : L"Ready";
            g.Text(R(row.right - 62, row.top, 56, H(row)), chip, 10.5f, injected ? Hex(0xE0E0E0) : Hex(0x848484), injected ? 600 : 400, false, Align::Far, Align::Center);
            hitIn(ActLoaderProcess, static_cast<int>(p.pid), row);
            y += procH;
        }
    }
    y += 4.0f;
    hairline(y);

    // ---- Instances ----
    sectionLabel(y, L"INSTANCES");
    {
        RectF allR = R(right - 44, y + 4, 36, 18);
        bool hot = hoverIn(allR);
        g.FillRound(allR, 9.0f, targetAll ? Col::ChipActive : (hot ? Col::ChipHot : Col::Chip));
        g.StrokeRound(allR, 9.0f, targetAll ? Col::GlassLine : Col::GlassLineSoft, 1.0f);
        g.Text(allR, L"All", 10.0f, targetAll ? Col::Text : Hex(0x9A9A9A), 600, false, Align::Center, Align::Center);
        hitIn(ActLoaderToggleAll, 1, allR);
    }
    y += secHeadH;
    if (instances.empty()) {
        g.Text(R(left + padX + 4, y, contentW - 8, 24.0f), L"None registered", 12.0f, Hex(0x7A7A7A), 400, false, Align::Near, Align::Center, true);
        y += 24.0f;
    } else {
        for (size_t i = 0; i < instances.size(); ++i) {
            const InstanceRecord& inst = instances[i];
            const bool savedSel = selectedInstances.count(inst.id) != 0;
            const bool checked = targetAll || savedSel;
            RectF row = R(left + 6, y, width - 13, instH - 2);
            const bool hot = hoverIn(row);
            if (hot) g.FillRound(row, 6.0f, Col::Chip);
            RectF box = R(row.left + 10, row.top + (H(row) - 14) * 0.5f, 14, 14);
            g.FillRound(box, 4.0f, checked ? Col::Text : Col::Chip);
            g.StrokeRound(box, 4.0f, checked ? Col::Text : Hex(0x444444), 1.0f);
            if (checked) DrawIcon(g, Icon::Check, R(box.left + 2.2f, box.top + 2.2f, 9.5f, 9.5f), Hex(0x121212), 2.0f);
            g.Text(R(row.left + 31, row.top, W(row) - 98, H(row)), L"Instance #" + std::to_wstring(i + 1), 12.0f,
                   checked ? Col::Text : Hex(0xAAAAAA), savedSel ? 600 : 400, false, Align::Near, Align::Center, true);
            g.Text(R(row.right - 70, row.top, 62, H(row)), L"PID " + std::to_wstring(inst.pid), 10.5f, Hex(0x6E6E6E), 400, false, Align::Far, Align::Center, true);
            hitIn(ActLoaderInstance, static_cast<int>(i), row);
            y += instH;
        }
    }
    {
        RectF pingR = R(left + padX, y + 4, contentW, 28);
        const bool busy = shared && shared->busy.load();
        const bool enabled = !instances.empty() && !busy;
        const bool hot = enabled && hoverIn(pingR);
        g.FillRound(pingR, 7.0f, hot ? Col::ChipHot : Col::Chip);
        g.StrokeRound(pingR, 7.0f, Col::GlassLineSoft, 1.0f);
        Color c = !enabled ? Hex(0x5E5E5E) : (hot ? Col::Text : Hex(0xC8C8C8));
        DrawIcon(g, Icon::RadioOn, R(pingR.left + 11, Cy(pingR) - 6, 12, 12), c, 1.5f);
        g.Text(R(pingR.left + 30, pingR.top, W(pingR) - 60, H(pingR)), busy && !instances.empty() ? L"Pinging\u2026" : L"Ping", 12.0f, c, 500, false, Align::Near, Align::Center);
        if (enabled) hitIn(ActLoaderPing, 0, pingR);
        y += 32.0f;
    }

    g.PopClip();
}


// =====================================================================
// Tabs + toolbar
// =====================================================================

namespace {
std::wstring InstanceChipText(const App& a) {
    if (a.instances.empty()) return L"No instance";
    if (a.targetAll) return a.instances.size() > 1 ? L"All instances" : L"Instance #1";
    int first = -1, count = 0;
    for (size_t i = 0; i < a.instances.size(); ++i) {
        if (a.selectedInstances.count(a.instances[i].id) != 0) {
            if (first < 0) first = static_cast<int>(i);
            ++count;
        }
    }
    if (first < 0) return L"No instance";
    std::wstring label = L"Instance #" + std::to_wstring(first + 1);
    if (count > 1) label += L" +" + std::to_wstring(count - 1);
    return label;
}
} // namespace

void App::RenderTabsAndToolbar(Gfx& g) {
    float mainX = EditorMainX(*this);
    bool script = ActiveIsScript();

    float tabTop = Metrics::TitleH;
    float tabH = Metrics::TabH;
    float rowH = tabH - 1.0f;
    g.FillRect(R(mainX, tabTop, winW - mainX, rowH), Col::GlassStrip);
    g.FillRect(R(mainX, tabTop + rowH, winW - mainX, 1.0f), Col::GlassLine);

    const float labelSize = 11.5f;
    const float chipH = 24.0f;
    const float chipY = tabTop + (rowH - chipH) * 0.5f;

    // ---- right cluster, laid out right-to-left: overflow, Layout, Roblox
    // actions, Run. The instance chip sits in the breadcrumb row directly below
    // so the two Roblox buttons stay visible in the toolbar without squeezing
    // open tabs; below ~980 DIP they collapse to icon chips. ----
    RectF moreR = R(winW - 10.0f - chipH, chipY, chipH, chipH);
    float layoutTw = g.MeasureW(L"Layout", labelSize, 500, false);
    float layoutW = 9.0f + 12.0f + 5.0f + layoutTw + 4.0f + 10.0f + 8.0f;
    RectF layoutR = R(moreR.left - 6.0f - layoutW, chipY, layoutW, chipH);
    const bool compactRoblox = winW < 980.0f;
    // A running client turns the launch chip into Close Roblox; the poll
    // clears processes when the client exits, flipping it back to Launch.
    const bool robloxRunning = !processes.empty();
    const bool robloxInstalled = RobloxInstalled();
    const wchar_t* launchLabel = robloxRunning ? L"Close Roblox" : L"Launch";
    // Launch keeps its label at every width so the Roblox mark always reads
    // as a Launch button instead of an unlabeled icon chip.
    const float launchTw = g.MeasureW(launchLabel, labelSize, 500, false);
    const wchar_t* manageLabel = robloxInstalled ? L"Delete Roblox" : L"Download Roblox";
    const float manageTw = compactRoblox ? 0.0f : g.MeasureW(manageLabel, labelSize, 500, false);
    const float launchW = 9.0f + 12.0f + 6.0f + launchTw + 11.0f;
    const float manageW = compactRoblox ? chipH : (9.0f + 12.0f + 6.0f + manageTw + 11.0f);
    RectF manageR = R(layoutR.left - 6.0f - manageW, chipY, manageW, chipH);
    RectF launchR = R(manageR.left - 4.0f - launchW, chipY, launchW, chipH);
    float runTw = g.MeasureW(L"Run", labelSize, 600, false);
    float runW = 11.0f + 10.0f + 5.0f + runTw + 13.0f;
    RectF runR = R(launchR.left - 8.0f - runW, chipY, runW, chipH);
    float clusterLeft = runR.left;

    menuButtonRects[8] = layoutR;
    menuButtonRects[9] = moreR;
    snippetsButtonRect = moreR;

    // ---- tabs: Home + open scripts. Hidden tabs remain reachable through
    // an overflow menu appended after the "+" button. ----
    float x = mainX + 6.0f;
    float tabRectY = tabTop + 5.0f;
    float tabRectH = rowH - 8.0f;
    auto drawTab = [&](float tx, float tw, Icon icon, const std::wstring& title, bool active, bool hot, bool home, int index) {
        RectF tr = R(tx, tabRectY, tw, tabRectH);
        if (active) {
            g.FillRound(tr, 7.0f, Col::ChipActive);
            g.StrokeRound(tr, 7.0f, Col::GlassLineSoft, 1.0f);
        } else if (hot) {
            g.FillRound(tr, 7.0f, Col::Chip);
        }
        Color ic = active ? Col::Text : (hot ? Hex(0xDCDCDC) : Hex(0x808080));
        DrawIcon(g, icon, R(tx + 10.0f, Cy(tr) - 6.5f, 13, 13), ic, 1.55f);
        g.Text(R(tx + 28.0f, tr.top, tw - 38.0f, H(tr)), title, 11.5f,
               active ? Col::Text : (hot ? Hex(0xDCDCDC) : Hex(0x9A9A9A)), active ? 600 : 500, false, Align::Near, Align::Center, true);
        if (home) AddHit(ActGoHome, 0, tr);
        else AddHit(ActTabSelect, index, R(tx, tr.top, tw - 22.0f, H(tr)));
    };
    const float homeW = 10.0f + 13.0f + 6.0f + g.MeasureW(L"Home", 11.5f, 600, false) + 14.0f;
    std::vector<int> scriptTabs;
    std::vector<float> scriptTabW;
    for (size_t i = 0; i < tabs.size(); ++i) {
        if (tabs[i].kind != TabKind::Script) continue;
        const bool act = !showHome && static_cast<int>(i) == activeTab;
        const float titleW = g.MeasureW(tabs[i].title, 11.5f, act ? 600 : 500, false);
        scriptTabs.push_back(static_cast<int>(i));
        scriptTabW.push_back(10.0f + 13.0f + 6.0f + titleW + 8.0f + 18.0f + 4.0f);
    }
    float simX = mainX + 6.0f;
    bool allFit = true;
    if (simX + homeW < clusterLeft - 4.0f) simX += homeW + 2.0f;
    for (float tw : scriptTabW) {
        if (simX + tw > clusterLeft - 30.0f) { allFit = false; break; }
        simX += tw;
    }
    const float overflowReserve = allFit ? 0.0f : 56.0f;

    // Home tab (virtual: always first, selects the welcome stage).
    if (x + homeW < clusterLeft - 4.0f - overflowReserve) {
        RectF tr = R(x, tabRectY, homeW, tabRectH);
        bool active = page == Page::Editor && showHome;
        drawTab(x, homeW, Icon::Home, L"Home", active, Hover(tr), true, -1);
        x += homeW + 2.0f;
    } else {
        allFit = false;
    }
    std::vector<int> hiddenTabs;
    for (size_t k = 0; k < scriptTabs.size(); ++k) {
        const int i = scriptTabs[k];
        const float tabW = scriptTabW[k];
        if (x + tabW > clusterLeft - 30.0f - overflowReserve) {
            hiddenTabs.push_back(i);
            continue;
        }
        const Tab& tab = tabs[static_cast<size_t>(i)];
        bool act = !showHome && i == activeTab;
        RectF tr = R(x, tabRectY, tabW, tabRectH);
        drawTab(x, tabW, Icon::Script, tab.title, act, Hover(tr), false, i);
        // close button
        RectF xr = R(x + tabW - 22.0f, Cy(tr) - 8.0f, 16, 16);
        bool xh = Hover(xr);
        if (tabs.size() > 1) {
            if (xh) g.FillRound(xr, 5.0f, Col::ChipHot);
            DrawIcon(g, Icon::X, R(Cx(xr) - 4.0f, Cy(xr) - 4.0f, 8, 8), xh ? Col::Text : Hex(0x8A8A8A), 1.5f);
            AddHit(ActTabClose, i, xr);
        }
        x += tabW;
    }

    // "+" new tab sits right after the visible tabs, clear of the action cluster.
    {
        const float plusLimit = std::max(mainX + 4.0f, clusterLeft - (hiddenTabs.empty() ? 30.0f : 58.0f));
        float plusX = std::clamp(x + 2.0f, mainX + 4.0f, plusLimit);
        RectF newR = R(plusX, tabTop + (rowH - 24.0f) * 0.5f, 24, 24);
        bool newHot = Hover(newR);
        if (newHot) g.FillRound(newR, 6.0f, Col::ChipHot);
        DrawIcon(g, Icon::Plus, R(Cx(newR) - 6.5f, Cy(newR) - 6.5f, 13, 13), newHot ? Col::Text : Hex(0x9A9A9A), 1.6f);
        AddHit(ActNewScript, 0, newR);

        if (!hiddenTabs.empty()) {
            RectF ovR = R(newR.right + 2.0f, newR.top, 24, 24);
            bool ovHot = Hover(ovR);
            bool ovOpen = openMenu == 11;
            if (ovHot || ovOpen) g.FillRound(ovR, 6.0f, ovOpen ? Col::ChipActive : Col::ChipHot);
            Color dc = ovHot || ovOpen ? Col::Text : Hex(0x9A9A9A);
            float dy = Cy(ovR);
            g.Circle(Cx(ovR) - 4.5f, dy, 1.4f, dc);
            g.Circle(Cx(ovR), dy, 1.4f, dc);
            g.Circle(Cx(ovR) + 4.5f, dy, 1.4f, dc);
            menuButtonRects[11] = ovR;
            tabOverflowRect = ovR;
            overflowTabIndices = hiddenTabs;
            AddHit(ActTitleMenu, 11, ovR);
        }
    }

    // ---- Run pill (primary light pill) ----
    {
        bool runHot = Hover(runR) && script;
        g.FillRound(runR, chipH * 0.5f, script ? (runHot ? Hex(0xFFFFFF) : Hex(0xF2F2F2)) : Col::Chip);
        if (!script) g.StrokeRound(runR, chipH * 0.5f, Col::GlassLineSoft, 1.0f);
        Color runCol = script ? Hex(0x121212) : Hex(0x6A6A6A);
        DrawIcon(g, Icon::Play, R(runR.left + 11.0f, Cy(runR) - 5.0f, 10, 10), runCol, 1.6f);
        g.Text(R(runR.left + 26.0f, runR.top, runTw + 6.0f, H(runR)), L"Run", labelSize, runCol, 600, false, Align::Near, Align::Center);
        if (script) AddHit(ActTbRun, 0, runR);
    }

    // ---- Layout chip ----
    {
        bool layHot = Hover(layoutR);
        bool layOpen = openMenu == 8;
        g.FillRound(layoutR, 7.0f, layOpen ? Col::ChipActive : (layHot ? Col::ChipHot : Col::Chip));
        g.StrokeRound(layoutR, 7.0f, Col::GlassLineSoft, 1.0f);
        DrawIcon(g, Icon::LayoutGrid, R(layoutR.left + 9.0f, Cy(layoutR) - 6.0f, 12, 12), layHot || layOpen ? Col::Text : Hex(0xB0B0B0), 1.5f);
        g.Text(R(layoutR.left + 26.0f, layoutR.top, layoutTw + 4.0f, H(layoutR)), L"Layout", labelSize,
               layHot || layOpen ? Col::Text : Hex(0xD0D0D0), 500, false, Align::Near, Align::Center);
        DrawIcon(g, Icon::ChevronDown, R(layoutR.right - 18.0f, Cy(layoutR) - 4.5f, 9, 9), layHot ? Col::Text : Hex(0x8A8A8A), 1.5f);
        AddHit(ActToggleLayout, 0, layoutR);
    }

    // ---- Roblox buttons: Launch Roblox / Download Roblox (Delete Roblox once installed) ----
    {
        auto robloxButton = [&](const RectF& r, Icon icon, const wchar_t* label, float textW, int action) {
            bool hot = Hover(r);
            g.FillRound(r, 7.0f, hot ? Col::ChipHot : Col::Chip);
            g.StrokeRound(r, 7.0f, Col::GlassLineSoft, 1.0f);
            Color ic = hot ? Col::Text : Hex(0xC8C8C8);
            if (icon == Icon::Roblox) ic = hot ? Hex(0x66CCFF) : Hex(0x00A2FF);
            if (textW <= 0.0f) {
                DrawIcon(g, icon, R(Cx(r) - 6.5f, Cy(r) - 6.5f, 13, 13), ic, 1.55f);
            } else {
                DrawIcon(g, icon, R(r.left + 9.0f, Cy(r) - 6.0f, 12, 12), ic, 1.5f);
                g.Text(R(r.left + 26.0f, r.top, textW + 4.0f, H(r)), label, labelSize,
                       hot ? Col::Text : Hex(0xD0D0D0), 500, false, Align::Near, Align::Center);
            }
            AddHit(action, 0, r);
        };
        robloxButton(launchR, robloxRunning ? Icon::X : Icon::Roblox, launchLabel, launchTw,
                     robloxRunning ? ActRobloxClose : ActRobloxLaunch);
        robloxButton(manageR, robloxInstalled ? Icon::Trash : Icon::Download, manageLabel, manageTw,
                     robloxInstalled ? ActRobloxDelete : ActRobloxDownload);
    }

    // ---- overflow "..." button (full command menu) ----
    {
        bool moreHot = Hover(moreR);
        bool moreOpen = openMenu == 9;
        g.FillRound(moreR, 7.0f, moreOpen ? Col::ChipActive : (moreHot ? Col::ChipHot : Col::Chip));
        g.StrokeRound(moreR, 7.0f, Col::GlassLineSoft, 1.0f);
        Color dc = moreHot || moreOpen ? Col::Text : Hex(0xB0B0B0);
        float dy = Cy(moreR);
        g.Circle(Cx(moreR) - 5.0f, dy, 1.5f, dc);
        g.Circle(Cx(moreR), dy, 1.5f, dc);
        g.Circle(Cx(moreR) + 5.0f, dy, 1.5f, dc);
        AddHit(ActTitleMenu, 9, moreR);
    }
}

void App::RenderCrumbBar(Gfx& g) {
    float mainX = EditorMainX(*this);
    float top = Metrics::TitleH + Metrics::TabH;
    float h = Metrics::CrumbH;
    g.FillRect(R(mainX, top, winW - mainX, h), Col::GlassCrumb);
    g.FillRect(R(mainX, top + h - 1.0f, winW - mainX, 1.0f), Col::GlassLineSoft);
    float cy = top + h * 0.5f;

    // ---- right: instance dropdown (same target menu as the top chip) ----
    {
        std::wstring label = InstanceChipText(*this);
        float tw = g.MeasureW(label, 10.5f, 500, false);
        float w = 12.0f + 6.0f + 4.0f + tw + 4.0f + 10.0f + 8.0f;
        RectF r = R(winW - 10.0f - w, top + 2.0f, w, h - 5.0f);
        menuButtonRects[10] = r;
        bool hot = Hover(r);
        bool open = openMenu == 10;
        if (hot || open) g.FillRound(r, 6.0f, Col::Chip);
        g.Circle(r.left + 9.0f, Cy(r), 3.0f, instances.empty() ? Hex(0x5E5E5E) : Col::Success);
        g.Text(R(r.left + 17.0f, r.top, tw + 4.0f, H(r)), label, 10.5f, hot ? Col::Text : Hex(0xBDBDBD), 500, false, Align::Near, Align::Center, true);
        DrawIcon(g, Icon::ChevronDown, R(r.right - 16.0f, Cy(r) - 4.0f, 8, 8), hot ? Col::Text : Hex(0x8A8A8A), 1.4f);
        AddHit(ActInstanceMenu, 0, r);
    }

    // ---- left breadcrumb: Scripts > file ----
    float x = mainX + 14.0f;
    g.Text(R(x, top, 64, h), L"Scripts", 10.5f, Hex(0x7E7E7E), 500, false, Align::Near, Align::Center);
    x += g.MeasureW(L"Scripts", 10.5f, 500, false) + 7.0f;
    DrawIcon(g, Icon::ChevronRight, R(x, cy - 4.5f, 9, 9), Hex(0x555555), 1.4f);
    x += 13.0f;
    std::wstring leaf = showHome ? L"Home" : (ActiveIsScript() ? ActiveTab().title : L"untitled");
    const bool dirty = !showHome && ActiveIsScript() && ActiveTab().dirty;
    const float chipLeft = menuButtonRects[10].left > 0.0f ? menuButtonRects[10].left : winW - 160.0f;
    const float rightLimit = chipLeft - 10.0f;
    float avail = std::max(20.0f, rightLimit - x - (dirty ? 12.0f : 0.0f));
    g.Text(R(x, top, avail, h), leaf, 11.0f, Col::Text, 500, false, Align::Near, Align::Center, true);
    float leafW = std::min(avail, g.MeasureW(leaf, 11.0f, 500, false));
    if (dirty) {
        g.Circle(x + leafW + 8.0f, cy, 2.2f, Hex(0xBDBDBD));
    }
}

// =====================================================================
// Popups (menus, snippets)
// =====================================================================

namespace {
// Graphite sheet shared by menus and dialogs: clean satin gradient, faint top
// highlight and hairline border. Nearly opaque so editor text never ghosts
// through behind it, with no grain/texture noise.
void DrawGlassSheet(Gfx& g, const RectF& r, float radius) {
    g.FillGradient(r, radius,
                   { { 0.0f, Color{ 0.090f, 0.090f, 0.090f, 0.92f } },
                     { 0.55f, Color{ 0.105f, 0.105f, 0.105f, 0.92f } },
                     { 1.0f, Color{ 0.125f, 0.125f, 0.125f, 0.92f } } },
                   D2D1::Point2F(0.0f, r.top), D2D1::Point2F(0.0f, r.bottom));
    g.FillRound(R(r.left + radius + 1.0f, r.top + 1.0f, std::max(0.0f, W(r) - (radius + 1.0f) * 2.0f), 1.0f),
                0.5f, Color{ 1.0f, 1.0f, 1.0f, 0.07f });
    g.StrokeRound(r, radius, Color{ 1.0f, 1.0f, 1.0f, 0.12f }, 1.0f);
}
} // namespace

void App::RenderInstanceMenu(Gfx& g) {
    // Instance target sheet: section header with live target ratio, a segmented
    // All / Selected switch, compact instance rows (status dot, name, mono PID,
    // checkbox) and a refresh action. Anchored under the crumb-bar instance chip.
    constexpr float kWidth = 268.0f, kPad = 6.0f, kHeaderH = 22.0f;
    constexpr float kSegH = 28.0f, kRowH = 32.0f, kSepH = 9.0f, kEmptyH = 44.0f;

    const size_t total = instances.size();
    const size_t shown = std::min(total, static_cast<size_t>(Metrics::MaxInstanceRows));
    const size_t hidden = total - shown;
    const bool hasInstances = total > 0;

    int selectedCount = 0;
    for (const InstanceRecord& inst : instances)
        if (selectedInstances.count(inst.id) != 0) ++selectedCount;
    const int targetCount = targetAll ? static_cast<int>(total) : selectedCount;

    // Vertical layout; the draw pass below advances cy by the same amounts.
    float height = kPad + kHeaderH + 6.0f + kSegH + 8.0f + 1.0f + 3.0f;
    height += hasInstances ? kRowH * static_cast<float>(shown) : kEmptyH;
    if (hidden > 0) height += 20.0f;
    height += kSepH + kRowH + kPad;

    const RectF anchor = menuButtonRects[10];
    const float x = std::clamp(anchor.right - kWidth, 8.0f, winW - kWidth - 8.0f);
    const float y = std::clamp(anchor.bottom + 3.0f, 8.0f, std::max(8.0f, winH - height - 8.0f));
    popupRect = R(x, y, kWidth, height);
    DrawGlassSheet(g, popupRect, 10.0f);

    const float innerX = x + kPad;
    const float innerW = kWidth - kPad * 2.0f;
    float cy = y + kPad;

    // Header: quiet letter-spaced label + live target ratio.
    {
        const RectF head = R(innerX + 4.0f, cy, innerW - 8.0f, kHeaderH);
        g.TextSpaced(R(head.left, head.top, 160.0f, kHeaderH), L"EXECUTION TARGET", 9.5f,
                     Hex(0x868686), 600, 0.11f, Align::Near, Align::Center);
        const std::wstring ratio = std::to_wstring(targetCount) + L"/" + std::to_wstring(total);
        g.Text(head, ratio, 10.0f, hasInstances ? Hex(0xA6A6A6) : Hex(0x5E5E5E), 500, true,
               Align::Far, Align::Center);
        cy += kHeaderH + 6.0f;
    }

    // Segmented mode switch: All instances | Selected only.
    {
        const RectF track = R(innerX, cy, innerW, kSegH);
        g.FillRound(track, 7.0f, Color{ 0.0f, 0.0f, 0.0f, 0.040f });
        g.StrokeRound(track, 7.0f, Col::GlassLine, 1.0f);
        const float segW = (innerW - 6.0f) * 0.5f;
        const float segH = kSegH - 6.0f;
        for (int i = 0; i < 2; ++i) {
            const bool active = (i == 0) ? targetAll : !targetAll;
            const RectF seg = R(innerX + 3.0f + segW * static_cast<float>(i), cy + 3.0f, segW, segH);
            const bool hot = hasInstances && (Hover(seg) || popupSel == i);
            if (active && hasInstances) {
                g.FillRound(seg, 5.0f, Color{ 0.0f, 0.0f, 0.0f, 0.115f });
                g.StrokeRound(seg, 5.0f, Color{ 0.0f, 0.0f, 0.0f, 0.10f }, 1.0f);
            } else if (hot) {
                g.FillRound(seg, 5.0f, Color{ 0.0f, 0.0f, 0.0f, 0.045f });
            }
            const Color tc = !hasInstances ? Hex(0x5C5C5C)
                           : (active ? Hex(0xF0F0F0) : (hot ? Hex(0xE2E2E2) : Hex(0x8E8E8E)));
            g.Text(seg, i == 0 ? L"All instances" : L"Selected only", 11.5f, tc,
                   active ? 600 : 500, false, Align::Center, Align::Center);
            if (hasInstances) AddHit(ActPopupItem, i, seg);
        }
        cy += kSegH + 8.0f;
    }

    g.FillRect(R(innerX + 2.0f, cy, innerW - 4.0f, 1.0f), Col::GlassLineSoft);
    cy += 1.0f + 3.0f;

    if (!hasInstances) {
        const RectF empty = R(innerX + 4.0f, cy, innerW - 8.0f, kEmptyH);
        g.Circle(empty.left + 3.0f, empty.top + 14.0f, 2.6f, Hex(0x5A5A5A));
        g.Text(R(empty.left + 13.0f, empty.top + 4.0f, innerW - 26.0f, 18.0f), L"No active instances",
               12.0f, Hex(0xA0A0A0), 500, false, Align::Near, Align::Center);
        g.Text(R(empty.left + 13.0f, empty.top + 21.0f, innerW - 26.0f, 16.0f),
               L"Inject into Roblox to register a target", 10.5f, Hex(0x6E6E6E), 400, false,
               Align::Near, Align::Center, true);
        cy += kEmptyH;
    } else {
        for (size_t i = 0; i < shown; ++i) {
            const InstanceRecord& inst = instances[i];
            const bool checkedInSelection = selectedInstances.count(inst.id) != 0;
            const bool targeted = targetAll || checkedInSelection;
            const RectF pill = R(innerX, cy + 1.0f, innerW, kRowH - 2.0f);
            const bool hot = Hover(pill) || popupSel == 3 + static_cast<int>(i);
            if (hot) g.FillRound(pill, 6.0f, Color{ 0.0f, 0.0f, 0.0f, 0.065f });

            g.Circle(pill.left + 12.0f, Cy(pill), 2.7f, targeted ? Hex(0xEDEDED) : Hex(0x5C5C5C));

            const std::wstring title = L"Instance #" + std::to_wstring(i + 1);
            const Color tc = hot ? Hex(0xF5F5F5) : (targeted ? Hex(0xE4E4E4) : Hex(0xA6A6A6));
            g.Text(R(pill.left + 22.0f, pill.top, innerW - 22.0f - 96.0f, H(pill)), title, 12.5f,
                   tc, targeted ? 500 : 400, false, Align::Near, Align::Center, true);

            const std::wstring pid = L"PID " + std::to_wstring(inst.pid);
            g.Text(R(pill.right - 114.0f, pill.top, 76.0f, H(pill)), pid, 10.0f,
                   hot ? Hex(0xA8A8A8) : Hex(0x7C7C7C), 400, true, Align::Far, Align::Center);

            // Checkbox: bright fill when ticked in "Selected only"; in "All
            // instances" a muted tick shows implicit inclusion and clicking
            // the row narrows the mode to that single instance.
            const RectF box = R(pill.right - 26.0f, Cy(pill) - 7.0f, 14.0f, 14.0f);
            if (targetAll) {
                g.FillRound(box, 3.5f, Color{ 1.0f, 1.0f, 1.0f, hot ? 0.18f : 0.09f });
                g.StrokeRound(box, 3.5f, Color{ 1.0f, 1.0f, 1.0f, hot ? 0.42f : 0.26f }, 1.2f);
                DrawIcon(g, Icon::Check, R(box.left + 2.5f, box.top + 2.5f, 9.0f, 9.0f),
                         Color{ 0.93f, 0.93f, 0.93f, hot ? 0.90f : 0.55f }, 2.0f);
            } else if (checkedInSelection) {
                g.FillRound(box, 3.5f, Hex(0xEDEDED));
                DrawIcon(g, Icon::Check, R(box.left + 2.5f, box.top + 2.5f, 9.0f, 9.0f), Hex(0x151515), 2.1f);
            } else {
                g.StrokeRound(box, 3.5f, Color{ 1.0f, 1.0f, 1.0f, hot ? 0.36f : 0.22f }, 1.2f);
            }

            AddHit(ActPopupItem, 3 + static_cast<int>(i), pill);
            cy += kRowH;
        }
        if (hidden > 0) {
            const std::wstring more = L"+" + std::to_wstring(hidden) + L" more in registry";
            g.Text(R(innerX + 22.0f, cy, innerW - 30.0f, 20.0f), more, 10.5f, Hex(0x6E6E6E), 400,
                   false, Align::Near, Align::Center);
            cy += 20.0f;
        }
    }

    // Divider + refresh action.
    g.FillRect(R(innerX + 2.0f, cy + kSepH * 0.5f, innerW - 4.0f, 1.0f), Col::GlassLineSoft);
    cy += kSepH;
    {
        const RectF pill = R(innerX, cy + 1.0f, innerW, kRowH - 2.0f);
        const bool hot = Hover(pill) || popupSel == static_cast<int>(popup.size()) - 1;
        if (hot) g.FillRound(pill, 6.0f, Color{ 0.0f, 0.0f, 0.0f, 0.065f });
        DrawIcon(g, Icon::Refresh, R(pill.left + 12.0f, Cy(pill) - 6.0f, 12.0f, 12.0f),
                 hot ? Col::Text : Hex(0x9A9A9A), 1.5f);
        g.Text(R(pill.left + 32.0f, pill.top, innerW - 44.0f, H(pill)), L"Refresh targets", 12.5f,
               hot ? Col::Text : Hex(0xD2D2D2), 400, false, Align::Near, Align::Center);
        AddHit(ActPopupItem, static_cast<int>(popup.size()) - 1, pill);
    }
}

void App::RenderPopups(Gfx& g) {
    if (openMenu == 10 && openMenu < static_cast<int>(menuButtonRects.size()) && !popup.empty()) {
        RenderInstanceMenu(g);
    } else if (openMenu >= 0 && openMenu < static_cast<int>(menuButtonRects.size()) && !popup.empty()) {
        // Classic compact context menu: no headers, no icon spam — just labels,
        // shortcuts, hairline separators and a slim check mark on active rows.
        const float rowH = 30.0f, sepH = 9.0f, pad = 6.0f;
        const float width = (openMenu == 8) ? 208.0f : ((openMenu == 10) ? 252.0f : 238.0f);
        float height = pad * 2.0f;
        for (auto& e : popup) height += e.separator ? sepH : rowH;
        const RectF anchor = menuButtonRects[static_cast<size_t>(openMenu)];
        float x, y;
        const float topStripBottom = Metrics::TitleH + Metrics::TabH;
        if (openMenu == 8) {
            x = anchor.left + W(anchor) * 0.5f - width * 0.5f;
            y = topStripBottom + 3.0f;
        } else if (openMenu == 9) {
            x = anchor.right - width;
            y = topStripBottom + 3.0f;
        } else if (openMenu == 10) {
            x = anchor.right - width;
            y = anchor.bottom + 3.0f;
        } else if (openMenu == 11) {
            x = anchor.left;
            y = topStripBottom + 3.0f;
        } else {
            x = anchor.left;
            y = Metrics::TitleH + 4.0f;
        }
        x = std::clamp(x, 8.0f, std::max(8.0f, winW - width - 8.0f));
        y = std::clamp(y, 8.0f, std::max(8.0f, winH - height - 8.0f));
        popupRect = R(x, y, width, height);
        DrawGlassSheet(g, popupRect, 9.0f);

        float cy = y + pad;
        for (size_t i = 0; i < popup.size(); ++i) {
            const MenuEntry& e = popup[i];
            if (e.separator) {
                g.FillRect(R(x + 10, cy + sepH * 0.5f, width - 20, 1.0f), Col::GlassLineSoft);
                cy += sepH;
                continue;
            }
            RectF r = R(x + 4, cy, width - 8, rowH);
            bool hot = e.enabled && (Hover(r) || static_cast<int>(i) == popupSel);
            if (hot) g.FillRound(r, 5.0f, Color{ 0.0f, 0.0f, 0.0f, 0.085f });
            const float checkReserve = 24.0f;
            const float shortcutReserve = e.shortcut.empty() ? 0.0f : 100.0f;
            Color tc = !e.enabled ? Hex(0x5A5A5A) : (hot ? Hex(0xF5F5F5) : (e.checked ? Hex(0xE8E8E8) : Hex(0xD2D2D2)));
            g.Text(R(x + 13, cy, width - 26.0f - checkReserve - shortcutReserve, rowH), e.label, 13.0f, tc, 400, false, Align::Near, Align::Center, true);
            if (!e.shortcut.empty()) {
                g.Text(R(x + width - 12.0f - checkReserve - 96.0f, cy, 96.0f, rowH), e.shortcut, 11.5f,
                       e.enabled ? Hex(0x7C7C7C) : Hex(0x4A4A4A), 400, false, Align::Far, Align::Center);
            }
            if (e.checked) {
                DrawIcon(g, Icon::Check, R(x + width - 25.0f, cy + (rowH - 12.0f) * 0.5f, 12, 12), Hex(0xF2F2F2), 1.6f);
            }
            if (e.enabled) AddHit(ActPopupItem, static_cast<int>(i), r);
            cy += rowH;
        }
    }

    if (snippetsOpen && !snippets.empty()) {
        float width = 238.0f, rowH = 32.0f, pad = 6.0f;
        float height = pad * 2 + rowH * static_cast<float>(snippets.size()) + 22.0f;
        float x = std::clamp(snippetsButtonRect.right - width, 8.0f, winW - width - 8.0f);
        float y = Metrics::TitleH + Metrics::TabH + 2.0f;
        snippetsRect = R(x, y, width, height);
        DrawGlassSheet(g, snippetsRect, 9.0f);
        g.Text(R(x + 14, y + pad, 120, 20), L"SNIPPETS", 10.0f, Hex(0x7C7C7C), 600, false, Align::Near, Align::Center);
        float cy = y + pad + 22.0f;
        for (size_t i = 0; i < snippets.size(); ++i) {
            RectF r = R(x + 6, cy, width - 12, rowH);
            bool hot = Hover(r);
            if (hot) g.FillRound(r, 6.0f, Color{ 0.0f, 0.0f, 0.0f, 0.085f });
            DrawIcon(g, Icon::Sparkles, R(r.left + 10, Cy(r) - 6, 12, 12), hot ? Col::Text : Hex(0x9A9A9A), 1.5f);
            g.Text(R(r.left + 30, r.top, width - 48, rowH), snippets[i].name, 13.0f, hot ? Col::Text : Hex(0xC8C8C8), 400, false, Align::Near, Align::Center, true);
            AddHit(ActSnippetItem, static_cast<int>(i), r);
            cy += rowH;
        }
    }
}

// =====================================================================
// Toast
// =====================================================================

void App::RenderToast(Gfx& g) {
    if (toastText.empty()) return;
    uint64_t now = GetTickCount64();
    if (now >= toastUntil) { toastText.clear(); return; }
    float alpha = 1.0f;
    if (toastUntil - now < 350) alpha = static_cast<float>(toastUntil - now) / 350.0f;
    // Slide in from the left over the first 200ms (Toast lives 3200ms).
    const uint64_t remainingMs = toastUntil - now;
    const uint64_t age = remainingMs < 3200 ? 3200 - remainingMs : 0;
    const float slideT = age >= 200 ? 1.0f : static_cast<float>(age) / 200.0f;
    const float ease = 1.0f - (1.0f - slideT) * (1.0f - slideT) * (1.0f - slideT);
    const float maxToastW = std::max(180.0f, std::min(480.0f, winW - 28.0f));
    const float maxTextW = maxToastW - 36.0f;
    std::vector<std::wstring> lines;
    std::wstring remaining = toastText;
    while (!remaining.empty() && lines.size() < 4) {
        if (g.MeasureW(remaining, 12.5f, 500, false) <= maxTextW) {
            lines.push_back(remaining);
            remaining.clear();
            break;
        }
        size_t cut = remaining.size();
        while (cut > 1 && g.MeasureW(remaining.substr(0, cut), 12.5f, 500, false) > maxTextW) --cut;
        size_t space = remaining.rfind(L' ', cut);
        if (space != std::wstring::npos && space > 0) cut = space;
        if (cut == 0) cut = 1;
        lines.push_back(remaining.substr(0, cut));
        size_t next = cut;
        while (next < remaining.size() && remaining[next] == L' ') ++next;
        remaining = remaining.substr(next);
    }
    if (!remaining.empty() && !lines.empty()) {
        std::wstring& last = lines.back();
        while (!last.empty() && g.MeasureW(last + L"\u2026", 12.5f, 500, false) > maxTextW) last.pop_back();
        last += L"\u2026";
    }
    float maxLineW = 0.0f;
    for (const auto& line : lines) maxLineW = std::max(maxLineW, g.MeasureW(line, 12.5f, 500, false));
    float w = std::min(maxToastW, maxLineW + 44.0f);
    const float lineH = 17.0f;
    float h = std::max(36.0f, static_cast<float>(lines.size()) * lineH + 18.0f);
    float x = 14.0f - (1.0f - ease) * 22.0f;
    float y = EditorBottom(*this) - h - 16.0f;
    g.FillRound(R(x, y, w, h), 8.0f, Alpha(Col::GlassPopup, 0.86f * alpha));
    g.StrokeRound(R(x, y, w, h), 8.0f, Color{ 1.0f, 1.0f, 1.0f, 0.12f * alpha }, 1.0f);
    g.FillRound(R(x + 10, y + 8, 3, h - 16.0f), 1.5f, Color{ 0.949f, 0.949f, 0.949f, alpha });
    float ly = y + (h - static_cast<float>(lines.size()) * lineH) * 0.5f;
    for (const auto& line : lines) {
        g.Text(R(x + 20, ly, w - 30, lineH), line, 12.5f, Color{ 0.949f, 0.949f, 0.949f, alpha }, 500, false, Align::Near, Align::Center);
        ly += lineH;
    }
}

// =====================================================================
// Output console (Loader)
// =====================================================================

void App::RenderConsole(Gfx& g) {
    if (!showConsole || page != Page::Editor) return;
    float mainX = EditorMainX(*this);
    float bottom = AppBottom(*this);
    float h = ConsoleH(*this);
    if (h <= 0.0f) return;
    RectF panel = R(mainX, bottom - h, winW - mainX, h);
    consoleArea = panel;
    const float headerH = 34.0f;

    g.FillRect(panel, Col::GlassPanel);
    g.FillRect(R(panel.left, panel.top, W(panel), 1.0f), Col::GlassLine);

    // ---- header: TERMINALS + count + instance pills left; Follow / Filter / Trash right ----
    {
        float hy = panel.top;
        g.TextSpaced(R(panel.left + 14, hy, 84, headerH), L"TERMINALS", 10.0f, Hex(0x9A9A9A), 600, 0.09f, Align::Near, Align::Center);
        std::wstring count = std::to_wstring(logView.size());
        float cw = g.MeasureW(count, 10.0f, 500, false);
        g.Text(R(panel.left + 100, hy, cw + 8, headerH), count, 10.0f, Hex(0x5E5E5E), 500, false, Align::Near, Align::Center);

        // right cluster: copy icon, trash icon, filter box, Follow
        RectF clearR = R(panel.right - 10.0f - 24.0f, hy + (headerH - 24.0f) * 0.5f, 24, 24);
        RectF copyR = R(clearR.left - 4.0f - 24.0f, hy + (headerH - 24.0f) * 0.5f, 24, 24);
        float filterW = std::clamp(W(panel) * 0.20f, 110.0f, 190.0f);
        RectF filterR = R(copyR.left - 8.0f - filterW, hy + (headerH - 22.0f) * 0.5f, filterW, 22);
        std::wstring followLabel = L"Follow";
        float followTw = g.MeasureW(followLabel, 11.0f, 500, false);
        float followW = 10.0f + 8.0f + 6.0f + followTw + 10.0f;
        RectF followR = R(filterR.left - 6.0f - followW, hy + (headerH - 22.0f) * 0.5f, followW, 22);

        bool fHot = Hover(followR);
        if (fHot) g.FillRound(followR, 6.0f, Col::ChipHot);
        g.Circle(followR.left + 14.0f, Cy(followR), 3.2f, autoScrollLog ? Col::Success : Hex(0x5C5C5C));
        g.Text(R(followR.left + 24.0f, followR.top, followTw + 4.0f, H(followR)), followLabel, 11.0f,
               autoScrollLog ? Col::Text : Hex(0x8A8A8A), 500, false, Align::Near, Align::Center);
        AddHit(ActLoaderFollow, 0, followR);

        bool cf = focus == Focus::ConsoleFilter;
        bool ch = Hover(filterR);
        g.FillRound(filterR, 7.0f, cf ? Color{ 0.0f, 0.0f, 0.0f, 0.075f } : (ch ? Col::ChipHot : Col::Chip));
        g.StrokeRound(filterR, 7.0f, cf ? Hex(0x464646) : Col::GlassLineSoft, 1.0f);
        DrawIcon(g, Icon::Search, R(filterR.left + 8.0f, Cy(filterR) - 5.0f, 10, 10), cf ? Hex(0xC8C8C8) : Hex(0x7C7C7C), 1.4f);
        {
            float tx = filterR.left + 23.0f;
            float maxW = W(filterR) - 30.0f;
            if (consoleFilter.empty()) {
                g.Text(R(tx, filterR.top, maxW, H(filterR)), L"Filter", 10.5f, Hex(0x6A6A6A), 400, false, Align::Near, Align::Center);
                if (cf) {
                    uint64_t now = GetTickCount64();
                    if (((now - caretResetTick) % 1060) < 560) g.FillRect(R(tx, Cy(filterR) - 6.5f, 1.3f, 13), Col::Text);
                }
            } else {
                g.Text(R(tx, filterR.top, maxW, H(filterR)), consoleFilter, 10.5f, Col::Text, 400, false, Align::Near, Align::Center, true);
                if (cf) {
                    float tw = g.MeasureW(consoleFilter, 10.5f, 400, false);
                    uint64_t now = GetTickCount64();
                    if (((now - caretResetTick) % 1060) < 560 && tw < maxW - 4) g.FillRect(R(tx + tw + 1, Cy(filterR) - 6.5f, 1.3f, 13), Col::Text);
                }
            }
        }
        AddHit(ActConsoleSearch, 0, filterR);
        iBeamRects.push_back(filterR);

        bool cpHot = Hover(copyR);
        if (cpHot) g.FillRound(copyR, 6.0f, Col::ChipHot);
        DrawIcon(g, Icon::Copy, R(Cx(copyR) - 5.5f, Cy(copyR) - 5.5f, 11, 11), cpHot ? Col::Text : Hex(0x8A8A8A), 1.5f);
        AddHit(ActCopyOutput, 0, copyR);

        bool cHot = Hover(clearR);
        if (cHot) g.FillRound(clearR, 6.0f, Col::ChipHot);
        DrawIcon(g, Icon::Trash, R(Cx(clearR) - 5.5f, Cy(clearR) - 5.5f, 11, 11), cHot ? Col::Text : Hex(0x8A8A8A), 1.5f);
        AddHit(ActClearOutput, 0, clearR);

        // instance pills (execution target chips, same toggle as the sidebar)
        float px = panel.left + 122.0f;
        const size_t pillCount = std::min<size_t>(instances.size(), 3);
        for (size_t i = 0; i < pillCount; ++i) {
            std::wstring label = L"Instance #" + std::to_wstring(i + 1);
            float tw = g.MeasureW(label, 10.5f, 500, false);
            float pw = tw + 20.0f;
            if (px + pw > followR.left - 8.0f) break;
            RectF pr = R(px, hy + (headerH - 20.0f) * 0.5f, pw, 20);
            bool activePill = targetAll || selectedInstances.count(instances[i].id) != 0;
            bool pHot = Hover(pr);
            g.FillRound(pr, 10.0f, activePill ? Col::ChipActive : (pHot ? Col::ChipHot : Col::Chip));
            g.StrokeRound(pr, 10.0f, activePill ? Col::GlassLine : Col::GlassLineSoft, 1.0f);
            g.Text(pr, label, 10.5f, activePill ? Col::Text : Hex(0x9A9A9A), 500, false, Align::Center, Align::Center);
            AddHit(ActLoaderInstance, static_cast<int>(i), pr);
            px += pw + 6.0f;
        }
    }

    RectF area = R(panel.left + 1, panel.top + headerH + 1, W(panel) - 2, h - headerH - 2);
    g.PushClip(area);

    const float fs = 11.5f;
    const float lineH = 17.0f;
    const float leftPad = 14.0f;
    const float rightPad = 20.0f;
    const float charW = g.CharW(fs - 0.5f, true);
    const float timeW = charW * 12.0f;
    const float gap1 = 10.0f;
    const float tagW = charW * 4.0f;
    const float gap2 = 10.0f;
    const float textX = area.left + leftPad + timeW + gap1 + tagW + gap2;
    const float textW = std::max(80.0f, area.right - rightPad - textX);

    struct ConsoleLine {
        size_t entry = 0;
        int start = 0;
        int count = 0;
        bool first = false;
    };
    // Case-insensitive substring filter applied before wrapping, so wrapped
    // line offsets stay valid for the visible subset (`shown` maps back to
    // logView for timestamps and level tags).
    std::wstring needle;
    needle.reserve(consoleFilter.size());
    for (wchar_t c : consoleFilter) needle.push_back(static_cast<wchar_t>(std::towlower(c)));
    auto matchesFilter = [&](const std::wstring& text) {
        if (needle.empty()) return true;
        if (text.size() < needle.size()) return false;
        for (size_t i = 0; i + needle.size() <= text.size(); ++i) {
            size_t j = 0;
            while (j < needle.size() && static_cast<wchar_t>(std::towlower(text[i + j])) == needle[j]) ++j;
            if (j == needle.size()) return true;
        }
        return false;
    };
    std::vector<size_t> shown;
    std::vector<std::wstring> entryTexts;
    std::vector<ConsoleLine> lines;
    shown.reserve(logView.size());
    entryTexts.reserve(logView.size());
    lines.reserve(logView.size() * 2);

    for (size_t i = 0; i < logView.size(); ++i) {
        std::wstring w = WideFromUtf8(logView[i].text);
        for (wchar_t& c : w) {
            if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        }
        if (!matchesFilter(w)) continue;
        shown.push_back(i);
        entryTexts.push_back(std::move(w));
        const size_t ei = entryTexts.size() - 1;
        const std::wstring& s = entryTexts[ei];
        const int n = static_cast<int>(s.size());
        if (n == 0) {
            lines.push_back(ConsoleLine{ ei, 0, 0, true });
            continue;
        }
        int pos = 0;
        while (pos < n) {
            int lo = 1, hi = n - pos, best = 1;
            while (lo <= hi) {
                int mid = lo + (hi - lo) / 2;
                float wmid = g.MeasureW(std::wstring_view(s).substr(static_cast<size_t>(pos), static_cast<size_t>(mid)),
                                        fs, 400, true);
                if (wmid <= textW) { best = mid; lo = mid + 1; }
                else hi = mid - 1;
            }
            int take = best;
            if (pos + take < n) {
                int space = -1;
                for (int k = pos + take - 1; k > pos; --k) {
                    if (s[static_cast<size_t>(k)] == L' ') { space = k; break; }
                }
                if (space > pos) take = space - pos + 1;
            }
            lines.push_back(ConsoleLine{ ei, pos, take, pos == 0 });
            pos += take;
        }
    }

    const float totalH = static_cast<float>(lines.size()) * lineH;
    const float viewH = H(area);
    consoleMaxScroll = std::max(0.0f, totalH - viewH);
    if (autoScrollLog) consoleScroll = 0.0f;
    consoleScroll = std::clamp(consoleScroll, 0.0f, consoleMaxScroll);
    const float off = consoleMaxScroll - consoleScroll; // px from top of content

    auto tagText = [](LogLevel lv) -> const wchar_t* {
        switch (lv) {
        case LogLevel::Success: return L" OK ";
        case LogLevel::Warn:    return L"WARN";
        case LogLevel::Error:   return L" ERR";
        case LogLevel::Info:
        default:                return L"INFO";
        }
    };
    auto tagColor = [](LogLevel lv) -> Color {
        switch (lv) {
        case LogLevel::Success: return Hex(0xE6E6E6);
        case LogLevel::Warn:    return Hex(0xB8B8B8);
        case LogLevel::Error:   return Hex(0xFFFFFF);
        case LogLevel::Info:
        default:                return Hex(0x8A8A8A);
        }
    };
    auto bodyColor = [](LogLevel lv) -> Color {
        switch (lv) {
        case LogLevel::Success: return Hex(0xDCDCDC);
        case LogLevel::Warn:    return Hex(0xC2C2C2);
        case LogLevel::Error:   return Hex(0xF0F0F0);
        case LogLevel::Info:
        default:                return Hex(0xC9C9C9);
        }
    };

    if (lines.empty()) {
        const wchar_t* emptyMsg = logView.empty()
            ? L"No output yet. Inject Module.dll or run a script with Ctrl+Enter."
            : L"No output matches the filter.";
        g.Text(R(area.left + 14, area.top, W(area) - 28, viewH), emptyMsg, 12.0f, Hex(0x5E5E5E), 400, false,
               Align::Near, Align::Center);
    } else {
        int first = std::max(0, static_cast<int>(off / lineH));
        float baseY = area.top - (off - static_cast<float>(first) * lineH);
        for (int i = first; i < static_cast<int>(lines.size()); ++i) {
            float ly = baseY + static_cast<float>(i - first) * lineH;
            if (ly >= area.bottom) break;
            if (ly + lineH <= area.top) continue;
            const ConsoleLine& cl = lines[static_cast<size_t>(i)];
            const LogEntry& e = logView[shown[cl.entry]];
            if (cl.first) {
                g.Text(R(area.left + leftPad, ly, timeW, lineH), WideFromUtf8(e.time), fs - 0.5f, Hex(0x5A5A5A), 400, true,
                       Align::Near, Align::Center);
                g.Text(R(area.left + leftPad + timeW + gap1, ly, tagW + 2.0f, lineH), tagText(e.level), fs - 0.5f,
                       tagColor(e.level), 700, true, Align::Near, Align::Center);
            }
            if (cl.count > 0) {
                std::wstring_view sv(entryTexts[cl.entry].data() + cl.start, static_cast<size_t>(cl.count));
                g.Text(R(textX, ly, textW + 6.0f, lineH), sv, fs, bodyColor(e.level), 400, true, Align::Near, Align::Center);
            }
        }
    }

    if (consoleMaxScroll > 0.0f) {
        float trackTop = area.top + 4.0f;
        float trackH = std::max(8.0f, viewH - 8.0f);
        float thumbH = std::max(24.0f, trackH * viewH / std::max(1.0f, totalH));
        float frac = off / std::max(1.0f, consoleMaxScroll);
        float ty = trackTop + (trackH - thumbH) * frac;
        g.FillRound(R(area.right - 7.0f, ty, 3.5f, thumbH), 1.75f, Color{ 0.0f, 0.0f, 0.0f, 0.14f });
    }
    g.PopClip();
}

// =====================================================================
// Unsaved-changes confirmation modal
// =====================================================================

void App::RenderConfirmModal(Gfx& g) {
    if (confirmKind == ConfirmKind::None) return;
    g.FillRect(R(0, 0, winW, winH), Color{ 0.0f, 0.0f, 0.0f, 0.42f });

    std::wstring title = L"Unsaved changes";
    std::wstring message;
    int dirtyCount = 0;
    for (const Tab& t : tabs) if (t.kind == TabKind::Script && t.dirty) ++dirtyCount;
    const std::wstring activeName = ActiveIsScript() ? ActiveTab().title : L"Script";

    switch (confirmKind) {
    case ConfirmKind::OpenFile:
        message = L"\"" + activeName + L"\" has changes that are not on disk yet. Save before opening another script?";
        break;
    case ConfirmKind::ClearScript:
        message = L"\"" + activeName + L"\" has changes that are not on disk yet. Save before clearing the editor?";
        break;
    case ConfirmKind::CloseTab: {
        std::wstring name = activeName;
        if (confirmArg >= 0 && confirmArg < static_cast<int>(tabs.size())) name = tabs[static_cast<size_t>(confirmArg)].title;
        title = L"Close unsaved tab?";
        message = L"\"" + name + L"\" has changes that are not on disk yet. Save before closing this tab?";
        break;
    }
    case ConfirmKind::CloseAll:
        title = L"Close unsaved tabs?";
        message = L"Scripts have changes that are not on disk yet. Save " + std::to_wstring(dirtyCount) +
                  (dirtyCount == 1 ? L" script" : L" scripts") + L" before closing all tabs?";
        break;
    case ConfirmKind::CloseApp:
        title = L"Quit with unsaved changes?";
        message = L"Scripts have changes that are not on disk yet. Save " + std::to_wstring(dirtyCount) +
                  (dirtyCount == 1 ? L" script" : L" scripts") + L" before closing Aurion V1 Loader?";
        break;
    default:
        return;
    }

    const float dlgW = 478.0f;
    const float dlgH = 192.0f;
    float dx = std::round((winW - dlgW) * 0.5f);
    float dy = std::round((winH - dlgH) * 0.5f);
    dy = std::clamp(dy, Metrics::TitleH + 20.0f, std::max(Metrics::TitleH + 20.0f, winH - dlgH - 30.0f));
    RectF dlg = R(dx, dy, dlgW, dlgH);

    DrawGlassSheet(g, dlg, 12.0f);

    DrawIcon(g, Icon::Save, R(dlg.left + 22, dlg.top + 21, 16, 16), Hex(0xDADADA), 1.6f);
    g.Text(R(dlg.left + 46, dlg.top + 14, dlgW - 68, 30), title, 15.0f, Col::Text, 600, false, Align::Near, Align::Center);

    // Word-wrap the body by hand (Gfx::Text formats are single-line).
    {
        const float bodyW = dlgW - 46.0f;
        const float lineH = 19.0f;
        float ly = dlg.top + 54.0f;
        std::wstring line;
        size_t i = 0;
        while (i < message.size()) {
            size_t next = message.find(L' ', i);
            std::wstring word = message.substr(i, next == std::wstring::npos ? std::wstring::npos : next - i);
            std::wstring candidate = line.empty() ? word : line + L" " + word;
            if (!line.empty() && g.MeasureW(candidate, 12.5f, 400, false) > bodyW) {
                g.Text(R(dlg.left + 23, ly, bodyW + 4.0f, lineH + 2.0f), line, 12.5f, Hex(0xBEBEBE), 400, false, Align::Near, Align::Center);
                ly += lineH;
                line = word;
            } else {
                line = std::move(candidate);
            }
            i = next == std::wstring::npos ? message.size() : next + 1;
        }
        if (!line.empty())
            g.Text(R(dlg.left + 23, ly, bodyW + 4.0f, lineH + 2.0f), line, 12.5f, Hex(0xBEBEBE), 400, false, Align::Near, Align::Center);
    }

    const float btnH = 32.0f;
    const float by = dlg.bottom - btnH - 18.0f;
    RectF cancel = R(dlg.left + 22, by, 86, btnH);
    RectF discard = R(cancel.right + 8, by, 86, btnH);
    RectF save = R(dlg.right - 22 - 104, by, 104, btnH);

    auto button = [&](const RectF& r, const wchar_t* label, int action, bool primary) {
        bool hot = Hover(r);
        if (primary) {
            g.FillRound(r, 8.0f, hot ? Hex(0xFFFFFF) : Hex(0xF2F2F2));
            g.Text(r, label, 12.5f, Hex(0x121212), 600, false, Align::Center, Align::Center);
        } else {
            g.FillRound(r, 8.0f, hot ? Hex(0x2A2A2A) : Hex(0x202020));
            g.StrokeRound(r, 8.0f, hot ? Hex(0x4A4A4A) : Hex(0x333333), 1.0f);
            g.Text(r, label, 12.5f, hot ? Col::Text : Hex(0xD0D0D0), 500, false, Align::Center, Align::Center);
        }
        AddHit(action, 0, r);
    };
    button(cancel, L"Cancel", ActConfirmCancel, false);
    button(discard, L"Discard", ActConfirmDiscard, false);
    button(save, L"Save", ActConfirmSave, true);
}

// =====================================================================
// Startup notice: join Discord
// =====================================================================

void App::RenderStartupPopup(Gfx& g) {
    if (!startupPopup) return;
    g.FillRect(R(0, 0, winW, winH), Color{ 0, 0, 0, 0.26f });

    const float dlgW = 420.0f;
    const float dlgH = 192.0f;
    float dx = std::round((winW - dlgW) * 0.5f);
    float dy = std::round((winH - dlgH) * 0.5f);
    dy = std::clamp(dy, Metrics::TitleH + 20.0f, std::max(Metrics::TitleH + 20.0f, winH - dlgH - 30.0f));
    RectF dlg = R(dx, dy, dlgW, dlgH);

    DrawGlassSheet(g, dlg, 12.0f);

    // Header: icon tile + title + subtitle
    RectF tile = R(dlg.left + 20, dlg.top + 20, 38, 38);
    g.FillRound(tile, 9.0f, Col::Chip);
    g.StrokeRound(tile, 9.0f, Col::GlassLine, 1.0f);
    DrawIcon(g, Icon::Discord, R(tile.left + 10, tile.top + 10, 18, 18), Hex(0xE6E6E6), 1.6f);
    g.Text(R(tile.right + 12, dlg.top + 20, dlgW - 82, 20), L"Join the Discord", 15.0f, Col::Text, 600, false,
           Align::Near, Align::Center);
    g.Text(R(tile.right + 12, dlg.top + 39, dlgW - 82, 18), L"Changelogs, support and early builds.", 12.0f,
           Hex(0x8E8E8E), 400, false, Align::Near, Align::Center, true);

    // Invite row: link on the left, Copy chip on the right
    RectF linkR = R(dlg.left + 20, dlg.top + 76, dlgW - 40, 44);
    g.FillRound(linkR, 9.0f, Color{ 0.0f, 0.0f, 0.0f, 0.040f });
    g.StrokeRound(linkR, 9.0f, Col::GlassLine, 1.0f);
    RectF copyR = R(linkR.right - 12 - 66, Cy(linkR) - 13, 66, 26);
    g.Text(R(linkR.left + 14, linkR.top, W(linkR) - 100, H(linkR)), L"discord.gg/zuTG58vUP6", 13.5f, Col::Text, 500, false,
           Align::Near, Align::Center, true);
    const bool copied = GetTickCount64() < startupCopiedUntil;
    const bool copyHot = Hover(copyR);
    g.FillRound(copyR, 6.0f, copyHot ? Col::ChipHot : Col::Chip);
    g.StrokeRound(copyR, 6.0f, Col::GlassLine, 1.0f);
    g.Text(copyR, copied ? L"Copied" : L"Copy", 11.5f, copied ? Col::Text : Hex(0xD2D2D2), 500, false, Align::Center, Align::Center);
    AddHit(ActStartupCopy, 0, copyR);

    // Footer: Later (ghost) + Join Discord (primary)
    const float btnH = 34.0f;
    const float by = dlg.bottom - btnH - 20.0f;
    RectF laterR = R(dlg.right - 20 - 134 - 8 - 70, by, 70, btnH);
    RectF joinR = R(dlg.right - 20 - 134, by, 134, btnH);
    bool laterHot = Hover(laterR);
    g.FillRound(laterR, 8.0f, laterHot ? Col::Chip : Color{ 0.0f, 0.0f, 0.0f, 0.028f });
    g.StrokeRound(laterR, 8.0f, laterHot ? Hex(0x444444) : Hex(0x2E2E2E), 1.0f);
    g.Text(laterR, L"Later", 12.5f, laterHot ? Col::Text : Hex(0xC8C8C8), 500, false, Align::Center, Align::Center);
    AddHit(ActStartupOk, 0, laterR);

    bool joinHot = Hover(joinR);
    g.FillRound(joinR, 8.0f, joinHot ? Hex(0xFFFFFF) : Hex(0xF2F2F2));
    g.Text(joinR, L"Join Discord", 12.5f, Hex(0x121212), 600, false, Align::Center, Align::Center);
    AddHit(ActStartupJoin, 0, joinR);
}
