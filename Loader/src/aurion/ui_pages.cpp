#include "app.h"
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <initializer_list>

namespace {

RectF ClipTo(const RectF& r, const RectF& bounds) {
    return RectF{ std::max(r.left, bounds.left), std::max(r.top, bounds.top),
                  std::min(r.right, bounds.right), std::min(r.bottom, bounds.bottom) };
}

bool IsPatched(const HubScript& s) {
    return s.patched;
}

void DrawSearchField(Gfx& g, const std::wstring& text, const std::wstring& placeholder, const RectF& r,
                     bool focused, float fontSize, bool slashChip, uint64_t resetTick, bool onCanvas = false) {
    // On the darker Home-style canvas the field needs a raised surface instead
    // of one shade below the page.
    g.FillRound(r, 10.0f, onCanvas ? Col::Chip : Hex(0x1A1A1A));
    g.StrokeRound(r, 10.0f, focused ? (onCanvas ? Col::GlassLine : Hex(0x3D3D3D))
                                    : (onCanvas ? Col::GlassLineSoft : Hex(0x262626)), 1.0f);
    DrawIcon(g, Icon::Search, R(r.left + 12, Cy(r) - 7, 14, 14), Hex(0x7C7C7C), 1.5f);
    float tx = r.left + 34.0f;
    float maxW = W(r) - (slashChip ? 74.0f : 46.0f);
    if (text.empty()) {
        g.Text(R(tx, r.top, maxW, H(r)), placeholder, fontSize, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center, true);
    } else {
        g.Text(R(tx, r.top, maxW, H(r)), text, fontSize, Col::Text, 400, false, Align::Near, Align::Center, true);
    }
    if (focused) {
        float tw = text.empty() ? 0.0f : g.MeasureW(text, fontSize, 400, false);
        if (tw < maxW) {
            uint64_t now = GetTickCount64();
            if (((now - resetTick) % 1060) < 560)
                g.FillRect(R(tx + tw + 1.0f, Cy(r) - 8.0f, 1.4f, 16.0f), Col::Text);
        }
    }
    if (slashChip) {
        RectF sr = R(r.right - 30, Cy(r) - 10, 20, 20);
        g.FillRound(sr, 5.0f, onCanvas ? Color{ 0.0f, 0.0f, 0.0f, 0.22f } : Hex(0x232323));
        g.Text(sr, L"/", 11.0f, Hex(0x8A8A8A), 500, false, Align::Center, Align::Center);
    }
}

void DrawToggle(Gfx& g, const RectF& r, bool on) {
    float rad = H(r) * 0.5f;
    g.FillRound(r, rad, on ? Col::Text : Hex(0x232323));
    float kr = rad - 3.0f;
    float kx = on ? r.right - rad : r.left + rad;
    g.Circle(kx, Cy(r), kr, on ? Hex(0x121212) : Hex(0x7C7C7C));
}

float DrawPillBadge(Gfx& g, float x, float y, Icon icon, const std::wstring& label, Color fg, Color bg, Color border, float h = 20.0f) {
    float tw = g.MeasureW(label, 10.5f, 600, false);
    float w = 8.0f + 10.0f + 4.0f + tw + 9.0f;
    RectF r = R(x, y, w, h);
    g.FillRound(r, h * 0.5f, bg);
    g.StrokeRound(r, h * 0.5f, border, 1.0f);
    DrawIcon(g, icon, R(x + 8, Cy(r) - 5, 10, 10), fg, 1.7f);
    g.Text(R(x + 22, r.top, tw + 4, h), label, 10.5f, fg, 600, false, Align::Near, Align::Center);
    return w;
}

void FillPoly(Gfx& g, std::initializer_list<D2D1_POINT_2F> pts, Color c) {
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(g.Factory()->CreatePathGeometry(path.GetAddressOf()))) return;
    if (FAILED(path->Open(sink.GetAddressOf()))) return;
    bool first = true;
    for (auto& p : pts) {
        if (first) { sink->BeginFigure(p, D2D1_FIGURE_BEGIN_FILLED); first = false; }
        else sink->AddLine(p);
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    g.RT()->FillGeometry(path.Get(), g.Brush(c));
}

void DrawThumbArt(Gfx& g, const RectF& r, const HubScript& s) {
    float w = W(r), h = H(r);
    g.FillRound(r, 10.0f, Hex(0x181818));
    g.PushClip(r);
    if (!s.imagePath.empty()) {
        if (ID2D1Bitmap* bmp = g.LoadBitmap(s.imagePath)) {
            g.DrawBitmapCover(bmp, r);
            g.PopClip();
            return;
        }
    }
    if (s.source == L"ScriptBlox") {
        // Fallback when the real thumbnail is missing or still downloading:
        // a quiet dark plate with the Aurion mark centered at a sane size
        // instead of the full-bleed logo bitmap.
        g.FillGradient(r, 0, { { 0.0f, Hex(0x1B1B1B) }, { 0.55f, Hex(0x252525) }, { 1.0f, Hex(0x303030) } },
                       D2D1::Point2F(r.left, r.top), D2D1::Point2F(r.right, r.bottom));
        g.RadialGlow(r.left + w * 0.5f, r.top + h * 0.46f, h * 0.62f, Color{ 1.0f, 1.0f, 1.0f, 0.06f }, 0.5f, 0.25f);
        const float mark = std::min(w, h) * 0.40f;
        DrawLogo(g, R(r.left + (w - mark) * 0.5f, r.top + (h - mark) * 0.5f - 2.0f, mark, mark),
                 Alpha(Col::Text, 0.36f));
        g.PopClip();
        return;
    }
    if (s.art == 0) {
        // Neutral grey action collage
        g.FillGradient(r, 0, { { 0.0f, Hex(0x1A1A1A) }, { 0.55f, Hex(0x5A5A5A) }, { 1.0f, Hex(0x8C8C8C) }, { 1.0f, Hex(0x8C8C8C) } },
                       D2D1::Point2F(r.left, r.top), D2D1::Point2F(r.right, r.bottom));
        g.RadialGlow(r.left + w * 0.68f, r.top + h * 0.55f, h * 0.72f, Color{ 0.15f, 0.15f, 0.15f, 0.45f }, 0.5f, 0.3f);
        // angular shards
        FillPoly(g, { { r.left + w * 0.02f, r.top + h * 0.62f }, { r.left + w * 0.30f, r.top + h * 0.18f }, { r.left + w * 0.36f, r.top + h * 0.46f }, { r.left + w * 0.14f, r.top + h * 0.86f } }, Color{ 0.38f, 0.38f, 0.38f, 0.85f });
        FillPoly(g, { { r.left + w * 0.22f, r.top + h * 0.92f }, { r.left + w * 0.46f, r.top + h * 0.40f }, { r.left + w * 0.56f, r.top + h * 0.62f }, { r.left + w * 0.42f, r.top + h } }, Color{ 0.26f, 0.26f, 0.26f, 0.82f });
        FillPoly(g, { { r.left + w * 0.44f, r.top + h * 0.22f }, { r.left + w * 0.62f, r.top + h * 0.04f }, { r.left + w * 0.72f, r.top + h * 0.56f }, { r.left + w * 0.54f, r.top + h * 0.70f } }, Color{ 0.1f, 0.1f, 0.1f, 0.88f });
        FillPoly(g, { { r.left + w * 0.64f, r.top + h * 0.42f }, { r.left + w * 0.84f, r.top + h * 0.10f }, { r.left + w * 0.94f, r.top + h * 0.34f }, { r.left + w * 0.78f, r.top + h * 0.82f } }, Color{ 0.12f, 0.12f, 0.12f, 0.9f });
        FillPoly(g, { { r.left + w * 0.70f, r.top + h * 0.72f }, { r.left + w * 0.88f, r.top + h * 0.56f }, { r.left + w * 1.02f, r.top + h * 0.76f }, { r.left + w * 0.82f, r.top + h * 1.02f } }, Color{ 0.18f, 0.18f, 0.18f, 0.78f });
        FillPoly(g, { { r.left + w * 0.46f, r.top + h * 0.78f }, { r.left + w * 0.60f, r.top + h * 0.50f }, { r.left + w * 0.67f, r.top + h * 0.64f }, { r.left + w * 0.58f, r.top + h * 0.98f } }, Color{ 0.07f, 0.07f, 0.07f, 0.92f });
        g.Circle(r.left + w * 0.70f, r.top + h * 0.36f, 4.0f, Color{ 0.95f, 0.95f, 0.95f, 0.95f });
        // lower vignette
        g.FillGradient(r, 0, { { 0.0f, Color{ 0.0f, 0.0f, 0.0f, 0.0f } }, { 1.0f, Color{ 0.0f, 0.0f, 0.0f, 0.18f } } }, D2D1::Point2F(r.left, Cy(r)), D2D1::Point2F(r.left, r.bottom));
    } else if (s.art == 1) {
        // Neutral grey script GUI mock
        g.FillGradient(r, 0, { { 0.0f, Hex(0x1E1E1E) }, { 0.5f, Hex(0x4A4A4A) }, { 1.0f, Hex(0x8A8A8A) } },
                       D2D1::Point2F(r.left, r.top), D2D1::Point2F(r.right, r.bottom));
        g.RadialGlow(r.left + w * 0.82f, r.top + h * 0.22f, h * 0.7f, Color{ 0.15f, 0.15f, 0.15f, 0.40f }, 0.5f, 0.3f);
        float px = r.left + w * 0.08f, py = r.top + 16.0f;
        float pw = w * 0.86f, phh = h * 0.82f;
        g.FillRound(R(px, py, pw, phh), 6.0f, Color{ 0.08f, 0.08f, 0.08f, 0.86f });
        g.FillRound(R(px, py, pw, 18.0f), 6.0f, Color{ 0.78f, 0.78f, 0.78f, 0.9f });
        g.Circle(px + 10, py + 9, 2.5f, Hex(0x9C9C9C));
        g.Text(R(px + pw * 0.42f, py, pw * 0.6f, 18), L"FLY GUI V3", 8.5f, Color{ 0.95f, 0.95f, 0.95f, 0.92f }, 600, false, Align::Near, Align::Center);
        // grid cells
        float gx = px + 8.0f, gy = py + 24.0f, gw = pw - 16.0f;
        for (int row = 0; row < 3; ++row) {
            float ry = gy + row * 24.0f;
            g.FillRound(R(gx, ry, gw * 0.42f, 19), 3.0f, Color{ 0.0f, 0.0f, 0.0f, 0.07f });
            g.FillRound(R(gx + gw * 0.45f, ry, gw * 0.22f, 19), 3.0f, Color{ 0.0f, 0.0f, 0.0f, 0.07f });
            g.FillRound(R(gx + gw * 0.70f, ry, gw * 0.30f, 19), 3.0f, Color{ 0.0f, 0.0f, 0.0f, 0.07f });
            g.Text(R(gx, ry, gw * 0.42f, 19), row == 0 ? L"X" : (row == 1 ? L"+ UP" : L"+ DOWN"), 8.5f, row == 1 ? Hex(0xDCDCDC) : (row == 2 ? Hex(0xB8B8B8) : Hex(0xF0F0F0)), 600, false, Align::Center, Align::Center);
            g.Text(R(gx + gw * 0.45f, ry, gw * 0.22f, 19), row == 1 ? L"+" : L"-", 10.0f, Hex(0xF0F0F0), 500, false, Align::Center, Align::Center);
            if (row == 0) g.Text(R(gx + gw * 0.70f, ry, gw * 0.30f, 19), L"1", 9.0f, Hex(0xF0F0F0), 600, false, Align::Center, Align::Center);
        }
        // Fly button
        RectF fly = R(px + pw * 0.56f, py + phh - 30.0f, pw * 0.38f, 22.0f);
        g.FillRound(fly, 3.0f, Hex(0x6A6A6A));
        g.Text(fly, L"FLY", 9.5f, Hex(0xFFFFFF), 700, false, Align::Center, Align::Center);
        // mini menu column
        g.FillRect(R(px, py + 18, 36, phh - 18), Color{ 0.05f, 0.05f, 0.05f, 0.55f });
        for (int i = 0; i < 5; ++i) g.FillRound(R(px + 7, py + 26 + i * 13.0f, 22, 5), 2.0f, Color{ 1, 1, 1, i == 1 ? 0.38f : 0.16f });
    } else {
        // Generic script card
        unsigned c1 = 0x181818, c2 = 0x111111;
        switch (s.art) {
        case 4: c1 = 0x1E1E1E; c2 = 0x2A2A2A; break;
        case 5: c1 = 0x242424; c2 = 0x343434; break;
        case 6: c1 = 0x1A1A1A; c2 = 0x2E2E2E; break;
        case 7: c1 = 0x232323; c2 = 0x303030; break;
        case 8: c1 = 0x1C1C1C; c2 = 0x2C2C2C; break;
        case 9: c1 = 0x262626; c2 = 0x383838; break;
        default: break;
        }
        g.FillGradient(r, 0, { { 0.0f, Hex(c1) }, { 1.0f, Hex(c2) } }, D2D1::Point2F(r.left, r.top), D2D1::Point2F(r.right, r.bottom));
        Color ic = Color{ 1.0f, 1.0f, 1.0f, 0.13f };
        DrawIcon(g, Icon::Roblox, R(Cx(r) - 11, r.top + h * 0.30f, 22, 22), ic, 1.6f);
        std::wstring label = s.sourceTag;
        if (label.size() > 34) label = label.substr(0, 32) + L"\u2026";
        g.Text(R(r.left + 10, r.top + h * 0.50f, w - 20, 20), label, 11.0f, Color{ 1.0f, 1.0f, 1.0f, 0.24f }, 500, false, Align::Center, Align::Center, true);
    }
    g.PopClip();
}

void DrawThumbBadges(Gfx& g, const RectF& thumb, const HubScript& s) {
    const float by = thumb.top + 6.0f;
    const float limit = thumb.right - 6.0f;
    float bx = thumb.left + 6.0f;
    // Narrow cards could not fit Featured + Verified + Key + the provider
    // pill on one line; drop pills that would cross into the provider pill or
    // the card edge instead of drawing them on top of each other.
    auto placePill = [&](Icon icon, const wchar_t* label, Color fg, Color bg, Color border) {
        const float width = 8.0f + 10.0f + 4.0f + g.MeasureW(label, 10.5f, 600, false) + 9.0f;
        if (bx + width > limit)
            return;
        DrawPillBadge(g, bx, by, icon, label, fg, bg, border);
        bx += width + 5.0f;
    };
    if (s.featured)
        placePill(Icon::Star, L"Featured", Hex(0xEDEDED), Color{ 0.05f, 0.05f, 0.05f, 0.74f }, Color{ 0.9f, 0.9f, 0.9f, 0.30f });
    if (s.verified)
        placePill(Icon::Check, L"Verified", Hex(0xD8D8D8), Color{ 0.05f, 0.05f, 0.05f, 0.74f }, Color{ 0.18f, 0.18f, 0.18f, 0.28f });
    if (s.key && !s.featured)
        placePill(Icon::Key, L"Key", Hex(0xBDBDBD), Color{ 0.05f, 0.05f, 0.05f, 0.78f }, Color{ 0.26f, 0.26f, 0.26f, 0.32f });
    // ScriptBlox-backed entries carry a provider pill in the bottom-right
    // corner so it never collides with the status pills top-left. Rscripts
    // cards are not ScriptBlox and must not be mislabelled.
    if (s.source == L"ScriptBlox") {
        const std::wstring srcTag = L"ScriptBlox.com";
        const float tw = g.MeasureW(srcTag, 9.0f, 500, false);
        const float sw = tw + 26.0f;
        RectF sr = R(thumb.right - sw - 6.0f, thumb.bottom - 22.0f, sw, 16.0f);
        g.FillRound(sr, 8.0f, Color{ 0.03f, 0.03f, 0.03f, 0.72f });
        g.StrokeRound(sr, 8.0f, Color{ 1.0f, 1.0f, 1.0f, 0.12f }, 1.0f);
        DrawIcon(g, Icon::Bolt, R(sr.left + 6, Cy(sr) - 5, 10, 10), Color{ 0.92f, 0.92f, 0.92f, 0.95f }, 1.6f);
        g.Text(R(sr.left + 18, sr.top, tw + 4, 16), srcTag, 9.0f, Color{ 0.92f, 0.92f, 0.92f, 0.86f }, 500, false, Align::Near, Align::Center);
    }
}

std::wstring GroupDigits(int n) {
    std::wstring digits = std::to_wstring(std::max(0, n));
    std::wstring out;
    int lead = static_cast<int>(digits.size()) % 3;
    if (lead == 0) lead = 3;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i != 0 && (static_cast<int>(i) - lead) % 3 == 0) out.push_back(L' ');
        out.push_back(digits[i]);
    }
    return out;
}

} // namespace

