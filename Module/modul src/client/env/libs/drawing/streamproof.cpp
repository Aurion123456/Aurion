#include "client/env/libs/drawing/streamproof.hpp"

#include "client/env/libs/drawing/drawing.hpp"
#include "core/diagnostics/log.hpp"

// clang-format off
// Gdiplus uses IStream from objbase; objbase must be included first.
#include <objbase.h>
#include <gdiplus.h>
// clang-format on

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "ole32.lib")

namespace Drawing
{
namespace
{
constexpr wchar_t kOverlayClass[] = L"AurionStreamproofOverlay";
constexpr DWORD kWdaExcludeFromCapture = 0x00000011;

std::atomic<bool> g_streamproofGlobal{false};
UINT_PTR g_gdiplusToken = 0;
bool g_gdiplusReady = false;
bool g_classRegistered = false;
HWND g_overlayHwnd = nullptr;
HDC g_memDc = nullptr;
HBITMAP g_dib = nullptr;
HGDIOBJ g_oldBitmap = nullptr;
void* g_bits = nullptr;
int g_width = 0;
int g_height = 0;
bool g_shown = false;

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCHITTEST)
        return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool EnsureGdiplus()
{
    if (g_gdiplusReady)
        return true;
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&g_gdiplusToken, &input, nullptr) != Gdiplus::Ok)
        return false;
    g_gdiplusReady = true;
    return true;
}

HWND FindGameWindow()
{
    struct Search
    {
        DWORD pid = 0;
        HWND best = nullptr;
        long long bestArea = 0;
    } search;
    search.pid = GetCurrentProcessId();
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL
        {
            auto* ctx = reinterpret_cast<Search*>(lp);
            if (!IsWindowVisible(hwnd))
                return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != ctx->pid)
                return TRUE;
            RECT rc{};
            if (!GetClientRect(hwnd, &rc))
                return TRUE;
            const long long area = static_cast<long long>(rc.right - rc.left) * (rc.bottom - rc.top);
            if (area > ctx->bestArea && area > 100 * 100)
            {
                ctx->bestArea = area;
                ctx->best = hwnd;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.best;
}

bool EnsureOverlay(int width, int height)
{
    if (width <= 0 || height <= 0)
        return false;
    if (!EnsureGdiplus())
        return false;

    if (!g_classRegistered)
    {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = OverlayWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kOverlayClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS)
            g_classRegistered = true;
        else
            return false;
    }

    if (!g_overlayHwnd)
    {
        g_overlayHwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kOverlayClass,
            L"AurionStreamproof", WS_POPUP, 0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g_overlayHwnd)
            return false;
        SetWindowDisplayAffinity(g_overlayHwnd, kWdaExcludeFromCapture);
    }

    if (width == g_width && height == g_height && g_memDc && g_dib)
        return true;

    if (g_memDc)
    {
        if (g_oldBitmap)
            SelectObject(g_memDc, g_oldBitmap);
        DeleteDC(g_memDc);
        g_memDc = nullptr;
        g_oldBitmap = nullptr;
    }
    if (g_dib)
    {
        DeleteObject(g_dib);
        g_dib = nullptr;
    }
    g_bits = nullptr;

    g_memDc = CreateCompatibleDC(nullptr);
    if (!g_memDc)
        return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    g_dib = CreateDIBSection(g_memDc, &bmi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
    if (!g_dib || !g_bits)
        return false;
    g_oldBitmap = SelectObject(g_memDc, g_dib);
    g_width = width;
    g_height = height;
    memset(g_bits, 0, static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    return true;
}

Gdiplus::Color ToColor(float r, float g, float b, float alpha)
{
    auto clampByte = [](float v) -> BYTE
    {
        if (!std::isfinite(v))
            return 0;
        const float c = std::clamp(v, 0.0f, 1.0f);
        return static_cast<BYTE>(static_cast<int>(c * 255.0f + 0.5f));
    };
    const float a = std::clamp(alpha, 0.0f, 1.0f);
    return Gdiplus::Color(clampByte(a), clampByte(r), clampByte(g), clampByte(b));
}

void DrawImageObject(Gdiplus::Graphics& g, Object* o, float s)
{
    if (!o || o->imageData.empty() || o->sizeX <= 0.0f || o->sizeY <= 0.0f)
        return;
    IStream* stream = nullptr;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, o->imageData.size());
    if (!mem)
        return;
    void* dst = GlobalLock(mem);
    if (!dst)
    {
        GlobalFree(mem);
        return;
    }
    memcpy(dst, o->imageData.data(), o->imageData.size());
    GlobalUnlock(mem);
    if (FAILED(CreateStreamOnHGlobal(mem, TRUE, &stream)) || !stream)
    {
        GlobalFree(mem);
        return;
    }
    {
        std::unique_ptr<Gdiplus::Bitmap> bitmap(Gdiplus::Bitmap::FromStream(stream, FALSE));
        if (bitmap && bitmap->GetLastStatus() == Gdiplus::Ok)
        {
            const float x = o->posX * s;
            const float y = o->posY * s;
            const float w = o->sizeX * s;
            const float h = o->sizeY * s;
            if (o->rotation != 0.0f && std::isfinite(o->rotation))
            {
                Gdiplus::GraphicsState state = g.Save();
                g.TranslateTransform(x + w * 0.5f, y + h * 0.5f);
                g.RotateTransform(o->rotation);
                g.DrawImage(bitmap.get(), -w * 0.5f, -h * 0.5f, w, h);
                g.Restore(state);
            }
            else
            {
                g.DrawImage(bitmap.get(), x, y, w, h);
            }
        }
    }
    stream->Release();
}

