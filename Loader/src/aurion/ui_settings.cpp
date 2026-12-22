#include "app.h"
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>

namespace {

RectF ClipTo(const RectF& r, const RectF& bounds) {
    return RectF{ std::max(r.left, bounds.left), std::max(r.top, bounds.top),
                  std::min(r.right, bounds.right), std::min(r.bottom, bounds.bottom) };
}

void DrawToggleCtl(Gfx& g, const RectF& r, bool on, bool hot) {
    float rad = H(r) * 0.5f;
    g.FillRound(r, rad, on ? (hot ? Hex(0xFFFFFF) : Col::Text) : (hot ? Hex(0x2C2C2C) : Hex(0x232323)));
    float kr = rad - 3.0f;
    float kx = on ? r.right - rad : r.left + rad;
    g.Circle(kx, Cy(r), kr, on ? Hex(0x121212) : (hot ? Hex(0x9A9A9A) : Hex(0x7C7C7C)));
}

void DrawSearchFieldLocal(Gfx& g, const std::wstring& text, const std::wstring& placeholder, const RectF& r,
                          bool focused, float fontSize, uint64_t resetTick) {
    g.FillRound(r, 10.0f, Hex(0x1A1A1A));
    g.StrokeRound(r, 10.0f, focused ? Hex(0x3D3D3D) : Hex(0x262626), 1.0f);
    DrawIcon(g, Icon::Search, R(r.left + 12, Cy(r) - 7, 14, 14), Hex(0x7C7C7C), 1.5f);
    float tx = r.left + 34.0f;
    float maxW = W(r) - 46.0f;
    if (text.empty()) {
        g.Text(R(tx, r.top, maxW, H(r)), placeholder, fontSize, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center, true);
    } else {
        g.Text(R(tx, r.top, maxW, H(r)), text, fontSize, Col::Text, 400, false, Align::Near, Align::Center, true);
    }
    if (focused) {
        float tw = text.empty() ? 0.0f : g.MeasureW(text, fontSize, 400, false);
        if (tw < maxW) {
            uint64_t now = GetTickCount64();
            if (((now - resetTick) % 1060) < 560) g.FillRect(R(tx + tw + 1.0f, Cy(r) - 8.0f, 1.4f, 16.0f), Col::Text);
        }
    }
}

void DrawScrollbar(Gfx& g, float trackTop, float trackH, float viewH, float contentH, float scroll, float maxScroll) {
    if (maxScroll <= 1.0f || contentH <= 1.0f) return;
    float thumb = std::max(36.0f, trackH * std::clamp(viewH / contentH, 0.08f, 1.0f));
    float ty = trackTop + (trackH - thumb) * (scroll / maxScroll);
    g.FillRound(R(g.Width() - 8.0f, ty, 4.0f, thumb), 2.0f, Color{ 0.0f, 0.0f, 0.0f, 0.12f });
}

} // namespace

// =====================================================================
// Settings
// =====================================================================