// =====================================================================
// Script Hub
// =====================================================================

void App::RenderHub(Gfx& g) {
    // A search/refresh requested while a fetch was in flight is replayed
    // here once the stale worker has cleared hubLoading.
    if (!hubLoading.load() && hubReloadPending.exchange(false))
        StartHubFetch(hubQuery, true);
    std::unique_lock<std::mutex> hubLock(hubMutex);
    std::vector<int> thumbIndices;
    float left = AppLeft(*this);
    float top = Metrics::TitleH;
    float bottom = AppBottom(*this);
    float sideW = 220.0f;
    float sideX = winW - sideW; // catalogue sidebar docked on the right
    float contentR = sideX;

    // Mirror the Home shell: flat canvas stage on the left, explorer-dark
    // sidebar on the right, separated by a hairline.
    g.FillRect(R(left, top, contentR - left, bottom - top), Col::GlassCanvas);
    g.FillRect(R(sideX, top, sideW, bottom - top), Col::GlassSide);
    g.FillRect(R(sideX - 1.0f, top, 1.0f, bottom - top), Col::GlassLine);

    // ---------------- sidebar ----------------
    // Quiet rail: sentence-case section labels, one-line rows, toggles for
    // filters and a segmented sort control. No filler copy, no radio list.
    const float sx = sideX + 20.0f;
    auto sectionLabel = [&](float y, const wchar_t* label) {
        g.Text(R(sx, y, sideW - 40.0f, 16.0f), label, 11.0f, Hex(0x767676), 600, false, Align::Near, Align::Center);
    };
    auto divider = [&](float y) {
        g.FillRect(R(sideX + 16.0f, y, sideW - 32.0f, 1.0f), Col::Line);
    };

    struct SrcDef { const wchar_t* name; Icon icon; };
    const SrcDef sources[5] = {
        { L"Saved", Icon::Save },
        { L"Rscripts", Icon::Bolt },
        { L"ScriptBlox", Icon::Script },
        { L"RobloxScripts", Icon::Book },
        { L"HaxHell", Icon::Sparkles },
    };
    int srcCounts[5] = {};
    if (hubCountsVersion != hubCatalogVersion) {
        int counts[5] = {};
        for (const HubScript& s : hub) {
            const int idx = s.source == L"Saved" ? 0 : s.source == L"Rscripts" ? 1
                          : s.source == L"ScriptBlox" ? 2 : s.source == L"RobloxScripts" ? 3
                          : s.source == L"HaxHell" ? 4 : -1;
            if (idx >= 0) ++counts[idx];
        }
        for (int i = 0; i < 5; ++i) hubSourceCounts[i] = counts[i];
        hubCountsVersion = hubCatalogVersion;
    }
    for (int i = 0; i < 5; ++i) srcCounts[i] = hubSourceCounts[i];

    float sy = top + 18.0f;
    sectionLabel(sy, L"Sources");
    sy += 22.0f;
    for (int i = 0; i < 5; ++i) {
        RectF r = R(sideX + 8.0f, sy, sideW - 16.0f, 31.0f);
        bool active = hubSource == i;
        bool hot = Hover(r);
        if (active) {
            g.FillRound(r, 8.0f, Col::Chip);
            g.StrokeRound(r, 8.0f, Col::GlassLineSoft, 1.0f);
        } else if (hot) {
            g.FillRound(r, 8.0f, Color{ 1.0f, 1.0f, 1.0f, 0.035f });
        }
        Color ic = active ? Col::Text : (hot ? Hex(0xC8C8C8) : Hex(0x8A8A8A));
        DrawIcon(g, sources[i].icon, R(r.left + 12, Cy(r) - 7, 14, 14), ic, 1.55f);
        g.Text(R(r.left + 34, r.top, 130, H(r)), sources[i].name, 12.0f,
               active ? Col::Text : (hot ? Hex(0xDCDCDC) : Hex(0xB4B4B4)), active ? 600 : 400, false, Align::Near, Align::Center);
        g.Text(R(r.right - 64, r.top, 52, H(r)), std::to_wstring(srcCounts[i]), 11.0f,
               active ? Hex(0x9A9A9A) : Hex(0x6C6C6C), 400, false, Align::Far, Align::Center);
        AddHit(ActHubSource, i, r);
        sy += 32.0f;
    }

    sy += 8.0f;
    divider(sy);
    sy += 14.0f;
    sectionLabel(sy, L"Filters");
    sy += 22.0f;
    const wchar_t* filterNames[3] = { L"Verified only", L"No key system", L"Not patched" };
    bool filterOn[3] = { hubVerifiedOnly, hubNoKey, hubNotPatched };
    for (int i = 0; i < 3; ++i) {
        RectF r = R(sideX + 8.0f, sy, sideW - 16.0f, 30.0f);
        bool hot = Hover(r);
        if (hot) g.FillRound(r, 7.0f, Color{ 1.0f, 1.0f, 1.0f, 0.03f });
        g.Text(R(r.left + 12, r.top, 140, H(r)), filterNames[i], 12.0f,
               filterOn[i] ? Col::Text : Hex(0xB4B4B4), filterOn[i] ? 500 : 400, false, Align::Near, Align::Center);
        DrawToggle(g, R(r.right - 12.0f - 28.0f, Cy(r) - 8.0f, 28.0f, 16.0f), filterOn[i]);
        AddHit(ActHubFilter, i, r);
        sy += 31.0f;
    }

    sy += 7.0f;
    divider(sy);
    sy += 14.0f;
    sectionLabel(sy, L"Sort");
    sy += 22.0f;
    const wchar_t* sortNames[3] = { L"Latest", L"Views", L"Likes" };
    RectF sortR = R(sideX + 16.0f, sy, sideW - 32.0f, 32.0f);
    g.FillRound(sortR, 9.0f, Color{ 0.0f, 0.0f, 0.0f, 0.16f });
    g.StrokeRound(sortR, 9.0f, Col::GlassLineSoft, 1.0f);
    const float sortCellW = (W(sortR) - 6.0f) / 3.0f;
    for (int i = 0; i < 3; ++i) {
        RectF cell = R(sortR.left + 3.0f + sortCellW * static_cast<float>(i), sortR.top + 3.0f, sortCellW, 26.0f);
        bool active = hubSort == i;
        bool hot = Hover(cell);
        if (active) g.FillRound(cell, 6.5f, Col::Chip);
        else if (hot) g.FillRound(cell, 6.5f, Color{ 1.0f, 1.0f, 1.0f, 0.035f });
        g.Text(cell, sortNames[i], 11.0f, active ? Col::Text : (hot ? Hex(0xC8C8C8) : Hex(0x8A8A8A)),
               active ? 600 : 400, false, Align::Center, Align::Center);
        AddHit(ActHubSort, i, cell);
    }

    // ---------------- filter catalog ----------------
    static const wchar_t* srcNames[5] = { L"Saved", L"Rscripts", L"ScriptBlox", L"RobloxScripts", L"HaxHell" };
    const std::wstring& curSrc = srcNames[std::clamp(hubSource, 0, 4)];
    const int filterBits = (hubVerifiedOnly ? 1 : 0) | (hubNoKey ? 2 : 0) | (hubNotPatched ? 4 : 0);
    if (hubListVersion != hubCatalogVersion || hubListSource != hubSource || hubListSort != hubSort ||
        hubListFilterBits != filterBits || hubListSearchValue != hubSearch) {
        std::vector<int> list;
        std::wstring qLower = hubSearch;
        for (auto& c : qLower) c = static_cast<wchar_t>(std::towlower(c));
        for (size_t i = 0; i < hub.size(); ++i) {
            const HubScript& s = hub[i];
            if (s.source != curSrc) continue;
            if (hubVerifiedOnly && !s.verified) continue;
            if (hubNoKey && s.key) continue;
            if (hubNotPatched && IsPatched(s)) continue;
            if (!qLower.empty()) {
                std::wstring hay = s.title + L" " + s.sourceTag + L" " + s.source;
                for (auto& c : hay) c = static_cast<wchar_t>(std::towlower(c));
                if (hay.find(qLower) == std::wstring::npos) continue;
            }
            list.push_back(static_cast<int>(i));
        }
        std::stable_sort(list.begin(), list.end(), [&](int a, int b) {
            const HubScript& x = hub[static_cast<size_t>(a)];
            const HubScript& y = hub[static_cast<size_t>(b)];
            if (hubSort == 1) return x.views > y.views;
            if (hubSort == 2) return x.likes > y.likes;
            return x.age < y.age;
        });
        hubFeaturedCache.clear();
        hubRestCache.clear();
        for (int idx : list) {
            if (hub[static_cast<size_t>(idx)].featured) hubFeaturedCache.push_back(idx);
            else hubRestCache.push_back(idx);
        }
        hubListCache.swap(list);
        hubListVersion = hubCatalogVersion;
        hubListSource = hubSource;
        hubListSort = hubSort;
        hubListFilterBits = filterBits;
        hubListSearchValue = hubSearch;
    }
    const std::vector<int>& list = hubListCache;

    // ---------------- top bar (fixed) ----------------
    float cx = left + 20.0f;
    RectF backR = R(cx, top + 8, 80, 28);
    bool backHot = Hover(backR);
    if (backHot) g.FillRound(backR, 7.0f, Col::ChipHot);
    g.Text(backR, L"\u2190 Editor", 12.0f, backHot ? Col::Text : Hex(0xC8C8C8), 500, false, Align::Center, Align::Center);
    AddHit(ActNavEditor, 0, backR);

    RectF refR = R(contentR - 58, top + 8, 28, 28);
    bool refHot = Hover(refR);
    if (refHot) g.FillRound(refR, 7.0f, Col::ChipHot);
    DrawIcon(g, Icon::Refresh, R(Cx(refR) - 7, Cy(refR) - 7, 14, 14), refHot ? Col::Text : Hex(0x8A8A8A), 1.6f);
    AddHit(ActHubRefresh, 0, refR);

    const float searchLeft = cx + 88.0f;
    RectF searchR = R(searchLeft, top + 8, std::max(120.0f, contentR - 180.0f - searchLeft), 28);
    DrawSearchField(g, hubSearch, std::wstring(L"Search ") + curSrc + L"...", searchR, focus == Focus::HubSearch, 12.5f, true, caretResetTick, true);
    AddHit(ActHubSearch, 0, searchR);
    iBeamRects.push_back(searchR);

    const bool hubBusy = hubLoading.load();
    std::wstring countText;
    if (list.empty() && hubBusy)
        countText = L"Loading\u2026";
    else
        countText = std::to_wstring(list.size()) + (list.size() == 1 ? L" result" : L" results");
    g.Text(R(contentR - 180, top + 8, 112, 28), countText, 11.0f, Hex(0x7C7C7C), 400, false, Align::Far, Align::Center);

    // ---------------- scrollable content ----------------
    RectF view = R(left, top + 48, contentR - left, bottom - top - 48);
    g.PushClip(view);

    float panelX = left + 20.0f;
    float panelW = contentR - panelX - 20.0f;
    const std::vector<int>& featured = hubFeaturedCache;
    const std::vector<int>& rest = hubRestCache;

    const float baseTop = top + 54.0f - hubScroll;
    const bool showFeatured = !featured.empty();
    float panelH = 0.0f;
    float gridTop = baseTop;

    // The featured shelf only exists when there is something in it: an empty
    // banner plus placeholder copy was pure filler.
    if (showFeatured) {
        panelH = hubFeaturedOpen ? 256.0f : 42.0f;
        gridTop = baseTop + panelH + 14.0f;
        RectF panel = R(panelX, baseTop, panelW, panelH);
        g.FillRound(panel, 12.0f, Col::ChipHot);
        g.StrokeRound(panel, 12.0f, Col::GlassLine, 1.0f);

        RectF chev = R(panelX + panelW - 34.0f, baseTop + 8.0f, 26.0f, 26.0f);
        bool chHot = InRect(ClipTo(chev, view), mx, my);
        if (chHot) g.FillRound(chev, 6.0f, Col::BgActive);
        g.Text(R(panelX + 16, baseTop + 8, 120, 26), L"Featured", 12.5f, Col::Text, 600, false, Align::Near, Align::Center);
        float ftw = g.MeasureW(L"Featured", 12.5f, 600, false);
        g.Text(R(panelX + 24 + ftw, baseTop + 8, 60, 26), std::to_wstring(featured.size()), 11.0f, Hex(0x8A8A8A), 400, false, Align::Near, Align::Center);
        DrawIcon(g, hubFeaturedOpen ? Icon::ChevronDown : Icon::ChevronRight, R(Cx(chev) - 6, Cy(chev) - 6, 12, 12),
                 chHot ? Col::Text : Hex(0x8A8A8A), 1.6f);
        AddHit(ActHubFeaturedToggle, 0, ClipTo(R(panelX, baseTop, panelW, 42), view));

        if (hubFeaturedOpen) {
            const float pad = 16.0f, gap = 12.0f;
            const float fw = (panelW - pad * 2 - gap * 3) / 4.0f;
            const float fthumbH = 126.0f;
            const float fy = baseTop + 46.0f;
            for (size_t i = 0; i < featured.size() && i < 4; ++i) {
                const int hi = featured[i];
                thumbIndices.push_back(hi);
                const HubScript& s = hub[static_cast<size_t>(hi)];
                const float fx = panelX + pad + static_cast<float>(i) * (fw + gap);
                RectF thumb = R(fx, fy, fw, fthumbH);
                DrawThumbArt(g, thumb, s);
                DrawThumbBadges(g, thumb, s);

                RectF cardHit = ClipTo(R(fx, fy, fw, fthumbH + 68.0f), view);
                bool over = InRect(cardHit, mx, my);

                float tagY = fy + fthumbH + 8.0f;
                g.Text(R(fx, tagY, fw, 16), s.sourceTag, 11.0f, Hex(0x8A8A8A), 400, false, Align::Near, Align::Center, true);
                g.Text(R(fx, tagY + 17, fw, 18), s.title, 12.0f, over ? Hex(0xFFFFFF) : Col::Text, 600, false, Align::Near, Align::Center, true);

                float statY = tagY + 39.0f;
                DrawIcon(g, Icon::Eye, R(fx, statY + 2, 12, 12), Hex(0x8A8A8A), 1.4f);
                std::wstring views = std::to_wstring(s.views);
                g.Text(R(fx + 16, statY, 70, 16), views, 11.0f, Hex(0x8A8A8A), 400, false, Align::Near, Align::Center);
                float vw = g.MeasureW(views, 11.0f, 400, false);
                DrawIcon(g, Icon::Heart, R(fx + 23 + vw, statY + 2, 12, 12), Hex(0x8A8A8A), 1.4f);
                g.Text(R(fx + 39 + vw, statY, 70, 16), std::to_wstring(s.likes), 11.0f, Hex(0x8A8A8A), 400, false, Align::Near, Align::Center);

                RectF copyR = R(fx + fw - 18, statY - 2, 18, 20);
                RectF playR = R(fx + fw - 42, statY - 2, 18, 20);
                bool ph = InRect(ClipTo(playR, view), mx, my);
                bool ch = InRect(ClipTo(copyR, view), mx, my);
                DrawIcon(g, Icon::Play, R(playR.left + 3, statY + 3, 11, 11), ph ? Col::Text : Hex(0xBDBDBD), 1.4f);
                DrawIcon(g, Icon::Copy, R(copyR.left + 2, statY + 3, 11, 11), ch ? Col::Text : Hex(0x9A9A9A), 1.4f);
                AddHit(ActHubPlay, hi, ClipTo(R(fx, fy, fw, fthumbH), view));
                AddHit(ActHubPlay, hi, ClipTo(R(fx, tagY + 15, fw - 50, 22), view));
                AddHit(ActHubCopy, hi, ClipTo(copyR, view));
                AddHit(ActHubPlay, hi, ClipTo(playR, view));
            }
        }
    }

    // ---------------- lower grid ----------------
    const float cellGap = 12.0f;
    const float cellW = (panelW - cellGap * 3.0f) / 4.0f;
    const float thumbH = 150.0f;
    const float cellH = 236.0f;
    int rowCount = static_cast<int>((rest.size() + 3) / 4);

    if (list.empty()) {
        g.Text(R(panelX, gridTop + 8, panelW, 24),
               hubBusy ? L"Loading scripts\u2026" : L"No scripts match your search or filters.",
               12.0f, Hex(0x8A8A8A), 400, false, Align::Center, Align::Center);
    }

    // Only materialize cards intersecting the viewport (plus one row of
    // overscan). Drawing offscreen cards would decode every cached thumbnail
    // into a D2D bitmap and balloon memory on large ScriptBlox catalogs.
    if (!rest.empty()) {
        const int firstRow =
            std::clamp(static_cast<int>(std::floor((view.top - gridTop) / cellH)) - 1, 0, std::max(0, rowCount - 1));
        const int lastRow =
            std::clamp(static_cast<int>(std::floor((view.bottom - gridTop) / cellH)) + 1, 0, std::max(0, rowCount - 1));
        const size_t kBegin = static_cast<size_t>(firstRow) * 4;
        const size_t kEnd = std::min(rest.size(), static_cast<size_t>(lastRow + 1) * 4);
        for (size_t k = kBegin; k < kEnd; ++k) {
        const int hi = rest[k];
        thumbIndices.push_back(hi);
        const HubScript& s = hub[static_cast<size_t>(hi)];
        int row = static_cast<int>(k) / 4;
        int col = static_cast<int>(k) % 4;
        float x = panelX + col * (cellW + cellGap);
        float cellTop = gridTop + row * cellH;
        RectF thumb = R(x, cellTop, cellW, thumbH);
        DrawThumbArt(g, thumb, s);
        DrawThumbBadges(g, thumb, s);

        float tagY = cellTop + thumbH + 7.0f;
        float titleY = tagY + 17.0f;
        float statY = titleY + 22.0f;
        RectF titleR = R(x, titleY, cellW, 18);
        bool over = InRect(ClipTo(R(x, cellTop, cellW, cellH - 14), view), mx, my);
        g.Text(R(x, tagY, cellW, 16), s.sourceTag, 11.0f, Hex(0x8A8A8A), 400, false, Align::Near, Align::Center, true);
        g.Text(titleR, s.title, 12.0f, over ? Hex(0xFFFFFF) : Col::Text, 600, false, Align::Near, Align::Center, true);

        DrawIcon(g, Icon::Eye, R(x, statY + 2, 12, 12), Hex(0x8A8A8A), 1.4f);
        std::wstring views = std::to_wstring(s.views);
        g.Text(R(x + 16, statY, 60, 16), views, 11.0f, Hex(0x8A8A8A), 400, false, Align::Near, Align::Center, true);
        float vw = g.MeasureW(views, 11.0f, 400, false);
        DrawIcon(g, Icon::Heart, R(x + 23 + vw, statY + 2, 12, 12), Hex(0x8A8A8A), 1.4f);
        g.Text(R(x + 39 + vw, statY, 60, 16), std::to_wstring(s.likes), 11.0f, Hex(0x8A8A8A), 400, false, Align::Near, Align::Center);

        RectF copyR = R(x + cellW - 18, statY - 2, 18, 20);
        RectF playR = R(x + cellW - 42, statY - 2, 18, 20);
        bool ph = InRect(ClipTo(playR, view), mx, my);
        bool ch = InRect(ClipTo(copyR, view), mx, my);
        DrawIcon(g, Icon::Play, R(playR.left + 3, statY + 3, 11, 11), ph ? Col::Text : Hex(0xBDBDBD), 1.4f);
        DrawIcon(g, Icon::Copy, R(copyR.left + 2, statY + 3, 11, 11), ch ? Col::Text : Hex(0x9A9A9A), 1.4f);

        AddHit(ActHubPlay, hi, ClipTo(R(x, cellTop, cellW, thumbH), view));
        AddHit(ActHubPlay, hi, ClipTo(titleR, view));
        AddHit(ActHubCopy, hi, ClipTo(copyR, view));
        AddHit(ActHubPlay, hi, ClipTo(playR, view));
        }
    }

    g.PopClip();

    // scroll range + thumb
    const float featuredBlock = showFeatured ? panelH + 14.0f : 0.0f;
    float contentH = featuredBlock + (rest.empty() ? 36.0f : rowCount * cellH) + 18.0f;
    hubMaxScroll = std::max(0.0f, contentH + 6.0f - H(view));
    hubScroll = std::clamp(hubScroll, 0.0f, hubMaxScroll);
    if (hubMaxScroll > 1.0f) {
        float trackH = H(view) - 16.0f;
        float thumbSize = std::max(36.0f, trackH * (H(view) / (contentH + 6.0f)));
        float ty = view.top + 8.0f + (trackH - thumbSize) * (hubScroll / hubMaxScroll);
        g.FillRound(R(contentR - 12, ty, 4.0f, thumbSize), 2.0f, Color{ 0.0f, 0.0f, 0.0f, 0.12f });
    }

    // The catalog is prefetched in the background from the first ScriptBlox
    // fetch, so scrolling never blocks on a 20-at-a-time page request.
    hubLock.unlock();
    if (!thumbIndices.empty())
        QueueHubThumbnails(thumbIndices);
}

