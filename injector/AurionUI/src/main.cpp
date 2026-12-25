// Aurion V1 Loader — native Win32 entry point.
// Borderless per-monitor-DPI window hosting the Direct2D App renderer.
#include "aurion/app.h"
#include "aurion/stylized_cursor.hpp"
#include "aurion/window_anim.hpp"
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <timeapi.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef DWMWCP_DONOTROUND
#define DWMWCP_DONOTROUND 1
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace {

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

constexpr float kMinWidthDip = 680.0f;
constexpr float kMinHeightDip = 680.0f;
constexpr float kDefaultWidthDip = 1520.0f;
constexpr float kDefaultHeightDip = 1020.0f;
constexpr float kResizeBorderDip = 8.0f;

App g_app;
Gfx g_gfx;
HICON g_icon = nullptr;

float PxToDip(int px, float dpi) { return static_cast<float>(px) * 96.0f / dpi; }

// Client pixel coordinates -> app logical units (physical DIPs divided by the UI scale).
void ClientPointDipF(LPARAM lParam, float& x, float& y) {
    POINT p{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    x = PxToDip(p.x, g_app.dpi) / Metrics::UiScale;
    y = PxToDip(p.y, g_app.dpi) / Metrics::UiScale;
}

float DistSeg(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay;
    float wx = px - ax, wy = py - ay;
    float len2 = vx * vx + vy * vy;
    float t = len2 > 1e-6f ? std::clamp((wx * vx + wy * vy) / len2, 0.0f, 1.0f) : 0.0f;
    float dx = px - (ax + vx * t), dy = py - (ay + vy * t);
    return std::sqrt(dx * dx + dy * dy);
}

// Paints the Aurion V1 mark into a 32bpp DIB so the taskbar and Alt-Tab get a real icon.
HICON CreateAurionIcon(int size) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color || !bits) return nullptr;

    const float n = static_cast<float>(size);
    const float rad = n * 0.22f;
    const float thick = n * 0.075f;
    const float ptsA[4][2] = { { 0.30f, 0.78f }, { 0.46f, 0.24f }, { 0.53f, 0.24f }, { 0.66f, 0.50f } };
    const float ptsB[3][2] = { { 0.36f, 0.58f }, { 0.68f, 0.58f }, { 0.80f, 0.78f } };
    auto* px = static_cast<uint8_t*>(bits);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            float fx = static_cast<float>(x) + 0.5f, fy = static_cast<float>(y) + 0.5f;
            float cx = std::clamp(fx, rad, n - rad);
            float cy = std::clamp(fy, rad, n - rad);
            float d = std::sqrt((fx - cx) * (fx - cx) + (fy - cy) * (fy - cy));
            float alpha = std::clamp(rad - d + 0.5f, 0.0f, 1.0f);
            float md = 1e9f;
            for (int s = 0; s < 3; ++s) {
                md = std::min(md, DistSeg(fx / n, fy / n, ptsA[s][0], ptsA[s][1], ptsA[s + 1][0], ptsA[s + 1][1]));
            }
            for (int s = 0; s < 2; ++s) {
                md = std::min(md, DistSeg(fx / n, fy / n, ptsB[s][0], ptsB[s][1], ptsB[s + 1][0], ptsB[s + 1][1]));
            }
            float mark = std::clamp((thick - md * n) + 0.5f, 0.0f, 1.0f);
            float v = mark; // pure white mark on pure black, matching aurion.ico
            uint8_t b = static_cast<uint8_t>(std::lround(v * 255.0f));
            uint8_t g = static_cast<uint8_t>(std::lround(v * 255.0f));
            uint8_t r = static_cast<uint8_t>(std::lround(v * 255.0f));
            uint8_t a = static_cast<uint8_t>(std::lround(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
            uint8_t* p = px + (static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)) * 4;
            p[0] = b; p[1] = g; p[2] = r; p[3] = a;
        }
    }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = color;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

void ApplyWindowChrome(HWND hwnd) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    int corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
}