void DrawObjects(Gdiplus::Graphics& g, const std::vector<Object*>& objects, float s)
{
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));

    for (Object* o : objects)
    {
        if (!o || !o->visible || o->destroyed)
            continue;
        float transparency = o->transparency;
        if (!std::isfinite(transparency))
            continue;
        transparency = std::clamp(transparency, 0.0f, 1.0f);
        const float alpha = 1.0f - transparency;
        if (alpha <= 0.0f)
            continue;
        const Gdiplus::Color color = ToColor(o->r, o->g, o->b, alpha);
        const float thickness = (o->thickness < 1.0f || !std::isfinite(o->thickness)) ? 1.0f : o->thickness;
        const float lineW = thickness * s;

        switch (o->kind)
        {
        case Kind::Line:
        {
            if (!std::isfinite(o->fromX) || !std::isfinite(o->fromY) || !std::isfinite(o->toX) ||
                !std::isfinite(o->toY))
                break;
            Gdiplus::Pen pen(color, lineW);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            g.DrawLine(&pen, o->fromX * s, o->fromY * s, o->toX * s, o->toY * s);
            break;
        }
        case Kind::Text:
        {
            if (o->text.empty())
                break;
            const float size = std::clamp(o->textSize * s, 1.0f, 1024.0f);
            const wchar_t* family = o->font == 3 ? L"Consolas" : L"Segoe UI";
            Gdiplus::Font font(family, size, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            Gdiplus::StringFormat fmt;
            fmt.SetAlignment(o->center ? Gdiplus::StringAlignmentCenter : Gdiplus::StringAlignmentNear);
            fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
            fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
            const std::wstring text(o->text.begin(), o->text.end());
            const float x = o->posX * s;
            const float y = o->posY * s;
            if (o->outline)
            {
                const Gdiplus::Color oc = ToColor(o->outR, o->outG, o->outB, alpha);
                Gdiplus::SolidBrush obrush(oc);
                const float ox = 1.0f * s;
                g.DrawString(text.c_str(), static_cast<INT>(text.size()), &font, Gdiplus::PointF(x - ox, y), &fmt,
                             &obrush);
                g.DrawString(text.c_str(), static_cast<INT>(text.size()), &font, Gdiplus::PointF(x + ox, y), &fmt,
                             &obrush);
                g.DrawString(text.c_str(), static_cast<INT>(text.size()), &font, Gdiplus::PointF(x, y - ox), &fmt,
                             &obrush);
                g.DrawString(text.c_str(), static_cast<INT>(text.size()), &font, Gdiplus::PointF(x, y + ox), &fmt,
                             &obrush);
            }
            Gdiplus::SolidBrush brush(color);
            g.DrawString(text.c_str(), static_cast<INT>(text.size()), &font, Gdiplus::PointF(x, y), &fmt, &brush);
            break;
        }
        case Kind::Circle:
        {
            if (!std::isfinite(o->posX) || !std::isfinite(o->posY) || !std::isfinite(o->radius) || o->radius <= 0.0f)
                break;
            const float cx = o->posX * s, cy = o->posY * s, rad = o->radius * s;
            if (o->filled)
            {
                Gdiplus::SolidBrush brush(color);
                g.FillEllipse(&brush, cx - rad, cy - rad, rad * 2.0f, rad * 2.0f);
            }
            else
            {
                Gdiplus::Pen pen(color, lineW);
                g.DrawEllipse(&pen, cx - rad, cy - rad, rad * 2.0f, rad * 2.0f);
            }
            break;
        }
        case Kind::Square:
        {
            const float x = ((std::min)(o->posX, o->posX + o->sizeX)) * s;
            const float y = ((std::min)(o->posY, o->posY + o->sizeY)) * s;
            const float w = std::fabs(o->sizeX) * s;
            const float h = std::fabs(o->sizeY) * s;
            if (o->filled)
            {
                Gdiplus::SolidBrush brush(color);
                g.FillRectangle(&brush, x, y, w, h);
            }
            else
            {
                Gdiplus::Pen pen(color, lineW);
                g.DrawRectangle(&pen, x, y, w, h);
            }
            break;
        }
        case Kind::Triangle:
        case Kind::Quad:
        {
            Gdiplus::PointF pts[4];
            int count = 3;
            if (o->kind == Kind::Triangle)
            {
                pts[0] = Gdiplus::PointF(o->pAx * s, o->pAy * s);
                pts[1] = Gdiplus::PointF(o->pBx * s, o->pBy * s);
                pts[2] = Gdiplus::PointF(o->pCx * s, o->pCy * s);
            }
            else
            {
                count = 4;
                pts[0] = Gdiplus::PointF(o->pAx * s, o->pAy * s);
                pts[1] = Gdiplus::PointF(o->pBx * s, o->pBy * s);
                pts[2] = Gdiplus::PointF(o->pCx * s, o->pCy * s);
                pts[3] = Gdiplus::PointF(o->pDx * s, o->pDy * s);
            }
            if (o->filled)
            {
                Gdiplus::SolidBrush brush(color);
                g.FillPolygon(&brush, pts, count);
            }
            else
            {
                Gdiplus::Pen pen(color, lineW);
                g.DrawPolygon(&pen, pts, count);
            }
            break;
        }
        case Kind::Image:
            DrawImageObject(g, o, s);
            break;
        default:
            break;
        }
    }
}