// =====================================================================
// Versions & launchers
// =====================================================================

void App::RenderVersions(Gfx& g) {
    float left = AppLeft(*this);
    float top = Metrics::TitleH;
    float bottom = AppBottom(*this);
    float sideW = 220.0f;
    float sideR = left + sideW;
    verListArea = RectF{};
    verListMaxScroll = 0.0f;

    g.FillRect(R(sideR - 1.0f, top, 1.0f, bottom - top), Col::Line);

    // Segmented tabs
    RectF seg = R(left + 14, top + 16, 196, 32);
    g.FillRound(seg, 10.0f, Color{ 0.07f, 0.07f, 0.07f, 0.65f });
    g.StrokeRound(seg, 10.0f, Hex(0x262626), 1.0f);
    const wchar_t* tabNames[2] = { L"Versions", L"Launchers" };
    const Icon tabIcons[2] = { Icon::Download, Icon::LayoutGrid };
    for (int i = 0; i < 2; ++i) {
        RectF tr = R(seg.left + 3.0f + i * 95.0f, seg.top + 3.0f, 95.0f, 26.0f);
        bool active = verTab == i;
        bool hot = Hover(tr);
        if (active) g.FillRound(tr, 7.0f, Hex(0x232323));
        else if (hot) g.FillRound(tr, 7.0f, Color{ 0.0f, 0.0f, 0.0f, 0.035f });
        Color c = active ? Col::Text : (hot ? Hex(0xCFCFCF) : Hex(0x7C7C7C));
        DrawIcon(g, tabIcons[i], R(tr.left + 16, Cy(tr) - 6, 12, 12), c, 1.6f);
        g.Text(R(tr.left + 34, tr.top, 60, 26), tabNames[i], 12.0f, c, active ? 600 : 500, false, Align::Near, Align::Center);
        AddHit(ActVerTab, i, tr);
    }

    auto versionRunning = [&](const std::wstring& version) {
        std::wstring hash = version;
        if (hash.rfind(L"version-", 0) == 0) hash = hash.substr(8);
        return std::any_of(processes.begin(), processes.end(), [&](const RobloxProcess& p) {
            return p.versionHash == hash;
        });
    };
    int runningInstalled = 0;
    for (const std::wstring& version : installedVersions) {
        if (versionRunning(version)) ++runningInstalled;
    }
    const int installedCount = static_cast<int>(installedVersions.size());
    const int idleInstalled = installedCount - runningInstalled;
    const std::vector<std::wstring> filtered = FilteredVersions();

    float sx = left + 22.0f;
    if (verTab == 0) {
        auto heading = [&](float off, const wchar_t* text) {
            g.TextSpaced(R(sx, top + off - 9.0f, 190, 18), text, 10.5f, Hex(0x8A8A8A), 600, 0.08f, Align::Near, Align::Center);
        };
        auto sideRow = [&](float off, const wchar_t* label, Icon icon, int count, bool active, int act, int arg, bool checkboxRow, bool checked, Color iconTint) {
            RectF r = R(left + 8, top + off - 15.0f, sideW - 16, 30);
            bool hot = Hover(r);
            if (active) {
                g.FillRound(R(left + 2, top + off - 12.0f, 2.5f, 24), 1.25f, Col::Text);
            } else if (hot) {
                g.FillRound(r, 7.0f, Color{ 0.0f, 0.0f, 0.0f, 0.03f });
            }
            if (checkboxRow) {
                RectF cb = R(left + 22, top + off - 7.0f, 14, 14);
                if (checked) {
                    g.FillRound(cb, 4.0f, Col::Text);
                    DrawIcon(g, Icon::Check, R(cb.left + 2, cb.top + 2, 10, 10), Hex(0x121212), 1.8f);
                } else {
                    g.StrokeRound(cb, 4.0f, Hex(0x4A4A4A), 1.3f);
                }
                g.Text(R(left + 46, r.top, 150, 30), label, 12.5f, checked ? Col::Text : Hex(0xBDBDBD), 400, false, Align::Near, Align::Center);
            } else {
                DrawIcon(g, icon, R(left + 22, top + off - 7.0f, 14, 14), active ? Col::Text : iconTint, 1.6f);
                g.Text(R(left + 46, r.top, 130, 30), label, 11.5f, active ? Col::Text : Hex(0xBDBDBD), active ? 600 : 400, false, Align::Near, Align::Center);
                g.Text(R(r.right - 36, r.top, 28, 30), std::to_wstring(count), 11.5f, active ? Hex(0xBDBDBD) : Hex(0x7C7C7C), 400, false, Align::Far, Align::Center);
            }
            AddHit(act, arg, r);
        };
        heading(80, L"FILTER BY LAUNCHER");
        sideRow(111, L"All launchers", Icon::LayoutGrid, installedCount, verSideSel == 0, ActVerFilter, 0, false, false, Hex(0xBDBDBD));
        heading(160, L"AURION V1");
        sideRow(192, L"All versions", Icon::LayoutGrid, installedCount, verSideSel == 1, ActVerFilter, 1, false, false, Hex(0xBDBDBD));
        sideRow(228, L"Running builds", Icon::LayoutGrid, runningInstalled, verSideSel == 2, ActVerFilter, 2, false, false, Hex(0x7C7C7C));
        sideRow(264, L"Idle builds", Icon::LayoutGrid, idleInstalled, verSideSel == 3, ActVerFilter, 3, false, false, Hex(0x7C7C7C));
        heading(312, L"SHOW ONLY");
        sideRow(346, L"Running", Icon::LayoutGrid, runningInstalled, false, ActVerCheck, 0, true, verRunning, Hex(0x7C7C7C));
        sideRow(378, L"Latest", Icon::LayoutGrid, 0, false, ActVerCheck, 1, true, verLatest, Hex(0x7C7C7C));

        // Bottom actions
        g.TextSpaced(R(sx, bottom - 106, 190, 16), L"ACTIONS", 10.5f, Hex(0x8A8A8A), 600, 0.08f, Align::Near, Align::Center);
        const wchar_t* actionNames[2] = { L"Refresh", L"Kill Roblox" };
        const Icon actionIcons[2] = { Icon::Refresh, Icon::Square };
        for (int i = 0; i < 2; ++i) {
            RectF r = R(left + 8, bottom - 84 + i * 36.0f, sideW - 16, 30);
            bool hot = Hover(r);
            if (hot) g.FillRound(r, 7.0f, Color{ 0.0f, 0.0f, 0.0f, 0.035f });
            Color c = hot ? Col::Text : Hex(0xBDBDBD);
            DrawIcon(g, actionIcons[i], R(left + 22, Cy(r) - 7, 14, 14), c, 1.5f);
            g.Text(R(left + 46, r.top, 140, 30), actionNames[i], 12.5f, c, 400, false, Align::Near, Align::Center);
            AddHit(i == 0 ? ActVerRefresh : ActVerKill, 0, r);
        }
    } else {
        g.TextSpaced(R(sx, top + 80, 190, 16), L"LAUNCHERS", 10.5f, Hex(0x8A8A8A), 600, 0.08f, Align::Near, Align::Center);
        g.Text(R(sx, top + 100, 182, 18), L"roblox launchers \u00b7 0 installed \u00b7 0 available", 11.5f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
        g.Text(R(sx, top + 132, 180, 18), L"Launcher clients wrap Roblox with extra", 12.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
        g.Text(R(sx, top + 150, 180, 18), L"features. Install one, then pick it when", 12.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
        g.Text(R(sx, top + 168, 180, 18), L"downloading a version.", 12.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
        g.Text(R(left + 8, top + 270, sideW - 16, 22), L"No launcher clients here", 12.5f, Hex(0x8A8A8A), 500, false, Align::Center, Align::Center);
    }

    // ---------------- content ----------------
    float cx0 = sideR + 20.0f;
    RectF searchR = R(cx0, top + 6, winW - cx0 - 92, 32);
    DrawSearchField(g, versionsSearch, verTab == 0 ? L"Search version hash..." : L"Search launchers...", searchR,
                    focus == Focus::VersionsSearch, 12.5f, false, caretResetTick);
    AddHit(ActVerSearch, 0, searchR);
    iBeamRects.push_back(searchR);
    g.Text(R(winW - 110, top + 6, 96, 32), std::to_wstring(installedCount) + L" installed", 11.5f, Hex(0x7C7C7C), 400, false, Align::Far, Align::Center);

    float cardX = sideR + 99.0f;
    float cardRight = winW - 60.0f;
    float cardW = std::max(360.0f, cardRight - cardX);

    if (verTab == 0) {
        // Info cards
        float infoY = top + 80.0f;
        float infoW = (cardW - 24.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            RectF c = R(cardX + i * (infoW + 12.0f), infoY, infoW, 58.0f);
            bool amber = (i == 2 && installedVersions.empty());
            g.FillRound(c, 10.0f, Hex(0x1A1A1A));
            g.StrokeRound(c, 10.0f, amber ? Color{ 0.38f, 0.38f, 0.38f, 0.40f } : Hex(0x262626), 1.0f);
            const wchar_t* labels[3] = { L"AURION V1 SUPPORTS", L"ROBLOX LIVE", L"YOUR SETUP" };
            g.TextSpaced(R(c.left + 14, c.top + 9, infoW - 24, 14), labels[i], 10.0f, Hex(0x8A8A8A), 600, 0.08f, Align::Near, Align::Center);
            if (i == 0) {
                g.Text(R(c.left + 14, c.top + 26, infoW - 24, 22), L"0.751.0.40490", 12.5f, Col::Text, 700, false, Align::Near, Align::Center);
            } else if (i == 1) {
                g.Text(R(c.left + 14, c.top + 26, infoW - 24, 22), L"\u2014", 12.5f, Col::Text, 700, false, Align::Near, Align::Center);
            } else {
                bool ready = !installedVersions.empty();
                if (ready) DrawIcon(g, Icon::Check, R(c.left + 12, c.top + 30, 12, 12), Col::Success, 1.9f);
                else DrawIcon(g, Icon::Warning, R(c.left + 12, c.top + 30, 12, 12), Col::Warning, 1.6f);
                g.Text(R(c.left + 30, c.top + 26, infoW - 90, 22), ready ? L"Compatible build ready" : L"No compatible build", 12.0f, Col::Text, 600, false, Align::Near, Align::Center, true);
                std::wstring btnLabel = ready ? L"Manage" : L"Get it";
                float bw = g.MeasureW(btnLabel, 11.5f, 600, false);
                RectF gb = R(c.right - bw - 28, c.top + 24, bw + 20, 24);
                bool bh = Hover(gb);
                if (bh) g.FillRound(gb, 6.0f, Color{ 0.0f, 0.0f, 0.0f, 0.06f });
                g.Text(gb, btnLabel, 11.5f, bh ? Hex(0xFFFFFF) : Col::Text, 600, false, Align::Center, Align::Center);
                AddHit(ActVerGetIt, 0, gb);
            }
        }

        // Install section
        g.Text(R(cardX, top + 168, cardW, 20), L"Install a Roblox version", 13.0f, Col::Text, 600, false, Align::Near, Align::Center);

        float rowY = top + 200.0f;
        float btnW = 112.0f;
        RectF inputR = R(cardX, rowY, cardW - btnW - 10.0f, 36.0f);
        bool inFocus = focus == Focus::VersionsInput;
        g.FillRound(inputR, 10.0f, Hex(0x1A1A1A));
        g.StrokeRound(inputR, 10.0f, inFocus ? Hex(0x3D3D3D) : Hex(0x262626), 1.0f);
        if (versionsInput.empty()) {
            g.Text(R(inputR.left + 14, inputR.top, W(inputR) - 28, 36), L"version-...", 13.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
            if (inFocus) {
                uint64_t now = GetTickCount64();
                if (((now - caretResetTick) % 1060) < 560) g.FillRect(R(inputR.left + 14, Cy(inputR) - 9, 1.5f, 18), Col::Text);
            }
        } else {
            g.Text(R(inputR.left + 14, inputR.top, W(inputR) - 28, 36), versionsInput, 13.0f, Col::Text, 400, true, Align::Near, Align::Center, true);
            if (inFocus) {
                float tw = g.MeasureW(versionsInput, 13.0f, 400, true);
                uint64_t now = GetTickCount64();
                if (((now - caretResetTick) % 1060) < 560 && tw < W(inputR) - 34) g.FillRect(R(inputR.left + 15 + tw, Cy(inputR) - 9, 1.5f, 18), Col::Text);
            }
        }
        AddHit(ActVerInput, 0, inputR);
        iBeamRects.push_back(inputR);

        RectF dl = R(inputR.right + 10.0f, rowY, btnW, 36.0f);
        bool dlEnabled = !versionsInput.empty();
        bool dlHot = dlEnabled && Hover(dl);
        g.FillRound(dl, 10.0f, dlEnabled ? (dlHot ? Hex(0xFFFFFF) : Col::Text) : Hex(0x262626));
        Color dlc = dlEnabled ? Hex(0x121212) : Hex(0x7C7C7C);
        DrawIcon(g, Icon::Download, R(dl.left + 18, Cy(dl) - 7, 14, 14), dlc, 1.7f);
        g.Text(R(dl.left + 38, dl.top, 70, 36), L"Download", 12.5f, dlc, 600, false, Align::Near, Align::Center);
        AddHit(ActVerDownload, 0, dl);

        // Presets
        float py = top + 248.0f;
        g.Text(R(cardX, py, 60, 20), L"Presets:", 12.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
        float pw = g.MeasureW(L"Presets:", 12.0f, 400, false);
        RectF presetR = R(cardX + pw + 8, py - 4, 112, 28);
        bool presetHot = Hover(presetR);
        g.Text(R(presetR.left + 4, py, 120, 20), L"Recommended", 12.0f, presetHot ? Hex(0xFFFFFF) : Hex(0xC8C8C8), 500, false, Align::Near, Align::Center);
        if (presetHot) g.FillRect(R(presetR.left + 4, py + 18, g.MeasureW(L"Recommended", 12.0f, 500, false), 1.0f), Hex(0x8A8A8A));
        AddHit(ActVerPreset, 0, presetR);

        // Installed versions: full filtered list, scrollable in place.
        DrawIcon(g, Icon::Archive, R(cardX, top + 301, 13, 13), Hex(0x8A8A8A), 1.5f);
        g.TextSpaced(R(cardX + 20, top + 298, 300, 20), L"INSTALLED VERSIONS", 10.5f, Hex(0x8A8A8A), 600, 0.08f, Align::Near, Align::Center);
        if (!installedVersions.empty()) {
            std::wstring filterNote = std::to_wstring(filtered.size()) + L" of " + std::to_wstring(installedCount);
            g.Text(R(cardX + cardW - 130, top + 298, 130, 20), filterNote, 10.5f, Hex(0x7C7C7C), 400, false, Align::Far, Align::Center);
        }
        const float panelTop = top + 332.0f;
        const float panelH = std::max(110.0f, bottom - 16.0f - panelTop);
        RectF panel = R(cardX, panelTop, cardW, panelH);
        g.FillRound(panel, 14.0f, Color{ 0.0f, 0.0f, 0.0f, 0.012f });
        g.StrokeRound(panel, 14.0f, Hex(0x242424), 1.0f);
        if (installedVersions.empty()) {
            DrawIcon(g, Icon::Archive, R(Cx(panel) - 11, panel.top + 54, 22, 22), Hex(0x8A8A8A), 1.5f);
            g.Text(R(panel.left, panel.top + 88, W(panel), 22), L"No Roblox versions installed yet", 13.0f, Hex(0xC8C8C8), 500, false, Align::Center, Align::Center);
            g.Text(R(panel.left, panel.top + 114, W(panel), 20), L"Install a version above to continue.", 12.0f, Hex(0x7C7C7C), 400, false, Align::Center, Align::Center);
        } else if (filtered.empty()) {
            DrawIcon(g, Icon::Archive, R(Cx(panel) - 11, panel.top + 54, 22, 22), Hex(0x8A8A8A), 1.5f);
            g.Text(R(panel.left, panel.top + 88, W(panel), 22), L"No versions match the current filters", 13.0f, Hex(0xC8C8C8), 500, false, Align::Center, Align::Center);
            g.Text(R(panel.left, panel.top + 114, W(panel), 20), L"Adjust the search box or sidebar filters.", 12.0f, Hex(0x7C7C7C), 400, false, Align::Center, Align::Center);
        } else {
            const float rowH = 42.0f;
            const float rowPad = 6.0f;
            const float rowPitch = rowH + rowPad;
            const float contentH = static_cast<float>(filtered.size()) * rowPitch + rowPad;
            verListArea = R(panel.left + 8.0f, panel.top + 8.0f, W(panel) - 16.0f, H(panel) - 16.0f);
            verListMaxScroll = std::max(0.0f, contentH - H(verListArea));
            verListScroll = std::clamp(verListScroll, 0.0f, verListMaxScroll);

            g.PushClip(verListArea);
            float ry = verListArea.top + rowPad - verListScroll;
            for (size_t i = 0; i < filtered.size(); ++i) {
                const std::wstring& version = filtered[i];
                RectF rowR = R(panel.left + 14.0f, ry, W(panel) - 28.0f, rowH);
                if (rowR.bottom >= verListArea.top && rowR.top <= verListArea.bottom) {
                    const bool running = versionRunning(version);
                    const bool latest = !installedVersions.empty() && version == installedVersions.front();
                    const bool hot = Hover(ClipTo(rowR, verListArea));
                    g.FillRound(rowR, 9.0f, hot ? Hex(0x202020) : Hex(0x1A1A1A));
                    DrawIcon(g, Icon::Archive, R(rowR.left + 12, Cy(rowR) - 7, 14, 14),
                             running ? Col::Success : Hex(0xBDBDBD), 1.5f);
                    g.Text(R(rowR.left + 36, rowR.top, W(rowR) - 180, rowH), version, 12.5f, Col::Text, 500, true,
                           Align::Near, Align::Center, true);
                    std::wstring chipText = running ? L"Running" : (latest ? L"Latest" : L"Installed");
                    float cw = std::max(64.0f, g.MeasureW(chipText, 10.5f, 600, false) + 18.0f);
                    RectF chip = R(rowR.right - cw - 10.0f, Cy(rowR) - 10.0f, cw, 20.0f);
                    g.FillRound(chip, 10.0f, Color{ 0.2f, 0.2f, 0.2f, 0.12f });
                    g.Text(chip, chipText, 10.5f, running ? Col::Success : Col::Text3, 600, false, Align::Center, Align::Center);
                }
                ry += rowPitch;
            }
            g.PopClip();
            if (verListMaxScroll > 1.0f) {
                const float trackH = std::max(20.0f, H(verListArea) - 8.0f);
                const float thumbH = std::max(28.0f, trackH * std::clamp(H(verListArea) / contentH, 0.12f, 1.0f));
                const float frac = verListMaxScroll > 0.0f ? verListScroll / verListMaxScroll : 0.0f;
                const float ty = verListArea.top + 4.0f + (trackH - thumbH) * frac;
                g.FillRound(R(panel.right - 8.0f, ty, 3.5f, thumbH), 1.75f, Color{ 0.0f, 0.0f, 0.0f, 0.16f });
            }
        }
    } else {
        // Launchers tab content
        float infoY = top + 80.0f;
        RectF info = R(cardX, infoY, cardW, 138);
        g.FillRound(info, 14.0f, Hex(0x1A1A1A));
        g.StrokeRound(info, 14.0f, Hex(0x262626), 1.0f);
        g.Text(R(info.left + 18, info.top + 16, W(info) - 36, 22), L"Launcher clients", 14.0f, Col::Text, 600, false, Align::Near, Align::Center);
        g.Text(R(info.left + 18, info.top + 44, W(info) - 36, 20), L"Launcher clients wrap Roblox with extra features. Install one, then pick it when downloading a version.", 12.0f, Hex(0x9A9A9A), 400, false, Align::Near, Align::Center, true);
        g.Text(R(info.left + 18, info.top + 70, W(info) - 36, 20), L"roblox launchers \u00b7 0 installed \u00b7 0 available", 11.5f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
        g.FillRect(R(info.left + 18, info.top + 100, W(info) - 36, 1.0f), Col::Line);
        g.Text(R(info.left + 18, info.top + 108, W(info) - 36, 20), L"Supported launchers: Bloxstrap, Fishstrap, Froststrap, Voidstrap, Exploitstrap", 11.5f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center, true);

        RectF panel = R(cardX, top + 236, cardW, 192);
        g.FillRound(panel, 14.0f, Color{ 0.0f, 0.0f, 0.0f, 0.012f });
        g.StrokeRound(panel, 14.0f, Hex(0x242424), 1.0f);
        DrawIcon(g, Icon::LayoutGrid, R(Cx(panel) - 11, panel.top + 62, 22, 22), Hex(0x8A8A8A), 1.5f);
        g.Text(R(panel.left, panel.top + 96, W(panel), 22), L"No launcher clients here", 13.0f, Hex(0xC8C8C8), 500, false, Align::Center, Align::Center);
        g.Text(R(panel.left, panel.top + 122, W(panel), 20), L"Install one to manage it from Aurion V1.", 12.0f, Hex(0x7C7C7C), 400, false, Align::Center, Align::Center);
    }
}

// =====================================================================
// Roblox Accounts
// =====================================================================

void App::RenderAccounts(Gfx& g) {
    float left = AppLeft(*this);
    float top = Metrics::TitleH;
    float bottom = AppBottom(*this);
    float x0 = left + 16.0f;
    accListArea = RectF{};
    accListMaxScroll = 0.0f;
    accContentRect = RectF{ 0, 0, 0, 0 };

    // ---- header ----
    float headerH = 64.0f;
    RectF ic = R(x0, top + 15.0f, 34, 34);
    g.Circle(Cx(ic), Cy(ic), 17.0f, Hex(0x1A1A1A));
    g.Ring(Cx(ic), Cy(ic), 16.5f, Hex(0x2A2A2A), 1.0f);
    DrawIcon(g, Icon::User, R(Cx(ic) - 8, Cy(ic) - 8, 16, 16), Hex(0xC8C8C8), 1.6f);
    g.Text(R(x0 + 46, top + 14, 420, 22), L"Roblox Accounts", 15.0f, Col::Text, 700, false, Align::Near, Align::Center);
    g.Text(R(x0 + 46, top + 36, 480, 18), L"Launch separate Roblox sessions from one place", 12.0f, Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);

    // right-side controls
    float addW = 124.0f, addH = 34.0f;
    RectF addR = R(winW - 16.0f - addW, top + 15.0f, addW, addH);
    bool addHot = Hover(addR);
    g.FillRound(addR, 8.0f, addHot ? Hex(0xFFFFFF) : Col::Text);
    DrawIcon(g, Icon::Plus, R(addR.left + 13, Cy(addR) - 6, 13, 13), Hex(0x121212), 1.8f);
    g.Text(R(addR.left + 31, addR.top, 88, 34), L"Add account", 12.5f, Hex(0x121212), 600, false, Align::Near, Align::Center);
    AddHit(ActAccAdd, 0, addR);

    RectF refR = R(addR.left - 10.0f - 34.0f, top + 15.0f, 34, 34);
    bool refHot = Hover(refR);
    if (refHot) g.FillRound(refR, 8.0f, Hex(0x1A1A1A));
    DrawIcon(g, Icon::Refresh, R(Cx(refR) - 7, Cy(refR) - 7, 14, 14), refHot ? Col::Text : Hex(0x9A9A9A), 1.6f);
    AddHit(ActAccRefresh, 0, refR);

    float miW = 138.0f, miH = 32.0f;
    RectF miR = R(refR.left - 10.0f - miW, top + 16.0f, miW, miH);
    bool miHot = Hover(miR);
    g.FillRound(miR, 9.0f, Color{ 0.07f, 0.07f, 0.07f, 0.6f });
    g.StrokeRound(miR, 9.0f, miHot ? Hex(0x3A3A3A) : Hex(0x262626), 1.0f);
    g.Text(R(miR.left + 12, miR.top, 92, miH), L"Multi-instance", 12.0f, Hex(0xBDBDBD), 400, false, Align::Near, Align::Center);
    DrawToggle(g, R(miR.right - 42, Cy(miR) - 9, 32, 18), multiInstance);
    AddHit(ActAccMulti, 0, miR);

    g.FillRect(R(left, top + headerH, winW - left, 1.0f), Col::Line);

    // ---- second row ----
    float row2Y = top + headerH + 1.0f;
    float row2H = 46.0f;
    float cy2 = row2Y + row2H * 0.5f;
    const wchar_t* sortLabels[3] = { L"Recently used", L"Name (A\u2013Z)", L"Last launched" };
    float sortW = 130.0f;
    RectF sortR = R(winW - 16.0f - sortW, cy2 - 16.0f, sortW, 32.0f);
    bool sortHot = Hover(sortR);
    g.FillRound(sortR, 8.0f, Hex(0x1A1A1A));
    g.StrokeRound(sortR, 8.0f, sortHot ? Hex(0x3A3A3A) : Hex(0x262626), 1.0f);
    g.Text(R(sortR.left + 12, sortR.top, sortW - 34, 32), sortLabels[accSort % 3], 12.0f, Hex(0xBDBDBD), 400, false, Align::Near, Align::Center);
    DrawIcon(g, Icon::ChevronDown, R(sortR.right - 22, Cy(sortR) - 5, 10, 10), Hex(0x8A8A8A), 1.6f);
    AddHit(ActAccSort, 0, sortR);

    float filtW = 176.0f;
    RectF filtR = R(sortR.left - 10.0f - filtW, cy2 - 16.0f, filtW, 32.0f);
    g.FillRound(filtR, 8.0f, Color{ 0.07f, 0.07f, 0.07f, 0.5f });
    g.StrokeRound(filtR, 8.0f, Hex(0x262626), 1.0f);
    const wchar_t* filtNames[4] = { L"All", L"Running", L"Idle", L"Attention" };
    float segW[4] = { 40.0f, 56.0f, 42.0f, 68.0f };
    float fxs = filtR.left + 2.0f;
    for (int i = 0; i < 4; ++i) {
        RectF sr = R(fxs, filtR.top + 2.0f, segW[i], 28.0f);
        bool active = accFilter == i;
        bool hot = Hover(sr);
        if (active) g.FillRound(sr, 6.0f, Hex(0x232323));
        g.Text(sr, filtNames[i], 11.5f, active ? Col::Text : (hot ? Hex(0xD0D0D0) : Hex(0x7C7C7C)), active ? 600 : 400, false, Align::Center, Align::Center);
        AddHit(ActAccFilter, i, sr);
        fxs += segW[i];
    }

    RectF searchR = R(x0, cy2 - 16.0f, filtR.left - 10.0f - x0, 32.0f);
    DrawSearchField(g, accountsSearch, L"Search accounts", searchR, focus == Focus::AccountsSearch, 12.5f, false, caretResetTick);
    AddHit(ActAccSearch, 0, searchR);
    iBeamRects.push_back(searchR);

    g.FillRect(R(left, row2Y + row2H, winW - left, 1.0f), Col::Line);

    // ---- body: real local account list, or a truthful empty state ----
    float bodyTop = row2Y + row2H + 1.0f;
    float bodyBottom = bottom - 36.0f;
    float bcx = left + (winW - left) * 0.5f;
    float bcy = bodyTop + (bodyBottom - bodyTop) * 0.46f;
    const std::vector<int> filteredAccounts = FilteredAccounts();
    int runningCount = 0;
    if (!processes.empty() && !activeAccount.empty()) {
        for (const AccountEntry& a : accounts)
            if (a.name == activeAccount) { ++runningCount; break; }
    }

    auto drawEmptyState = [&](const wchar_t* title, const wchar_t* hint, bool offerAdd) {
        g.Circle(bcx, bcy - 42.0f, 26.0f, Hex(0x1A1A1A));
        g.Ring(bcx, bcy - 42.0f, 25.5f, Hex(0x2A2A2A), 1.0f);
        DrawIcon(g, Icon::User, R(bcx - 12, bcy - 54.0f, 24, 24), Hex(0x8A8A8A), 1.5f);
        g.Text(R(left, bcy - 2.0f, winW - left, 24), title, 15.0f, Col::Text, 600, false, Align::Center, Align::Center);
        g.Text(R(left, bcy + 24.0f, winW - left, 20), hint, 12.5f, Hex(0x7C7C7C), 400, false, Align::Center, Align::Center);
        if (offerAdd) {
            RectF addBtn2 = R(bcx - 62, bcy + 58.0f, 124, 32);
            bool ab2Hot = Hover(addBtn2);
            g.FillRound(addBtn2, 8.0f, ab2Hot ? Hex(0x222222) : Hex(0x1A1A1A));
            g.StrokeRound(addBtn2, 8.0f, ab2Hot ? Hex(0x3E3E3E) : Hex(0x2C2C2C), 1.0f);
            DrawIcon(g, Icon::Plus, R(addBtn2.left + 18, Cy(addBtn2) - 6, 12, 12), ab2Hot ? Col::Text : Hex(0xBDBDBD), 1.7f);
            g.Text(R(addBtn2.left + 35, addBtn2.top, 80, 32), L"Add account", 12.0f, ab2Hot ? Col::Text : Hex(0xBDBDBD), 500, false, Align::Near, Align::Center);
            AddHit(ActAccAdd, 0, addBtn2);
        }
    };

    if (accounts.empty()) {
        drawEmptyState(L"No accounts added", L"Add a Roblox account to launch separate sessions from one place.", true);
    } else {
        // Counts reflect what the active filter/search can actually show.
        g.Text(R(winW - 16.0f - 130.0f, bodyTop + 8.0f, 130.0f, 20.0f),
               std::to_wstring(filteredAccounts.size()) + L" of " + std::to_wstring(accounts.size()) + L" shown",
               10.5f, Hex(0x7C7C7C), 400, false, Align::Far, Align::Center);
        if (filteredAccounts.empty()) {
            const bool searching = !accountsSearch.empty() || accFilter != 0;
            drawEmptyState(searching ? L"No accounts match the current view" : L"No accounts in this view",
                           L"Clear the search or switch the filter to see all local profiles.", false);
        } else {
            const float rowH = 64.0f;
            const float rowPitch = 72.0f;
            const float pad = 6.0f;
            accContentRect = R(x0, bodyTop + 34.0f, winW - x0 - 16.0f, bodyBottom - (bodyTop + 34.0f));
            accListArea = R(accContentRect.left, accContentRect.top, W(accContentRect) - 14.0f, H(accContentRect));
            const float contentH = static_cast<float>(filteredAccounts.size()) * rowPitch + pad;
            accListMaxScroll = std::max(0.0f, contentH - H(accListArea));
            accListScroll = std::clamp(accListScroll, 0.0f, accListMaxScroll);

            g.PushClip(accListArea);
            float ry = accListArea.top + pad - accListScroll;
            for (size_t fi = 0; fi < filteredAccounts.size(); ++fi) {
                const int idx = filteredAccounts[fi];
                if (idx < 0 || idx >= static_cast<int>(accounts.size())) { ry += rowPitch; continue; }
                const AccountEntry& acct = accounts[static_cast<size_t>(idx)];
                RectF rowR = R(accListArea.left, ry, W(accListArea), rowH);
                if (rowR.bottom >= accListArea.top && rowR.top <= accListArea.bottom) {
                    RectF clipped = ClipTo(rowR, accListArea);
                    const bool hot = InRect(clipped, mx, my);
                    const bool active = acct.name == activeAccount;
                    const bool running = active && !processes.empty();
                    g.FillRound(rowR, 11.0f, hot ? Hex(0x1F1F1F) : Hex(0x191919));
                    g.StrokeRound(rowR, 11.0f, active ? Hex(0x3C3C3C) : Hex(0x252525), 1.0f);

                    g.Circle(rowR.left + 28.0f, Cy(rowR), 17.0f, Hex(0x222222));
                    DrawIcon(g, Icon::User, R(rowR.left + 20.0f, Cy(rowR) - 8.0f, 16, 16),
                             active ? Col::Text : Hex(0x9A9A9A), 1.5f);

                    const float textLeft = rowR.left + 56.0f;
                    const float buttonsReserve = 182.0f;
                    const float nameW = std::max(80.0f, W(rowR) - (textLeft - rowR.left) - buttonsReserve);
                    g.Text(R(textLeft, rowR.top + 12.0f, nameW, 22.0f), acct.name, 13.0f, Col::Text, 600,
                           false, Align::Near, Align::Center, true);
                    std::wstring sub = acct.id.empty() ? L"Local profile" : acct.id;
                    if (!acct.note.empty()) sub += L" \u00b7 " + acct.note;
                    g.Text(R(textLeft, rowR.top + 34.0f, nameW, 18.0f), sub, 11.5f, Hex(0x7C7C7C), 400,
                           false, Align::Near, Align::Center, true);

                    // Status chips sit before the action buttons.
                    float chipRight = rowR.right - 132.0f;
                    if (running) {
                        float cw = g.MeasureW(L"Running", 10.0f, 600, false) + 18.0f;
                        RectF chip = R(chipRight - cw, Cy(rowR) - 10.0f, cw, 20.0f);
                        g.FillRound(chip, 10.0f, Color{ 0.2f, 0.2f, 0.2f, 0.12f });
                        g.Text(chip, L"Running", 10.0f, Col::Success, 600, false, Align::Center, Align::Center);
                        chipRight -= cw + 6.0f;
                    }
                    if (active) {
                        float cw = g.MeasureW(L"Active", 10.0f, 600, false) + 18.0f;
                        RectF chip = R(chipRight - cw, Cy(rowR) - 10.0f, cw, 20.0f);
                        g.FillRound(chip, 10.0f, Hex(0x262626));
                        g.Text(chip, L"Active", 10.0f, Col::Text, 600, false, Align::Center, Align::Center);
                    }

                    // Remove button (rightmost) and Use / Active button.
                    RectF removeR = R(rowR.right - 42.0f, Cy(rowR) - 15.0f, 30.0f, 30.0f);
                    bool removeHot = InRect(ClipTo(removeR, accListArea), mx, my);
                    g.FillRound(removeR, 8.0f, removeHot ? Hex(0x2C1414) : Hex(0x222222));
                    DrawIcon(g, Icon::Trash, R(Cx(removeR) - 6.5f, Cy(removeR) - 6.5f, 13, 13),
                             removeHot ? Hex(0xF08080) : Hex(0x9A9A9A), 1.5f);
                    RectF removeHit = ClipTo(removeR, accListArea);
                    if (removeHit.right > removeHit.left && removeHit.bottom > removeHit.top)
                        AddHit(ActAccRemove, idx, removeHit);

                    RectF useR = R(removeR.left - 8.0f - 68.0f, Cy(rowR) - 15.0f, 68.0f, 30.0f);
                    bool useHot = !active && InRect(ClipTo(useR, accListArea), mx, my);
                    g.FillRound(useR, 8.0f, active ? Hex(0x232323) : (useHot ? Hex(0xFFFFFF) : Col::Text));
                    Color useCol = active ? Hex(0x8A8A8A) : Hex(0x121212);
                    g.Text(useR, active ? L"Active" : L"Use", 11.5f, useCol, 600, false, Align::Center, Align::Center);
                    if (!active) {
                        RectF useHit = ClipTo(useR, accListArea);
                        if (useHit.right > useHit.left && useHit.bottom > useHit.top)
                            AddHit(ActAccUse, idx, useHit);
                    }
                }
                ry += rowPitch;
            }
            g.PopClip();
            if (accListMaxScroll > 1.0f) {
                const float trackH = std::max(20.0f, H(accListArea) - 8.0f);
                const float thumbH = std::max(28.0f, trackH * std::clamp(H(accListArea) / contentH, 0.12f, 1.0f));
                const float frac = accListScroll / accListMaxScroll;
                const float ty = accListArea.top + 4.0f + (trackH - thumbH) * frac;
                g.FillRound(R(accContentRect.right - 4.0f, ty, 3.5f, thumbH), 1.75f, Color{ 0.0f, 0.0f, 0.0f, 0.16f });
            }
        }
    }

    // ---- footer strip ----
    float footY = bottom - 36.0f;
    g.FillRect(R(left, footY, winW - left, 1.0f), Col::Line);
    g.Circle(x0 + 4, footY + 18, 3.2f, runningCount > 0 ? Col::Success : Hex(0x5E5E5E));
    g.Text(R(x0 + 14, footY + 6, 120, 24), std::to_wstring(runningCount) + L" running", 11.5f,
           Hex(0x7C7C7C), 400, false, Align::Near, Align::Center);
    std::wstring activeNote = activeAccount.empty() ? L"\u00b7  No active account" : (L"\u00b7  Active: " + activeAccount);
    g.Text(R(x0 + 92, footY + 6, 360, 24), activeNote, 11.5f, Hex(0x5E5E5E), 400, false, Align::Near, Align::Center);
}
