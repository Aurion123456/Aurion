#include "app.h"
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <unordered_set>

namespace {

RectF ClipTo(const RectF& r, const RectF& bounds) {
    return RectF{ std::max(r.left, bounds.left), std::max(r.top, bounds.top),
                  std::min(r.right, bounds.right), std::min(r.bottom, bounds.bottom) };
}

bool IsKeyword(const std::wstring& w) {
    static const std::unordered_set<std::wstring> kw = {
        L"and", L"break", L"do", L"else", L"elseif", L"end", L"false", L"for", L"function", L"goto", L"if", L"in",
        L"local", L"nil", L"not", L"or", L"repeat", L"return", L"then", L"true", L"until", L"while", L"continue",
        L"export", L"type"
    };
    return kw.count(w) != 0;
}

bool IsBuiltin(const std::wstring& w) {
    static const std::unordered_set<std::wstring> bi = {
        L"game", L"workspace", L"script", L"print", L"require", L"pairs", L"ipairs", L"next", L"select", L"tick", L"wait",
        L"task", L"Instance", L"Vector3", L"Vector2", L"CFrame", L"Color3", L"Enum", L"UDim2", L"UDim", L"loadstring",
        L"getgenv", L"shared", L"math", L"table", L"string", L"os", L"pcall", L"xpcall", L"spawn", L"delay", L"warn",
        L"typeof", L"setclipboard", L"identifyexecutor", L"firetouchinterest", L"hookfunction", L"getrawmetatable",
        L"setreadonly", L"isreadonly", L"newcclosure", L"checkcaller", L"TweenInfo", L"RaycastParams", L"Random",
        L"DateTime", L"ColorSequence", L"NumberRange", L"BrickColor", L"settings", L"ReplicatedStorage", L"Players"
    };
    return bi.count(w) != 0;
}

struct Tok {
    int start;
    int len;
    Color color;
};

void TokenizeLine(const std::wstring& line, std::vector<Tok>& out) {
    out.clear();
    // Monochrome palette: readability comes from brightness steps, no hue.
    const Color cText = Hex(0xC8C8C8);
    const Color cKw = Hex(0xF5F5F5);
    const Color cStr = Hex(0xB4B4B4);
    const Color cCom = Hex(0x6E6E6E);
    const Color cNum = Hex(0xE2E2E2);
    const Color cBi = Hex(0xDCDCDC);
    const Color cFn = Hex(0xFFFFFF);
    int n = static_cast<int>(line.size());
    int i = 0;
    bool afterFunction = false;
    while (i < n) {
        wchar_t ch = line[static_cast<size_t>(i)];
        if (ch == L'-' && i + 1 < n && line[static_cast<size_t>(i + 1)] == L'-') {
            out.push_back(Tok{ i, n - i, cCom });
            break;
        }
        if (ch == L'"' || ch == L'\'') {
            wchar_t q = ch;
            int j = i + 1;
            while (j < n) {
                if (line[static_cast<size_t>(j)] == L'\\' && j + 1 < n) { j += 2; continue; }
                if (line[static_cast<size_t>(j)] == q) { ++j; break; }
                ++j;
            }
            out.push_back(Tok{ i, j - i, cStr });
            i = j;
            afterFunction = false;
            continue;
        }
        if (std::iswdigit(ch) || (ch == L'.' && i + 1 < n && std::iswdigit(line[static_cast<size_t>(i + 1)]))) {
            int j = i;
            if (ch == L'0' && i + 1 < n && (line[static_cast<size_t>(i + 1)] == L'x' || line[static_cast<size_t>(i + 1)] == L'X')) {
                j = i + 2;
                while (j < n && (std::iswxdigit(line[static_cast<size_t>(j)]) || line[static_cast<size_t>(j)] == L'_')) ++j;
            } else {
                while (j < n && (std::iswdigit(line[static_cast<size_t>(j)]) || line[static_cast<size_t>(j)] == L'.' ||
                                 line[static_cast<size_t>(j)] == L'_' || line[static_cast<size_t>(j)] == L'x' ||
                                 line[static_cast<size_t>(j)] == L'e' || line[static_cast<size_t>(j)] == L'E')) ++j;
            }
            out.push_back(Tok{ i, j - i, cNum });
            i = j;
            afterFunction = false;
            continue;
        }
        if (std::iswalpha(ch) || ch == L'_') {
            int j = i + 1;
            while (j < n && (std::iswalnum(line[static_cast<size_t>(j)]) || line[static_cast<size_t>(j)] == L'_')) ++j;
            std::wstring word = line.substr(static_cast<size_t>(i), static_cast<size_t>(j - i));
            Color c = cText;
            if (IsKeyword(word)) {
                c = cKw;
                afterFunction = (word == L"function");
            } else if (afterFunction) {
                c = cFn;
                afterFunction = false;
            } else if (IsBuiltin(word)) {
                c = cBi;
            } else {
                int k = j;
                while (k < n && (line[static_cast<size_t>(k)] == L' ' || line[static_cast<size_t>(k)] == L'\t')) ++k;
                bool followedByParen = (k < n && line[static_cast<size_t>(k)] == L'(');
                // member access (obj:Method / obj.Method) gets the method tint
                int p = i - 1;
                while (p >= 0 && (line[static_cast<size_t>(p)] == L' ' || line[static_cast<size_t>(p)] == L'\t')) --p;
                bool member = (p >= 0 && (line[static_cast<size_t>(p)] == L':' || line[static_cast<size_t>(p)] == L'.'));
                if (followedByParen || member) c = cFn;
            }
            out.push_back(Tok{ i, j - i, c });
            i = j;
            continue;
        }
        // Plain run
        int j = i + 1;
        while (j < n) {
            wchar_t c2 = line[static_cast<size_t>(j)];
            if (c2 == L'"' || c2 == L'\'' || std::iswalpha(c2) || std::iswdigit(c2) || c2 == L'_') break;
            if (c2 == L'-' && j + 1 < n && line[static_cast<size_t>(j + 1)] == L'-') break;
            ++j;
        }
        if (ch != L' ' && ch != L'\t') {
            out.push_back(Tok{ i, j - i, cText });
        }
        i = j;
    }
}

} // namespace