void UpdateWindowPosition(int width, int height)
{
    HWND game = FindGameWindow();
    if (!game)
        return;
    POINT origin{0, 0};
    if (!ClientToScreen(game, &origin))
        return;
    SIZE size{width, height};
    POINT dst{origin.x, origin.y};
    POINT src{0, 0};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(g_overlayHwnd, nullptr, &dst, &size, g_memDc, &src, 0, &blend, ULW_ALPHA);
}
} // namespace

std::atomic<bool>& StreamproofGlobal()
{
    return g_streamproofGlobal;
}

void SetStreamproofEnabled(bool enabled)
{
    g_streamproofGlobal.store(enabled, std::memory_order_release);
    if (!enabled)
        HideStreamproofOverlay();
}

bool IsStreamproofEnabled()
{
    return g_streamproofGlobal.load(std::memory_order_acquire);
}

void RenderStreamproofOverlay(const std::vector<Object*>& objects, int width, int height, float dpiScale)
{
    if (objects.empty() || width <= 0 || height <= 0)
    {
        HideStreamproofOverlay();
        return;
    }
    if (!EnsureOverlay(width, height))
        return;

    Gdiplus::Bitmap bmp(g_width, g_height, g_width * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(g_bits));
    {
        Gdiplus::Graphics g(&bmp);
        DrawObjects(g, objects, dpiScale > 0.0f ? dpiScale : 1.0f);
    }
    UpdateWindowPosition(g_width, g_height);
    if (!g_shown)
    {
        ShowWindow(g_overlayHwnd, SW_SHOWNA);
        g_shown = true;
    }
}

void HideStreamproofOverlay()
{
    if (g_overlayHwnd && g_shown)
    {
        ShowWindow(g_overlayHwnd, SW_HIDE);
        g_shown = false;
    }
}
} // namespace Drawing