void App::RenderSettings(Gfx& g) {
    float left = AppLeft(*this);
    float top = Metrics::TitleH;
    float bottom = AppBottom(*this);
    float sideW = 252.0f;
    float sideR = left + sideW;

    g.FillRect(R(sideR - 1.0f, top, 1.0f, bottom - top), Col::Line);

    // ---- sidebar ----
    g.Text(R(left + 16, top + 14, 220, 32), L"Settings", 22.0f, Col::Text, 700, false, Align::Near, Align::Center);

    RectF sSearch = R(left + 16, top + 60, 224, 32);
    bool sf = focus == Focus::SettingsSearch;
    g.FillRound(sSearch, 10.0f, Hex(0x1A1A1A));
    g.StrokeRound(sSearch, 10.0f, sf ? Hex(0x3D3D3D) : Hex(0x262626), 1.0f);
    DrawIcon(g, Icon::Search, R(sSearch.left + 11, Cy(sSearch) - 6, 13, 13), Hex(0x7C7C7C), 1.5f);
    {
        float tx = sSearch.left + 32.0f;
        float maxW = W(sSearch) - 44.0f;
        if (settingsSearch.empty()) {
            g.Text(R(tx, sSearch.top, maxW, 32), L"Search settings", 12.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
            if (sf) {
                uint64_t now = GetTickCount64();
                if (((now - caretResetTick) % 1060) < 560) g.FillRect(R(tx, Cy(sSearch) - 8, 1.4f, 16), Col::Text);
            }
        } else {
            g.Text(R(tx, sSearch.top, maxW, 32), settingsSearch, 12.0f, Col::Text, 400, false, Align::Near, Align::Center, true);
            if (sf) {
                float tw = g.MeasureW(settingsSearch, 12.0f, 400, false);
                uint64_t now = GetTickCount64();
                if (((now - caretResetTick) % 1060) < 560 && tw < maxW - 4) g.FillRect(R(tx + tw + 1, Cy(sSearch) - 8, 1.4f, 16), Col::Text);
            }
        }
    }
    AddHit(ActSettingsSearch, 0, sSearch);
    iBeamRects.push_back(sSearch);

    float catY = top + 110.0f;
    for (size_t i = 0; i < categories.size(); ++i) {
        const SetCategory& c = categories[i];
        RectF r = R(left + 8, catY + static_cast<float>(i) * 36.0f, sideW - 18, 36);
        bool active = settingsCategory == c.name;
        bool hot = Hover(r);
        if (active) g.FillRound(r, 8.0f, Hex(0x1A1A1A));
        else if (hot) g.FillRound(r, 8.0f, Color{ 0.0f, 0.0f, 0.0f, 0.03f });
        Color ic = active ? Col::Text : Hex(0x8A8A8A);
        DrawIcon(g, c.icon, R(r.left + 14, Cy(r) - 7, 14, 14), ic, 1.6f);
        g.Text(R(r.left + 40, r.top, 170, 36), c.name, 13.0f, active ? Col::Text : (hot ? Hex(0xD0D0D0) : Hex(0x9E9E9E)), active ? 500 : 400, false, Align::Near, Align::Center);
        AddHit(ActSettingsCategory, static_cast<int>(i), r);
    }

    RectF resetR = R(left + 10, bottom - 48.0f, 234, 32);
    bool resetHot = Hover(resetR);
    g.FillRound(resetR, 9.0f, resetHot ? Hex(0x1B1B1B) : Color{ 0.0f, 0.0f, 0.0f, 0.015f });
    g.StrokeRound(resetR, 9.0f, resetHot ? Hex(0x383838) : Hex(0x262626), 1.0f);
    DrawIcon(g, Icon::Refresh, R(resetR.left + 18, Cy(resetR) - 6, 12, 12), resetHot ? Col::Text : Hex(0x9A9A9A), 1.5f);
    g.Text(R(resetR.left + 36, resetR.top, 180, 32), L"Reset preferences", 12.5f, resetHot ? Col::Text : Hex(0xBDBDBD), 400, false, Align::Center, Align::Center);
    AddHit(ActSettingsReset, 0, resetR);

    // ---- content column ----
    float cx = sideR + 62.0f;
    float contentRight = winW - 60.0f;
    float contentW = std::max(360.0f, contentRight - cx);

    // Row renderer shared by normal categories and Appearance sub-tabs.
    auto drawRows = [&](float rowsStartY) {
        float viewTop = rowsStartY - 14.0f;
        RectF view = R(cx - 8.0f, viewTop, contentW + 16.0f, bottom - viewTop);
        int count = static_cast<int>(settingsRows.size());
        float contentH = static_cast<float>(count) * 80.0f + 16.0f;
        settingsMaxScroll = std::max(0.0f, contentH - H(view) + 4.0f);
        settingsScroll = std::clamp(settingsScroll, 0.0f, settingsMaxScroll);

        g.PushClip(view);
        if (count == 0) {
            std::wstring msg = settingsSearch.empty() ? L"No settings on this page." : (L"No settings found for \"" + settingsSearch + L"\".");
            g.Text(R(cx, viewTop + 28, contentW, 24), msg, 13.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
        }
        float rightEdge = cx + contentW - 4.0f;
        for (int i = 0; i < count; ++i) {
            float rowTop = rowsStartY - settingsScroll + i * 80.0f;
            if (rowTop + 80.0f < viewTop || rowTop > bottom) continue;
            const SetRow& row = settingsRows[static_cast<size_t>(i)];
            float rowCy = rowTop + 40.0f;

            // separator
            g.FillRect(R(cx, rowTop + 79.0f, contentW - 8.0f, 1.0f), Col::Line);

            g.Text(R(cx, rowTop + 20.0f, contentW - 240, 22), row.label, 13.5f, Col::Text, 600, false, Align::Near, Align::Center, true);
            g.Text(R(cx, rowTop + 43.0f, contentW - 230, 18), row.desc, 12.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center, true);

            switch (row.type) {
            case SetType::Toggle: {
                RectF tr = R(rightEdge - 34, rowCy - 10, 34, 20);
                RectF hr = ClipTo(R(tr.left - 6, tr.top - 6, W(tr) + 12, H(tr) + 12), view);
                bool hot = InRect(hr, mx, my);
                DrawToggleCtl(g, tr, IsOn(row.id), hot);
                if (hr.right > hr.left && hr.bottom > hr.top) AddHit(ActSetToggle, i, hr);
                break;
            }
            case SetType::Slider: {
                int val = Num(row.id);
                std::wstring vt = ValueText(row);
                float vw = g.MeasureW(vt, 12.0f, 400, false);
                float trackW = 100.0f;
                float labelW = std::clamp(vw + 18.0f, 56.0f, 96.0f);
                RectF track = R(rightEdge - labelW - trackW, rowCy - 1.5f, trackW, 3.0f);
                sliderTracks[row.id] = track;
                float frac = row.maxV > row.minV ? static_cast<float>(val - row.minV) / static_cast<float>(row.maxV - row.minV) : 0.0f;
                frac = std::clamp(frac, 0.0f, 1.0f);
                g.FillRound(track, 1.5f, Hex(0x2E2E2E));
                g.FillRound(R(track.left, track.top, std::max(2.0f, trackW * frac), 3.0f), 1.5f, Col::Text);
                float kx = track.left + trackW * frac;
                g.Circle(kx, rowCy, 6.0f, Col::Text);
                g.Text(R(rightEdge - labelW, rowTop + 28, labelW, 24), vt, 12.0f, Hex(0x8A8A8A), 400, false, Align::Far, Align::Center);
                RectF shr = ClipTo(R(track.left - 10, rowCy - 18, trackW + 20, 36), view);
                if (shr.right > shr.left && shr.bottom > shr.top) AddHit(ActSetSlider, i, shr);
                break;
            }
            case SetType::Choice: {
                std::wstring vt = ValueText(row);
                float bw = std::clamp(g.MeasureW(vt, 12.0f, 400, false) + 46.0f, 128.0f, 210.0f);
                RectF br = R(rightEdge - bw, rowTop + 24.0f, bw, 32.0f);
                RectF hb = ClipTo(br, view);
                bool hot = InRect(hb, mx, my);
                g.FillRound(br, 8.0f, Hex(0x1A1A1A));
                g.StrokeRound(br, 8.0f, hot ? Hex(0x3E3E3E) : Hex(0x262626), 1.0f);
                g.Text(R(br.left + 12, br.top, bw - 38, 32), vt, 12.0f, hot ? Col::Text : Hex(0xBDBDBDB), 400, false, Align::Near, Align::Center, true);
                DrawIcon(g, Icon::ChevronDown, R(br.right - 22, Cy(br) - 5, 10, 10), Hex(0x8A8A8A), 1.6f);
                if (hb.right > hb.left && hb.bottom > hb.top) AddHit(ActSetChoice, i, hb);
                break;
            }
            case SetType::Keybind: {
                std::wstring vt = row.key;
                float bw = std::max(70.0f, g.MeasureW(vt, 11.5f, 500, true) + 26.0f);
                RectF br = R(rightEdge - bw, rowTop + 26.0f, bw, 28.0f);
                RectF hb = ClipTo(br, view);
                bool hot = InRect(hb, mx, my);
                g.FillRound(br, 7.0f, hot ? Hex(0x2C2C2C) : Hex(0x232323));
                g.StrokeRound(br, 7.0f, Hex(0x333333), 1.0f);
                g.Text(br, vt, 11.5f, hot ? Col::Text : Hex(0xC8C8C8), 500, true, Align::Center, Align::Center);
                if (hb.right > hb.left && hb.bottom > hb.top) AddHit(ActSetKeybind, i, hb);
                break;
            }
            case SetType::Action: {
                const bool avBusy = row.id == L"excludeAv" && shared && shared->avExcludeState.load() == 1;
                std::wstring vt = ValueText(row);
                float tw = g.MeasureW(vt, 12.0f, 400, false);
                float bw = std::min(contentW * 0.45f, std::max(76.0f, tw + 28.0f));
                RectF br = R(rightEdge - bw, rowTop + 25.0f, bw, 30.0f);
                RectF hb = ClipTo(br, view);
                bool hot = !avBusy && InRect(hb, mx, my);
                g.FillRound(br, 8.0f, hot ? Hex(0x212121) : Hex(0x1A1A1A));
                g.StrokeRound(br, 8.0f, hot ? Hex(0x3A3A3A) : Hex(0x2A2A2A), 1.0f);
                g.Text(R(br.left + 6, br.top, bw - 12, 30), vt, 12.0f, hot ? Col::Text : Hex(avBusy ? 0x707070 : 0xBDBDBD), 400, false, Align::Center, Align::Center, true);
                if (!avBusy && hb.right > hb.left && hb.bottom > hb.top) AddHit(ActSetAction, i, hb);
                break;
            }
            }
        }
        g.PopClip();
        DrawScrollbar(g, view.top, H(view), H(view), contentH, settingsScroll, settingsMaxScroll);
    };

    if (settingsCategory == L"Appearance" && settingsSearch.empty()) {
        g.Text(R(cx, top + 42, contentW, 34), L"Appearance", 24.0f, Col::Text, 700, false, Align::Near, Align::Center);
        g.Text(R(cx, top + 80, contentW, 20), L"Theme, colors, and visual settings.", 13.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);

        // Segmented sub-tabs
        RectF seg = R(cx + 2, top + 138, 382, 34);
        g.FillRound(seg, 12.0f, Color{ 0.07f, 0.07f, 0.07f, 0.6f });
        g.StrokeRound(seg, 12.0f, Hex(0x242424), 1.0f);
        const wchar_t* tabNames[4] = { L"Themes", L"Background", L"Effects", L"Music" };
        const Icon tabIcons[4] = { Icon::Palette, Icon::Square, Icon::Sparkles, Icon::Bolt };
        for (int i = 0; i < 4; ++i) {
            RectF tr = R(seg.left + 3.0f + i * 94.0f, seg.top + 3.0f, 94.0f, 28.0f);
            bool active = appearanceTab == tabNames[i];
            bool hot = Hover(tr);
            if (active) g.FillRound(tr, 8.0f, Hex(0x232323));
            else if (hot) g.FillRound(tr, 8.0f, Color{ 0.0f, 0.0f, 0.0f, 0.035f });
            Color c = active ? Col::Text : (hot ? Hex(0xCFCFCF) : Hex(0x7C7C7C));
            DrawIcon(g, tabIcons[i], R(tr.left + 13, Cy(tr) - 6, 12, 12), c, 1.6f);
            g.Text(R(tr.left + 30, tr.top, 62, 28), tabNames[i], 12.0f, c, active ? 600 : 500, false, Align::Near, Align::Center);
            AddHit(ActAppearanceTab, i, tr);
        }

        if (appearanceTab != L"Themes") {
            drawRows(top + 238.0f);
            return;
        }

        // Search + action buttons
        RectF tSearch = R(cx + 2, top + 200, 254, 30);
        bool tf = focus == Focus::ThemeSearch;
        DrawSearchFieldLocal(g, themeSearch, L"Search themes", tSearch, tf, 12.5f, caretResetTick);
        AddHit(ActThemeSearch, 0, tSearch);
        iBeamRects.push_back(tSearch);

        struct BtnDef { const wchar_t* label; Icon icon; int arg; float w; bool primary; };
        const BtnDef btns[3] = {
            { L"New theme", Icon::Plus, 2, 112.0f, true },
            { L"Paste code", Icon::Copy, 1, 104.0f, false },
            { L"Import", Icon::FolderOpen, 0, 84.0f, false },
        };
        float bx = cx + contentW - 2.0f;
        for (int i = 0; i < 3; ++i) {
            bx -= btns[i].w;
            RectF br = R(bx, top + 200, btns[i].w, 30);
            bool hot = Hover(br);
            g.FillRound(br, 8.0f, btns[i].primary ? (hot ? Hex(0x2A2A2A) : Hex(0x202020)) : (hot ? Hex(0x222222) : Hex(0x1A1A1A)));
            g.StrokeRound(br, 8.0f, hot ? Hex(0x3C3C3C) : Hex(0x282828), 1.0f);
            Color c = hot ? Col::Text : (btns[i].primary ? Col::Text : Hex(0xBDBDBD));
            DrawIcon(g, btns[i].icon, R(br.left + 11, Cy(br) - 6, 12, 12), c, 1.6f);
            g.Text(R(br.left + 28, br.top, btns[i].w - 34, 30), btns[i].label, 12.0f, c, btns[i].primary ? 600 : 500, false, Align::Near, Align::Center);
            AddHit(ActThemeAction, btns[i].arg, br);
            bx -= 8.0f;
        }

        // Filter chips
        int catCount[4] = { 0, 0, 0, 0 };
        for (auto& th : themes) catCount[std::clamp(th.cat, 0, 3)]++;
        std::wstring chipLabels[5] = {
            L"All " + std::to_wstring(themes.size()),
            L"Normal " + std::to_wstring(catCount[0]),
            L"Content Creator " + std::to_wstring(catCount[1]),
            L"Misc " + std::to_wstring(catCount[2]),
            L"Custom " + std::to_wstring(catCount[3]),
        };
        float chipX = cx + 2.0f;
        float chipY = top + 248.0f;
        for (int i = 0; i < 5; ++i) {
            float tw = g.MeasureW(chipLabels[i], 11.5f, 600, false);
            float w = tw + 24.0f;
            RectF cr = R(chipX, chipY, w, 24.0f);
            bool active = appearanceFilter == i;
            bool hot = Hover(cr);
            if (active) g.FillRound(cr, 12.0f, Hex(0x232323));
            else if (hot) g.FillRound(cr, 12.0f, Color{ 0.0f, 0.0f, 0.0f, 0.04f });
            g.Text(cr, chipLabels[i], 11.5f, active ? Col::Text : (hot ? Hex(0xD0D0D0) : Hex(0x7C7C7C)), active ? 600 : 500, false, Align::Center, Align::Center);
            AddHit(ActAppearanceFilter, i, cr);
            chipX += w + 6.0f;
        }

        // Filtered themes per group
        std::vector<int> groups[4];
        for (size_t i = 0; i < themes.size(); ++i) {
            const ThemeDef& th = themes[i];
            int gcat = std::clamp(th.cat, 0, 3);
            if (appearanceFilter != 0 && gcat != appearanceFilter - 1) continue;
            if (!themeSearch.empty()) {
                std::wstring name = th.name, q = themeSearch;
                for (auto& ch : name) ch = static_cast<wchar_t>(std::towlower(ch));
                for (auto& ch : q) ch = static_cast<wchar_t>(std::towlower(ch));
                if (name.find(q) == std::wstring::npos) continue;
            }
            groups[gcat].push_back(static_cast<int>(i));
        }
        const wchar_t* groupNames[4] = { L"NORMAL", L"CONTENT CREATOR", L"MISC", L"CUSTOM" };

        float gridTopFixed = top + 312.0f;
        RectF view = R(cx - 8.0f, gridTopFixed - 20.0f, contentW + 16.0f, bottom - (gridTopFixed - 20.0f));
        float gap = 12.0f;
        float cardW = (contentW - gap * 4.0f) / 5.0f;
        float cardH = 148.0f;
        float rowPitch = 160.0f;

        // total content height for scrollbar
        float totalH = 0.0f;
        bool anyGroup = false;
        for (int gi = 0; gi < 4; ++gi) {
            if (groups[gi].empty()) continue;
            anyGroup = true;
            int rows = (static_cast<int>(groups[gi].size()) + 4) / 5;
            totalH += 22.0f + rows * rowPitch;
            if (gi < 3) totalH += 10.0f;
        }
        settingsMaxScroll = std::max(0.0f, totalH + 8.0f - H(view));
        settingsScroll = std::clamp(settingsScroll, 0.0f, settingsMaxScroll);

        g.PushClip(view);
        if (!anyGroup) {
            std::wstring msg = (appearanceFilter == 4 && themeSearch.empty()) ? L"No custom themes yet. Use + New theme to create one."
                              : (themeSearch.empty() ? L"No themes in this category." : L"No themes match your search.");
            g.Text(R(cx, view.top + 30, contentW, 24), msg, 13.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
        }
        float groupTop = gridTopFixed - settingsScroll;
        for (int gi = 0; gi < 4; ++gi) {
            if (groups[gi].empty()) continue;
            g.TextSpaced(R(cx, groupTop - 22.0f, 400, 16), groupNames[gi], 10.5f, Hex(0x8A8A8A), 600, 0.08f, Align::Near, Align::Center);
            for (size_t k = 0; k < groups[gi].size(); ++k) {
                const int ti = groups[gi][k];
                const ThemeDef& th = themes[static_cast<size_t>(ti)];
                int row = static_cast<int>(k) / 5;
                int col = static_cast<int>(k) % 5;
                RectF card = R(cx + col * (cardW + gap), groupTop + row * rowPitch, cardW, cardH);
                if (card.bottom < view.top || card.top > view.bottom) continue;
                RectF ch = ClipTo(card, view);
                bool hot = InRect(ch, mx, my);
                bool selected = selectedTheme == th.name;

                g.FillRound(card, 11.0f, Hex(0x161616));
                g.StrokeRound(card, 11.0f, selected ? Hex(0xF2F2F2) : (hot ? Hex(0x3C3C3C) : Hex(0x262626)), selected ? 1.6f : 1.0f);

                // preview
                RectF pv = R(card.left + 6.0f, card.top + 6.0f, cardW - 12.0f, 98.0f);
                Color cbg1 = RawHex(th.bg1), cbg2 = RawHex(th.bg2);
                g.FillRound(pv, 7.0f, cbg1);
                g.PushClip(pv);
                g.FillGradient(pv, 0.0f, { { 0.0f, cbg1 }, { 1.0f, cbg2 } }, D2D1::Point2F(pv.left, pv.top), D2D1::Point2F(pv.right, pv.bottom));
                // accent haze for animated themes
                if (th.animated) {
                    g.RadialGlow(pv.right - 6.0f, pv.bottom + 4.0f, (pv.right - pv.left) * 0.5f, Alpha(RawHex(th.accent), th.light ? 0.42f : 0.34f), 0.5f, 0.25f);
                }
                // mini sidebar
                float sbW = W(pv) * 0.27f;
                g.FillRect(R(pv.left, pv.top, sbW, H(pv)), Alpha(RawHex(th.panel), th.light ? 0.85f : 0.78f));
                // sidebar marks
                Color sbMark = Alpha(RawHex(th.sidebarText), 0.85f);
                g.FillRound(R(pv.left + 6, pv.top + 8, 12, 4), 1.5f, sbMark);
                for (int m = 0; m < 3; ++m) {
                    g.FillRound(R(pv.left + 6, pv.top + 18 + m * 7.0f, m == 1 ? 18.0f : 13.0f, 2.5f), 1.0f, Alpha(sbMark, 0.55f));
                }
                g.FillRound(R(pv.left + 6, pv.top + 42, 20, 4), 1.5f, Alpha(sbMark, 0.75f));
                // top line inside main
                float mx0 = pv.left + sbW + 8.0f;
                float mw = W(pv) - sbW - 16.0f;
                Color dim = th.light ? Hex(0xAAAAAA) : Color{ 0.0f, 0.0f, 0.0f, 0.32f };
                g.FillRound(R(mx0, pv.top + 12, mw * 0.72f, 3.0f), 1.5f, Alpha(dim, 0.45f));
                g.FillRound(R(mx0, pv.top + 19, mw * 0.42f, 3.0f), 1.5f, Alpha(dim, 0.28f));
                // code bars
                float codeLinesY = pv.top + 34.0f;
                for (int ln = 0; ln < 4; ++ln) {
                    float ly = codeLinesY + ln * 9.5f;
                    float indent = (ln == 1 || ln == 2) ? 8.0f : 0.0f;
                    float widths[3] = { 0.42f, 0.30f, 0.20f };
                    float bx2 = mx0 + indent;
                    for (int part = 0; part < 3; ++part) {
                        if (ln == 3 && part > 1) break;
                        float bwid = mw * widths[part] * (0.85f + 0.1f * ((ln + part) % 2));
                        if (bx2 + bwid > pv.right - 8) bwid = std::max(4.0f, pv.right - 8 - bx2);
                        g.FillRound(R(bx2, ly, bwid, 3.0f), 1.5f, Alpha(RawHex(th.code[(ln + part) % 4]), 0.95f));
                        bx2 += bwid + 5.0f;
                    }
                }
                // animated pill
                if (th.animated) {
                    RectF ap = R(pv.left + 6, pv.bottom - 20, 50, 14);
                    g.FillRound(ap, 7.0f, Color{ 1.0f, 1.0f, 1.0f, 0.45f });
                    g.Text(ap, L"Animated", 8.5f, Color{ 0.0f, 0.0f, 0.0f, 0.85f }, 600, false, Align::Center, Align::Center);
                }
                // accent swatch
                g.FillRound(R(pv.right - 24, pv.bottom - 18, 18, 10), 5.0f, RawHex(th.accent));
                g.PopClip();
                g.StrokeRound(pv, 7.0f, Color{ 1, 1, 1, th.light ? 0.25f : 0.06f }, 1.0f);

                // name row
                g.Text(R(card.left + 10, card.top + cardH - 38, cardW - 34, 30), th.name, 12.5f, Col::Text, 600, false, Align::Near, Align::Center, true);
                if (selected) DrawIcon(g, Icon::Check, R(card.right - 26, card.top + cardH - 29, 13, 13), Col::Text, 1.8f);

                if (ch.right > ch.left && ch.bottom > ch.top) AddHit(ActThemeCard, ti, ch);
            }
            groupTop += 22.0f + ((static_cast<int>(groups[gi].size()) + 4) / 5) * rowPitch + (gi < 3 ? 10.0f : 0.0f);
        }
        g.PopClip();
        DrawScrollbar(g, view.top, H(view), H(view), totalH + 8.0f, settingsScroll, settingsMaxScroll);
        return;
    }

    // ---- generic category ----
    bool searchMode = !settingsSearch.empty();
    std::wstring title = searchMode ? L"Search results" : settingsCategory;
    std::wstring subtitle;
    if (searchMode) {
        subtitle = std::to_wstring(settingsRows.size()) + (settingsRows.size() == 1 ? L" setting matches \"" : L" settings match \"") + settingsSearch + L"\"";
    } else {
        for (auto& c : categories) if (c.name == settingsCategory) { subtitle = c.subtitle; break; }
    }
    g.Text(R(cx, top + 42, contentW, 34), title, 24.0f, Col::Text, 700, false, Align::Near, Align::Center, true);
    g.Text(R(cx, top + 80, contentW, 20), subtitle, 13.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center, true);
    drawRows(top + 128.0f);
}