// =====================================================================
// Home / welcome tab
// =====================================================================

void App::RenderWelcome(Gfx& g) {
    float mainX = EditorMainX(*this);
    RectF stage = R(mainX, ContentTop(), winW - mainX, 0);
    stage.bottom = EditorBottom(*this);
    stageRect = stage;
    g.FillRect(stage, Col::GlassCanvas);

    // Basic home: short header, four plain actions, status line, recent list.
    // Everything fits without scrolling.
    welcomeScroll = 0.0f;
    welcomeMaxScroll = 0.0f;

    const float contentX = stage.left + 52.0f;
    const float contentW = std::max(320.0f, W(stage) - 104.0f);
    const float topY = stage.top + 40.0f;

    g.PushClip(stage);
    auto hitIn = [&](int action, int arg, const RectF& r) {
        RectF c = ClipTo(r, stage);
        if (c.right > c.left && c.bottom > c.top) AddHit(action, arg, c);
    };
    auto hoverIn = [&](const RectF& r) {
        return InRect(ClipTo(r, stage), mx, my);
    };

    // ---- header ----
    DrawLogo(g, R(contentX, topY, 42, 42), Col::Text);
    g.Text(R(contentX + 56, topY - 2, contentW - 180, 30), L"Aurion V1", 24.0f, Col::Text, 600, false, Align::Near, Align::Center);
    g.Text(R(contentX + 57, topY + 24, contentW - 180, 20), L"Roblox script loader", 11.5f, Hex(0x8A8A8A), 400, false, Align::Near, Align::Center);

    if (IsOn(L"showAccountChip")) {
        std::wstring priv = IsProcessElevated() ? L"Elevated" : L"Standard";
        float tw = g.MeasureW(priv, 11.0f, 500, false);
        float w = 12.0f + 12.0f + 6.0f + tw + 12.0f;
        RectF chip = R(contentX + contentW - w, topY + 6, w, 28);
        g.FillRound(chip, 14.0f, Col::Chip);
        g.StrokeRound(chip, 14.0f, Col::GlassLineSoft, 1.0f);
        DrawIcon(g, Icon::Shield, R(chip.left + 11, Cy(chip) - 6, 12, 12), Hex(0x9A9A9A), 1.5f);
        g.Text(R(chip.left + 29, chip.top, tw + 6, H(chip)), priv, 11.0f, Hex(0xBDBDBD), 500, false, Align::Near, Align::Center);
    }

    // ---- action row: quick actions plus the Roblox delete/download control
    // (moved off the tab toolbar; Launch/Close stays in the toolbar so the
    // tab strip keeps the room freed by the manage chip). Wraps to a second
    // row when the window is too narrow. ----
    float y = topY + 74.0f;
    {
        struct BtnDef { Icon icon; const wchar_t* label; int arg; bool primary; };
        const bool robloxInstalled = RobloxInstalled();
        const BtnDef btns[5] = {
            { Icon::Plus, L"New script", 0, true },
            { Icon::Compass, L"Script Hub", 1, false },
            { Icon::Syringe, L"Inject Module.dll", 2, false },
            { Icon::Gear, L"Settings", 3, false },
            { robloxInstalled ? Icon::Trash : Icon::Download,
              robloxInstalled ? L"Delete Roblox" : L"Download Roblox", 4, false },
        };
        const float bh = 34.0f;
        const float gap = 8.0f;
        float bx = contentX;
        float by = y;
        for (int i = 0; i < 5; ++i) {
            float tw = g.MeasureW(btns[i].label, 12.0f, 600, false);
            float bw = 13.0f + 12.0f + 6.0f + tw + 14.0f;
            if (bx > contentX && bx + bw > contentX + contentW) {
                bx = contentX;
                by += bh + gap;
            }
            RectF b = R(bx, by, bw, bh);
            bool hot = hoverIn(b);
            if (btns[i].primary) {
                g.FillRound(b, 8.0f, hot ? Hex(0xFFFFFF) : Hex(0xEDEDED));
                Color ic = Hex(0x121212);
                DrawIcon(g, btns[i].icon, R(b.left + 13, Cy(b) - 6, 12, 12), ic, 1.6f);
                g.Text(R(b.left + 31, b.top, tw + 6, bh), btns[i].label, 12.0f, ic, 600, false, Align::Near, Align::Center);
            } else {
                g.FillRound(b, 8.0f, hot ? Col::ChipHot : Col::Chip);
                g.StrokeRound(b, 8.0f, hot ? Col::GlassLine : Col::GlassLineSoft, 1.0f);
                Color tc = hot ? Col::Text : Hex(0xD0D0D0);
                DrawIcon(g, btns[i].icon, R(b.left + 13, Cy(b) - 6, 12, 12), hot ? Col::Text : Hex(0xA8A8A8), 1.6f);
                g.Text(R(b.left + 31, b.top, tw + 6, bh), btns[i].label, 12.0f, tc, 500, false, Align::Near, Align::Center);
            }
            hitIn(ActHomeCard, btns[i].arg, b);
            bx += bw + gap;
        }
        y = by + bh;
    }

    // ---- single status line ----
    y += 22.0f;
    {
        const bool hasProcs = !processes.empty();
        const bool hasInst = !instances.empty();
        std::wstring line;
        if (hasProcs) line = std::to_wstring(processes.size()) + (processes.size() == 1 ? L" Roblox client" : L" Roblox clients");
        else line = L"No Roblox client";
        line += L"  \u00B7  ";
        if (hasInst) line += std::to_wstring(instances.size()) + (instances.size() == 1 ? L" instance online" : L" instances online");
        else line += L"No registered instances";
        g.Circle(contentX + 4, y + 9, 3.2f, (hasProcs || hasInst) ? Hex(0xDADADA) : Hex(0x6A6A6A));
        g.Text(R(contentX + 16, y, contentW - 16, 18), line, 11.5f, Hex(0xA8A8A8), 400, false, Align::Near, Align::Center, true);
    }

    // ---- recent files ----
    y += 18.0f + 26.0f;
    g.FillRect(R(contentX, y - 12, contentW, 1.0f), Col::GlassLineSoft);
    g.TextSpaced(R(contentX, y, 200, 18), L"RECENT", 10.5f, Hex(0x7C7C7C), 600, 0.09f, Align::Near, Align::Center);
    y += 24.0f;

    const float rowH = 32.0f;
    const float hintH = 28.0f;
    int maxRows = static_cast<int>((stage.bottom - hintH - 10.0f - y) / rowH);
    maxRows = std::max(0, std::min(maxRows, 6));
    if (recent.empty()) {
        g.Text(R(contentX, y, contentW, rowH), L"Nothing opened yet.", 12.0f, Hex(0x6E6E6E), 400, false, Align::Near, Align::Center);
    } else if (maxRows > 0) {
        const int count = std::min<int>(static_cast<int>(recent.size()), maxRows);
        for (int i = 0; i < count; ++i) {
            RectF r = R(contentX - 6, y + i * rowH, contentW + 12, rowH - 2);
            bool hot = hoverIn(r);
            if (hot) g.FillRound(r, 6.0f, Col::Chip);
            DrawIcon(g, Icon::File, R(contentX + 2, Cy(r) - 6, 12, 12), hot ? Col::Text : Hex(0x8A8A8A), 1.5f);
            g.Text(R(contentX + 22, r.top, contentW - 30, H(r)), recent[static_cast<size_t>(i)].title, 12.0f,
                   hot ? Col::Text : Hex(0xBDBDBD), 400, false, Align::Near, Align::Center, true);
            hitIn(ActRecentItem, i, r);
        }
    }

    // ---- footer hint ----
    if (stage.bottom - topY > 250.0f) {
        g.Text(R(contentX, stage.bottom - hintH - 10.0f, contentW, 18),
               L"Ctrl+N new script   \u00B7   Ctrl+O open file   \u00B7   Ctrl+Enter run",
               10.5f, Hex(0x5E5E5E), 400, false, Align::Near, Align::Center, true);
    }

    g.PopClip();
}