LRESULT HitTestNc(HWND hwnd, LPARAM lParam) {
    POINT sp{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    POINT cp = sp;
    ScreenToClient(hwnd, &cp);
    float mx = PxToDip(cp.x, g_app.dpi) / Metrics::UiScale;
    float my = PxToDip(cp.y, g_app.dpi) / Metrics::UiScale;
    float w = g_app.winW, h = g_app.winH;

    if (!IsZoomed(hwnd)) {
        bool left = mx < kResizeBorderDip;
        bool right = mx >= w - kResizeBorderDip;
        bool top = my < kResizeBorderDip;
        bool bottom = my >= h - kResizeBorderDip;
        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
    }

    // Title bar: interactive controls stay client hits, everything else drags.
    if (my >= 0.0f && my < Metrics::TitleH) {
        if (g_app.HitAt(mx, my) >= 0) return HTCLIENT;
        return HTCAPTION;
    }
    return HTCLIENT;
}

LRESULT OnDpiChanged(HWND hwnd, WPARAM wParam, LPARAM lParam) {
    g_app.dpi = static_cast<float>(HIWORD(wParam));
    const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
    SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                 suggested->right - suggested->left, suggested->bottom - suggested->top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    return 0;
}

LRESULT OnGetMinMaxInfo(HWND hwnd, LPARAM lParam) {
    auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    float dpi = g_app.dpi > 0.0f ? g_app.dpi : 96.0f;
    if (GetMonitorInfoW(mon, &mi)) {
        float workW = PxToDip(mi.rcWork.right - mi.rcWork.left, dpi);
        float workH = PxToDip(mi.rcWork.bottom - mi.rcWork.top, dpi);
        float minW = std::min(kMinWidthDip, workW);
        float minH = std::min(kMinHeightDip, workH);
        mmi->ptMinTrackSize.x = static_cast<LONG>(std::lround(minW * dpi / 96.0f));
        mmi->ptMinTrackSize.y = static_cast<LONG>(std::lround(minH * dpi / 96.0f));
        mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
        mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
        mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
        mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
    }
    return 0;
}

LRESULT OnPaint(HWND hwnd) {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd, &ps);
    (void)hdc;
    if (WindowAnim::Active() || IsIconic(hwnd)) {
        // The transition overlay owns the visible frame, and while minimized
        // the layered surface must stay blank so the grow-back starts clean.
        EndPaint(hwnd, &ps);
        return 0;
    }
    g_app.winW = g_gfx.Width();
    g_app.winH = g_gfx.Height();
    if (g_gfx.Begin()) {
        g_app.winW = g_gfx.Width();
        g_app.winH = g_gfx.Height();
        g_app.Render(g_gfx);
        if (!g_gfx.End()) InvalidateRect(hwnd, nullptr, FALSE);
    }
    EndPaint(hwnd, &ps);
    return 0;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_NCCREATE:
        // Let DefWindowProc initialize the window text and other non-client state.
        return DefWindowProcW(hwnd, msg, wParam, lParam);

    case WM_NCCALCSIZE:
        if (wParam) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
            if (IsZoomed(hwnd)) {
                HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{ sizeof(mi) };
                if (GetMonitorInfoW(mon, &mi)) params->rgrc[0] = mi.rcWork;
            }
            return 0;
        }
        break;

    case WM_NCACTIVATE:
        return TRUE;

    case WM_GETMINMAXINFO:
        return OnGetMinMaxInfo(hwnd, lParam);

    case WM_CREATE: {
        g_app.hwnd = hwnd;
        HDC hdc = GetDC(hwnd);
        g_app.dpi = static_cast<float>(GetDeviceCaps(hdc, LOGPIXELSX));
        ReleaseDC(hwnd, hdc);
        g_gfx.Init(hwnd);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        g_gfx.Resize(static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                     static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)), g_app.dpi);
        g_app.winW = g_gfx.Width();
        g_app.winH = g_gfx.Height();
        g_app.Init(hwnd);
        g_app.ResetCaretBlink();
        ApplyWindowChrome(hwnd);
        return 0;
    }

    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            g_gfx.Resize(LOWORD(lParam), HIWORD(lParam), g_app.dpi);
            g_app.winW = g_gfx.Width();
            g_app.winH = g_gfx.Height();
            // A taskbar restore grows the snapshot back out before the live
            // shell repaints; any other size change invalidates normally.
            if (!(wParam == SIZE_RESTORED && WindowAnim::OnRestore(hwnd)))
                InvalidateRect(hwnd, nullptr, FALSE);
        } else {
            WindowAnim::OnMinimized(hwnd);
        }
        return 0;

    case WM_DPICHANGED:
        return OnDpiChanged(hwnd, wParam, lParam);

    case WM_NCHITTEST:
        return HitTestNc(hwnd, lParam);

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        return OnPaint(hwnd);

    case WM_SYSCOMMAND:
        // Minimize (title-bar button, taskbar click, system menu, Win+Down)
        // runs the shrink-to-taskbar transition; everything else stays stock.
        if ((wParam & 0xFFF0) == SC_MINIMIZE && !IsIconic(hwnd)) {
            if (WindowAnim::Minimize(hwnd)) return 0;
        }
        break;

    case WM_TIMER: {
        if (wParam == WindowAnim::kAnimTimerId) {
            WindowAnim::Tick(hwnd);
            return 0;
        }
        const uint64_t now = GetTickCount64();
        // Background polling does not need 120 Hz; keep it at ~60 Hz while
        // the 8 ms timer drives the startup animation smoothly.
        static uint64_t lastPollTick = 0;
        if (lastPollTick == 0 || now - lastPollTick >= 16) {
            lastPollTick = now;
            g_app.PollLoader();
        }
        const bool toastAlive = !g_app.toastText.empty() && now < g_app.toastUntil + 60;
        // Repaints stay event-driven: polling, mouse drag, toast lifetime and
        // loader progress invalidate directly. The caret only requests a paint
        // when its blink phase flips instead of invalidating the whole layered
        // frame at the 20 Hz timer rate, so an idle focused editor stops
        // re-pushing the surface continuously.
        const bool caretOn = g_app.focus != Focus::None &&
                             ((now - g_app.caretResetTick) % 1060) < 560;
        const int caretPhase = caretOn ? 1 : 0;
        const bool caretFlipped = caretPhase != g_app.caretBlinkPhase;
        if (caretFlipped) g_app.caretBlinkPhase = caretPhase;
        if (!WindowAnim::Active() &&
            (caretFlipped || toastAlive || g_app.mouseDown || g_app.LoaderNeedsPaint() ||
             g_app.StartupAnimating() || g_app.BackgroundAnimating() ||
             g_gfx.BackdropNeedsRefresh())) {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        float x, y;
        ClientPointDipF(lParam, x, y);
        const int hoverBefore = g_app.HitAt(x, y);
        const CursorKind cursorBefore = g_app.cursor;
        const bool editorBefore = InRect(g_app.editorArea, x, y);
        g_app.OnMouseMove(x, y);
        // Repaint only when the hovered target/cursor changed (or a button
        // is held): moving within one widget changes no pixels -- hover
        // colors, the activity tooltip and popup selection are all keyed
        // to the hit under the cursor, and drag cases invalidate from
        // inside OnMouseMove. This avoids pushing the full layered surface
        // at mouse-move rate for zero visual change.
        if (g_app.mouseDown || g_app.HitAt(x, y) != hoverBefore || g_app.cursor != cursorBefore ||
            InRect(g_app.editorArea, x, y) != editorBefore)
            InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_MOUSELEAVE:
        g_app.OnMouseLeave();
        return 0;

    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        SetCapture(hwnd);
        float x, y;
        ClientPointDipF(lParam, x, y);
        g_app.OnMouseDown(x, y);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        g_app.OnMouseUp();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_LBUTTONDBLCLK: {
        float x, y;
        ClientPointDipF(lParam, x, y);
        if (InRect(g_app.snippetsButtonRect, x, y) || InRect(g_app.popupRect, x, y)) return 0;
        g_app.OnMouseDown(x, y);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        POINT sp{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        POINT cp = sp;
        ScreenToClient(hwnd, &cp);
        float x = PxToDip(cp.x, g_app.dpi) / Metrics::UiScale;
        float y = PxToDip(cp.y, g_app.dpi) / Metrics::UiScale;
        g_app.OnWheel(x, y, static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)));
        return 0;
    }

    case WM_CHAR: {
        wchar_t ch = static_cast<wchar_t>(wParam);
        if (ch == L'\b' || ch == L'\r' || ch == L'\n' || ch == L'\t' || ch == 127) return 0;
        g_app.OnChar(ch);
        return 0;
    }

    case WM_KEYDOWN: {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        g_app.OnKeyDown(static_cast<int>(wParam), ctrl, shift, alt);
        return 0;
    }

    case WM_SYSKEYDOWN: {
        // Alt+F4 still closes; swallow F10/Alt menu activation on a caption-less window.
        if (wParam == VK_F4) return DefWindowProcW(hwnd, msg, wParam, lParam);
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            g_app.UpdateCursor();
            HCURSOR cur = g_app.cursor == CursorKind::IBeam ? StyledIBeamCursor()
                        : (g_app.cursor == CursorKind::Hand ? StyledHandCursor() : StyledArrowCursor());
            if (!cur) cur = LoadCursorW(nullptr, g_app.cursor == CursorKind::IBeam ? IDC_IBEAM
                                   : (g_app.cursor == CursorKind::Hand ? IDC_HAND : IDC_ARROW));
            SetCursor(cur);
            return TRUE;
        }
        break;

    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && g_app.mouseDown) g_app.OnMouseUp();
        InvalidateRect(hwnd, nullptr, FALSE);
        break;

    case WM_CLOSE:
        if (!g_app.HandleCloseRequest()) return 0;
        return DefWindowProcW(hwnd, msg, wParam, lParam);

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        WindowAnim::Shutdown(hwnd);
        g_app.LoaderShutdown();
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int showCmd) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // 1 ms timer resolution keeps the 8 ms startup frame timer consistent
    // instead of rounding to the default 15.6 ms tick.
    timeBeginPeriod(1);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = StyledArrowCursor();
    if (!wc.hCursor) wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"AurionNativeWindow";
    g_icon = CreateAurionIcon(64);
    wc.hIcon = g_icon ? g_icon : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = g_icon;
    if (!RegisterClassExW(&wc)) return 1;

    // Initial logical size, clamped to the primary work area (accounting for DPI).
    HDC sdc = GetDC(nullptr);
    float dpi = static_cast<float>(GetDeviceCaps(sdc, LOGPIXELSX));
    ReleaseDC(nullptr, sdc);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    float workW = PxToDip(work.right - work.left, dpi);
    float workH = PxToDip(work.bottom - work.top, dpi);
    float initW = std::min(kDefaultWidthDip, workW * 0.96f);
    float initH = std::min(kDefaultHeightDip, workH * 0.94f);
    int pxW = static_cast<int>(std::lround(initW * dpi / 96.0f));
    int pxH = static_cast<int>(std::lround(initH * dpi / 96.0f));
    int px = work.left + ((work.right - work.left) - pxW) / 2;
    int py = work.top + ((work.bottom - work.top) - pxH) / 2;

    // Restore the saved loader window rect when it still lands on a monitor.
    const LoaderConfig saved = LoadConfig();
    if (saved.hasWindowRect && saved.windowW > 0 && saved.windowH > 0) {
        RECT savedRect{ saved.windowX, saved.windowY, saved.windowX + saved.windowW, saved.windowY + saved.windowH };
        HMONITOR mon = MonitorFromRect(&savedRect, MONITOR_DEFAULTTONULL);
        MONITORINFO mi{ sizeof(mi) };
        if (mon && GetMonitorInfoW(mon, &mi)) {
            // Oversized/fullscreen saved rects are ignored: the loader then
            // launches at the default windowed size, centered, instead of
            // taking over the whole screen.
            const float savedDipW = PxToDip(saved.windowW, dpi);
            const float savedDipH = PxToDip(saved.windowH, dpi);
            // Only keep saved rects that are at least the current minimum and
            // still fit comfortably on the monitor; tiny rects from the old
            // 0.7-scaled layout fall back to the new default 1520x1020 landscape window.
            if (savedDipW >= 620.0f && savedDipH >= 620.0f &&
                savedDipW <= 1800.0f && savedDipH <= 1800.0f) {
                const RECT area = mi.rcWork;
                const int minW = static_cast<int>(std::lround(std::min(kMinWidthDip, workW) * dpi / 96.0f));
                const int minH = static_cast<int>(std::lround(std::min(kMinHeightDip, workH) * dpi / 96.0f));
                pxW = std::clamp<int>(saved.windowW, std::min(minW, static_cast<int>(area.right - area.left)),
                                      std::max<int>(minW, area.right - area.left));
                pxH = std::clamp<int>(saved.windowH, std::min(minH, static_cast<int>(area.bottom - area.top)),
                                      std::max<int>(minH, area.bottom - area.top));
                px = std::clamp<int>(saved.windowX, area.left, std::max<int>(area.left, area.right - pxW));
                py = std::clamp<int>(saved.windowY, area.top, std::max<int>(area.top, area.bottom - pxH));
            }
        }
    }

    DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN;
    // Translucent glass shell on every PC: DWM acrylic blur behind the
    // per-pixel-alpha layered frame when Windows offers it, and the same
    // frosted light-grey glass via the painted fallback when the accent is refused.
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_LAYERED, wc.lpszClassName, L"Aurion V1", style,
                                px, py, pxW, pxH, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 2;
    // Opaque simple-grey shell: keep the layered window so the rounded
    // corner mask and minimize/restore overlay composite per-pixel, with no
    // desktop blur or veil behind the frame.
    g_gfx.SetBackdropEnabled(false);

    ShowWindow(hwnd, showCmd == SW_SHOWMAXIMIZED ? SW_SHOW : (showCmd ? showCmd : SW_SHOW));
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_icon) DestroyIcon(g_icon);
    // g_gfx is a global: release its COM objects before CoUninitialize,
    // otherwise the atexit destructor calls Release() on a dead COM apartment
    // and the process crashes with 0xC0000005 on every exit.
    g_gfx.Shutdown();
    CoUninitialize();
    timeEndPeriod(1);
    return static_cast<int>(msg.wParam);
}