// =====================================================================
// Script editor
// =====================================================================

void App::RenderEditor(Gfx& g) {
    if (!ActiveIsScript()) return;
    Tab& t = ActiveTab();
    float mainX = EditorMainX(*this);
    float top = ContentTop();
    float bottom = EditorBottom(*this);
    RectF area = R(mainX, top, winW - mainX, bottom - top);
    editorArea = area;

    float fs = editorFontSize;
    float lineH = std::round(fs * 1.5f);
    float charW = g.CharW(fs, true);
    float gutterRight = area.left + std::max(38.0f, charW * 3.4f + 10.0f);
    edLineH = lineH;
    edCharW = charW;
    edTextX = gutterRight + 14.0f;
    edTextTop = area.top + 10.0f;
    edVisibleLines = std::max(1, static_cast<int>((area.bottom - edTextTop - 4.0f) / lineH));

    int lineCount = static_cast<int>(t.lines.size());
    int maxScroll = std::max(0, lineCount - edVisibleLines);
    t.scrollLine = std::clamp(t.scrollLine, 0, maxScroll);

    iBeamRects.push_back(area);
    g.PushClip(area);

    // Translucent canvas tint so the editor sits a touch darker than the shell
    // while the live blurred backdrop still reads through.
    g.FillRect(area, Col::GlassCanvas);
    g.FillRect(R(gutterRight, area.top, 1.0f, H(area)), Col::GlassLineSoft);

    // Active line band
    if (t.caretLine >= t.scrollLine && t.caretLine < t.scrollLine + edVisibleLines) {
        float ly = edTextTop + (t.caretLine - t.scrollLine) * lineH;
        g.FillRect(R(area.left, ly, W(area), lineH), Color{ 0.0f, 0.0f, 0.0f, 0.032f });
    }

    // Selection range
    int sl = 0, sc = 0, el = 0, ec = 0;
    bool hasSel = t.hasSel && (t.caretLine != t.anchorLine || t.caretCol != t.anchorCol);
    if (hasSel) {
        sl = t.anchorLine; sc = t.anchorCol; el = t.caretLine; ec = t.caretCol;
        if (el < sl || (el == sl && ec < sc)) { std::swap(sl, el); std::swap(sc, ec); }
    }

    std::vector<Tok> toks;
    for (int row = 0; row < edVisibleLines; ++row) {
        int li = t.scrollLine + row;
        if (li >= lineCount) break;
        const std::wstring& line = t.lines[static_cast<size_t>(li)];
        float ly = edTextTop + row * lineH;

        // line number
        Color numCol = (li == t.caretLine) ? Hex(0xCFCFCF) : Hex(0x6C6C6C);
        g.Text(R(area.left, ly, gutterRight - area.left, lineH), std::to_wstring(li + 1), fs - 1.0f, numCol, 400, true, Align::Far, Align::Center);

        // selection band on this line
        if (hasSel && li >= sl && li <= el) {
            int x1col = (li == sl) ? sc : 0;
            int x2col = (li == el) ? ec : static_cast<int>(line.size());
            float sx1 = edTextX + x1col * charW;
            float sx2 = edTextX + x2col * charW;
            // Empty lines have no glyphs to cover; only paint a real range so a
            // caret-only selection never leaves a phantom one-character block.
            if (sx2 > sx1)
                g.FillRect(R(sx1, ly + 1, sx2 - sx1, lineH - 2), Color{ 0.38f, 0.38f, 0.38f, 0.30f });
        }

        // token runs
        if (!line.empty()) {
            TokenizeLine(line, toks);
            for (const Tok& tk : toks) {
                if (tk.len <= 0) continue;
                float tx = edTextX + tk.start * charW;
                if (tx > area.right) break;
                std::wstring_view sv(line.data() + tk.start, static_cast<size_t>(tk.len));
                RectF tr = R(tx, ly, std::max(20.0f, area.right - tx + 2.0f), lineH);
                g.Text(tr, sv, fs, tk.color, 400, true, Align::Near, Align::Center);
            }
        }

        // caret
        if (li == t.caretLine && focus == Focus::Editor) {
            uint64_t now = GetTickCount64();
            if (((now - caretResetTick) % 1060) < 560) {
                float cx = edTextX + t.caretCol * charW;
                g.FillRect(R(cx, ly + 1.5f, 1.6f, lineH - 3.0f), Col::Text);
            }
        }
    }

    // Scrollbar
    if (maxScroll > 0) {
        float trackTop = area.top + 8.0f;
        float trackH = H(area) - 16.0f;
        float thumbH = std::max(36.0f, trackH * static_cast<float>(edVisibleLines) / static_cast<float>(lineCount));
        float frac = static_cast<float>(t.scrollLine) / static_cast<float>(maxScroll);
        float ty = trackTop + (trackH - thumbH) * frac;
        g.FillRound(R(winW - 8, ty, 4.0f, thumbH), 2.0f, Color{ 0.0f, 0.0f, 0.0f, 0.12f });
    }

    g.PopClip();
}
