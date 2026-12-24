// Minimize / restore transition for the layered shell window.
#include "window_anim.hpp"
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

// Optional trace: set AURION_ANIM_LOG to a file path to record transition timings.
void AnimLog(const char* fmt, ...) {
    wchar_t path[MAX_PATH];
    if (GetEnvironmentVariableW(L"AURION_ANIM_LOG", path, MAX_PATH) == 0) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a") != 0 || !f) return;
    std::fprintf(f, "[%llu] ", static_cast<unsigned long long>(GetTickCount64() % 100000));
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fclose(f);
}

enum class Mode { Idle, Minimizing, Restoring };

constexpr DWORD kFrameMs = 8;
// Snappy minimize/restore: short enough that the window never feels held up,
// still enough frames to land the scale without a jump.
constexpr DWORD kMinimizeMs = 120;
constexpr DWORD kRestoreMs = 130;
constexpr int kMaxSnapshotDim = 8192;
constexpr wchar_t kOverlayClass[] = L"AurionTransitionOverlay";

Mode g_mode = Mode::Idle;
HWND g_owner = nullptr;
HWND g_overlay = nullptr;

// Snapshot of the shell as it looked on screen when the shrink started; kept
// until the grow-back finishes so both halves animate the same frame.
HDC g_snapDc = nullptr;
HBITMAP g_snapDib = nullptr;
HGDIOBJ g_snapOld = nullptr;
void* g_snapBits = nullptr;
int g_snapW = 0, g_snapH = 0;

// Scratch surface the snapshot is scaled into every frame.
HDC g_frameDc = nullptr;
HBITMAP g_frameDib = nullptr;
HGDIOBJ g_frameOld = nullptr;
void* g_frameBits = nullptr;
int g_frameW = 0, g_frameH = 0;

// Rect the transition runs between: full shell rect <-> taskbar target rect.
RECT g_startRect{};
RECT g_endRect{};
uint64_t g_startMs = 0;

void ReleaseDib(HDC& dc, HBITMAP& bmp, HGDIOBJ& old, void*& bits) {
    if (dc) {
        if (old) {
            SelectObject(dc, old);
            old = nullptr;
        }
        DeleteDC(dc);
        dc = nullptr;
    }
    if (bmp) {
        DeleteObject(bmp);
        bmp = nullptr;
    }
    bits = nullptr;
}

bool CreateTopDownDib(HDC& dc, HBITMAP& bmp, HGDIOBJ& old, void*& bits, int w, int h) {
    dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down DIB
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* mem = nullptr;
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &mem, nullptr, 0);
    if (!bmp || !mem) {
        DeleteDC(dc);
        dc = nullptr;
        bmp = nullptr;
        return false;
    }
    old = SelectObject(dc, bmp);
    if (!old || old == HGDI_ERROR) {
        old = nullptr;
        DeleteObject(bmp);
        bmp = nullptr;
        DeleteDC(dc);
        dc = nullptr;
        return false;
    }
    bits = mem;
    return true;
}

void FreeFrameSurface() {
    ReleaseDib(g_frameDc, g_frameDib, g_frameOld, g_frameBits);
    g_frameW = 0;
    g_frameH = 0;
}

void FreeSnapshot() {
    FreeFrameSurface();
    ReleaseDib(g_snapDc, g_snapDib, g_snapOld, g_snapBits);
    g_snapW = 0;
    g_snapH = 0;
}

bool EnsureFrameSurface() {
    if (g_frameDc && g_frameW == g_snapW && g_frameH == g_snapH) return true;
    FreeFrameSurface();
    if (!CreateTopDownDib(g_frameDc, g_frameDib, g_frameOld, g_frameBits, g_snapW, g_snapH)) return false;
    g_frameW = g_snapW;
    g_frameH = g_snapH;
    return true;
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool EnsureOverlay(HWND owner) {
    if (g_overlay && IsWindow(g_overlay)) return true;
    g_overlay = nullptr;
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = inst;
    wc.lpszClassName = kOverlayClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    // Owned by the shell so it always sits above it and disappears with it;
    // WS_EX_TRANSPARENT keeps every pixel click-through during the transition.
    g_overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                                kOverlayClass, L"", WS_POPUP, 0, 0, 1, 1, owner, nullptr, inst, nullptr);
    return g_overlay != nullptr;
}

// Captures the screen rectangle where the shell currently sits. Pixels outside
// the virtual screen stay zero-alpha transparent so a half off-screen window
// still animates its visible part. Returns false without touching state on
// failure.
bool CaptureSnapshot(const RECT& wr) {
    FreeSnapshot();
    const int w = wr.right - wr.left;
    const int h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0 || w > kMaxSnapshotDim || h > kMaxSnapshotDim) return false;
    if (!CreateTopDownDib(g_snapDc, g_snapDib, g_snapOld, g_snapBits, w, h)) return false;
    g_snapW = w;
    g_snapH = h;
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    RECT vis{ vx, vy, vx + GetSystemMetrics(SM_CXVIRTUALSCREEN), vy + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
    RECT inter{};
    if (!IntersectRect(&inter, &wr, &vis)) {
        FreeSnapshot();
        return false;
    }
    HDC sdc = GetDC(nullptr);
    if (!sdc) {
        FreeSnapshot();
        return false;
    }
    DwmFlush();
    const BOOL ok = BitBlt(g_snapDc, inter.left - wr.left, inter.top - wr.top,
                           inter.right - inter.left, inter.bottom - inter.top,
                           sdc, inter.left, inter.top, SRCCOPY);
    ReleaseDC(nullptr, sdc);
    if (!ok) {
        FreeSnapshot();
        return false;
    }
    // Screen BitBlt does not fill the alpha byte; the captured region is the
    // opaque composite of the shell over the desktop, so mark it opaque.
    const int x0 = inter.left - wr.left, x1 = inter.right - wr.left;
    const int y0 = inter.top - wr.top, y1 = inter.bottom - wr.top;
    auto* base = static_cast<uint8_t*>(g_snapBits);
    for (int y = y0; y < y1; ++y) {
        uint8_t* row = base + size_t(y) * size_t(w) * 4;
        for (int x = x0; x < x1; ++x) row[size_t(x) * 4 + 3] = 255;
    }
    return true;
}

// Pushes a fully transparent frame of the current window size, hiding the
// shell's layered surface without moving or resizing the real window.
bool BlankOwner(HWND hwnd) {
    RECT wr{};
    GetWindowRect(hwnd, &wr);
    const int w = wr.right - wr.left;
    const int h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0) return false;
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    if (!CreateTopDownDib(dc, bmp, old, bits, w, h)) return false;
    std::memset(bits, 0, size_t(w) * size_t(h) * 4);
    HDC sdc = GetDC(nullptr);
    bool ok = false;
    if (sdc) {
        POINT dst{ wr.left, wr.top };
        POINT src{ 0, 0 };
        SIZE sz{ w, h };
        BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        ok = UpdateLayeredWindow(hwnd, sdc, &dst, &sz, dc, &src, 0, &blend, ULW_ALPHA) != FALSE;
        ReleaseDC(nullptr, sdc);
    }
    ReleaseDib(dc, bmp, old, bits);
    return ok;
}

// Where the shrink lands: the centre of the taskbar strip on the monitor's
// taskbar edge (bottom unless the taskbar sits elsewhere), aligned with the
// window's horizontal centre. Auto-hidden taskbars and taskbar-less monitors
// aim at the bottom edge of the monitor.
RECT TaskbarTargetRect(const RECT& full) {
    const int fw = full.right - full.left;
    const int fh = full.bottom - full.top;
    const long ew = std::max<long>(28, static_cast<long>(std::lround(fw * 0.045)));
    const long eh = std::max<long>(20, static_cast<long>(std::lround(double(ew) * double(fh) / double(std::max(1, fw)))));
    RECT area = full;
    RECT work = full;
    MONITORINFO mi{ sizeof(mi) };
    if (GetMonitorInfoW(MonitorFromRect(&full, MONITOR_DEFAULTTONEAREST), &mi)) {
        area = mi.rcMonitor;
        work = mi.rcWork;
    }
    const long thickBottom = area.bottom - work.bottom;
    const long thickLeft = work.left - area.left;
    const long thickRight = area.right - work.right;
    const long thickTop = work.top - area.top;
    long cx = (full.left + full.right) / 2;
    long cy = (full.top + full.bottom) / 2;
    if (thickBottom >= 8) {
        cx = std::clamp<long>(cx, area.left + ew / 2, std::max(area.left + ew / 2, area.right - ew / 2));
        cy = work.bottom + thickBottom / 2;
    } else if (thickLeft >= 8) {
        cx = area.left + thickLeft / 2;
        cy = std::clamp<long>(cy, area.top + eh / 2, std::max(area.top + eh / 2, area.bottom - eh / 2));
    } else if (thickRight >= 8) {
        cx = area.right - thickRight / 2;
        cy = std::clamp<long>(cy, area.top + eh / 2, std::max(area.top + eh / 2, area.bottom - eh / 2));
    } else if (thickTop >= 8) {
        cx = std::clamp<long>(cx, area.left + ew / 2, std::max(area.left + ew / 2, area.right - ew / 2));
        cy = area.top + thickTop / 2;
    } else {
        cx = std::clamp<long>(cx, area.left + ew / 2, std::max(area.left + ew / 2, area.right - ew / 2));
        cy = area.bottom - eh / 2;
    }
    RECT end{ cx - ew / 2, cy - eh / 2, cx - ew / 2 + ew, cy - eh / 2 + eh };
    return end;
}

RECT LerpRect(const RECT& a, const RECT& b, float t) {
    const auto L = [t](long x, long y) {
        return static_cast<long>(std::lround(double(x) + (double(y) - double(x)) * double(t)));
    };
    return RECT{ L(a.left, b.left), L(a.top, b.top), L(a.right, b.right), L(a.bottom, b.bottom) };
}

// Scales the snapshot into the target rect, applies the fade (premultiplied)
// and pushes the frame to the overlay window.
bool PushOverlayFrame(const RECT& r, float alpha) {
    if (!g_overlay || !g_snapDc || !g_frameDc) return false;
    const uint64_t t0 = GetTickCount64();
    int w = static_cast<int>(r.right - r.left);
    int h = static_cast<int>(r.bottom - r.top);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > g_frameW || h > g_frameH) return false;
    const int a = std::clamp(static_cast<int>(std::lround(alpha * 255.0f)), 0, 255);
    HDC srcDc = g_snapDc;
    if (!(w == g_snapW && h == g_snapH && a >= 255)) {
        SetStretchBltMode(g_frameDc, HALFTONE);
        SetBrushOrgEx(g_frameDc, 0, 0, nullptr);
        if (!StretchBlt(g_frameDc, 0, 0, w, h, g_snapDc, 0, 0, g_snapW, g_snapH, SRCCOPY)) return false;
        // StretchBlt already carries the snapshot alpha; only a fading frame
        // needs the premultiplied scale pass. Full-opacity frames skip the
        // whole per-pixel loop.
        if (a < 255) {
            auto* px = static_cast<uint8_t*>(g_frameBits);
            const size_t n = size_t(w) * size_t(h);
            for (size_t i = 0; i < n; ++i) {
                const int sa = px[i * 4 + 3];
                px[i * 4 + 0] = static_cast<uint8_t>((int(px[i * 4 + 0]) * a + 127) / 255);
                px[i * 4 + 1] = static_cast<uint8_t>((int(px[i * 4 + 1]) * a + 127) / 255);
                px[i * 4 + 2] = static_cast<uint8_t>((int(px[i * 4 + 2]) * a + 127) / 255);
                px[i * 4 + 3] = static_cast<uint8_t>((sa * a + 127) / 255);
            }
        }
        srcDc = g_frameDc;
    }
    HDC sdc = GetDC(nullptr);
    if (!sdc) return false;
    POINT dst{ r.left, r.top };
    POINT src{ 0, 0 };
    SIZE sz{ w, h };
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    const BOOL ok = UpdateLayeredWindow(g_overlay, sdc, &dst, &sz, srcDc, &src, 0, &blend, ULW_ALPHA);
    ReleaseDC(nullptr, sdc);
    AnimLog("push rect=(%ld,%ld)-(%ld,%ld) a=%d ms=%llu ok=%d\n", r.left, r.top, r.right, r.bottom, a,
            static_cast<unsigned long long>(GetTickCount64() - t0), ok != FALSE);
    return ok != FALSE;
}

void HideOverlay() {
    if (g_overlay && IsWindow(g_overlay)) ShowWindow(g_overlay, SW_HIDE);
}

void FinishAnimation(HWND hwnd) {
    const Mode finishing = g_mode;
    g_mode = Mode::Idle;
    KillTimer(hwnd, WindowAnim::kAnimTimerId);
    AnimLog("finish mode=%d elapsed=%llu ovlVisible=%d\n", static_cast<int>(finishing),
            static_cast<unsigned long long>(GetTickCount64() - g_startMs),
            g_overlay && IsWindow(g_overlay) && IsWindowVisible(g_overlay) ? 1 : 0);
    if (finishing == Mode::Minimizing) {
        HideOverlay();
        if (g_owner) {
            ShowWindow(g_owner, SW_MINIMIZE);
            AnimLog("owner minimized iconic=%d\n", IsIconic(g_owner) ? 1 : 0);
        }
    } else if (finishing == Mode::Restoring) {
        // Paint the live shell before removing the snapshot so the hand-off
        // does not blink.
        if (g_owner) {
            InvalidateRect(g_owner, nullptr, FALSE);
            UpdateWindow(g_owner);
        }
        HideOverlay();
        FreeSnapshot();
    }
}

} // namespace

namespace WindowAnim {

bool Active() { return g_mode != Mode::Idle; }

bool Minimize(HWND hwnd) {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    if (g_mode != Mode::Idle) {
        // A transition was already running: the grow-back snaps to the live
        // shell so the snapshot captures what is on screen; a half-finished
        // shrink simply minimizes the rest of the way.
        const Mode was = g_mode;
        g_mode = Mode::Idle;
        KillTimer(g_owner ? g_owner : hwnd, kAnimTimerId);
        HideOverlay();
        if (was == Mode::Minimizing) {
            if (g_owner) ShowWindow(g_owner, SW_MINIMIZE);
            return false;
        }
        if (g_owner) {
            InvalidateRect(g_owner, nullptr, FALSE);
            UpdateWindow(g_owner);
        }
        FreeSnapshot();
    }
    AnimLog("minimize start\n");
    RECT wr{};
    GetWindowRect(hwnd, &wr);
    if (wr.right - wr.left < 8 || wr.bottom - wr.top < 8) return false;
    if (!CaptureSnapshot(wr)) return false;
    AnimLog("captured %dx%d\n", g_snapW, g_snapH);
    if (!EnsureOverlay(hwnd) || !EnsureFrameSurface()) {
        FreeSnapshot();
        return false;
    }
    g_owner = hwnd;
    g_startRect = wr;
    g_endRect = TaskbarTargetRect(wr);
    // Show the overlay with the live snapshot before blanking the shell so
    // the desktop never flashes through between the two layers.
    ShowWindow(g_overlay, SW_SHOWNA);
    if (!PushOverlayFrame(g_startRect, 1.0f)) {
        HideOverlay();
        FreeSnapshot();
        return false;
    }
    const bool blankOk = BlankOwner(hwnd);
    AnimLog("blank owner ok=%d\n", blankOk ? 1 : 0);
    if (!blankOk) {
        HideOverlay();
        FreeSnapshot();
        return false;
    }
    g_mode = Mode::Minimizing;
    g_startMs = GetTickCount64();
    SetTimer(hwnd, kAnimTimerId, kFrameMs, nullptr);
    AnimLog("minimize armed\n");
    return true;
}

bool OnRestore(HWND hwnd) {
    if (g_mode == Mode::Minimizing) {
        // Restored before the shrink finished: drop the transition and let
        // the caller paint the live shell.
        g_mode = Mode::Idle;
        KillTimer(hwnd, kAnimTimerId);
        HideOverlay();
        FreeSnapshot();
        return false;
    }
    if (g_mode != Mode::Idle || !g_snapDc) return false;
    RECT wr{};
    GetWindowRect(hwnd, &wr);
    const int w = wr.right - wr.left;
    const int h = wr.bottom - wr.top;
    // A DPI change or a differently-sized restore invalidates the snapshot.
    if (IsIconic(hwnd) || IsZoomed(hwnd) || !IsWindowVisible(hwnd) ||
        std::abs(w - g_snapW) > 2 || std::abs(h - g_snapH) > 2) {
        FreeSnapshot();
        return false;
    }
    if (!EnsureOverlay(hwnd) || !EnsureFrameSurface()) {
        FreeSnapshot();
        return false;
    }
    g_owner = hwnd;
    g_startRect = TaskbarTargetRect(wr);
    g_endRect = wr;
    // Show the overlay first and blank the shell layer while the first frame
    // is fully transparent; the shell's own surface is already blank from
    // the shrink, so nothing flashes between the two layers.
    ShowWindow(g_overlay, SW_SHOWNA);
    if (!PushOverlayFrame(g_startRect, 0.0f)) {
        HideOverlay();
        FreeSnapshot();
        return false;
    }
    if (!BlankOwner(hwnd)) {
        HideOverlay();
        FreeSnapshot();
        return false;
    }
    g_mode = Mode::Restoring;
    g_startMs = GetTickCount64();
    SetTimer(hwnd, kAnimTimerId, kFrameMs, nullptr);
    AnimLog("restore armed\n");
    return true;
}

void OnMinimized(HWND hwnd) {
    if (g_mode == Mode::Minimizing) {
        // Windows minimized the window by another path mid-shrink; the
        // snapshot stays valid so the grow-back still works on restore.
        g_mode = Mode::Idle;
        KillTimer(hwnd, kAnimTimerId);
        HideOverlay();
    }
}

void Tick(HWND hwnd) {
    if (g_mode == Mode::Idle) {
        KillTimer(hwnd, kAnimTimerId);
        return;
    }
    if (!g_overlay || !IsWindow(g_overlay) || !g_snapDc) {
        g_mode = Mode::Idle;
        KillTimer(hwnd, kAnimTimerId);
        HideOverlay();
        FreeSnapshot();
        if (g_owner) InvalidateRect(g_owner, nullptr, FALSE);
        return;
    }
    const DWORD dur = g_mode == Mode::Minimizing ? kMinimizeMs : kRestoreMs;
    const uint64_t elapsed = GetTickCount64() - g_startMs;
    const float t = float(std::min<uint64_t>(elapsed, dur)) / float(dur);
    float p = 0.0f;
    float alpha = 1.0f;
    if (g_mode == Mode::Minimizing) {
        // Plain ease-in into the taskbar; the fade only kisses the tail so
        // the motion reads as a quick minimize, not a produced transition.
        p = t * t;
        const float f = std::clamp((t - 0.72f) / 0.28f, 0.0f, 1.0f);
        alpha = 1.0f - f * f * (3.0f - 2.0f * f);
    } else {
        // Ease-out restore with a brief fade-in at the start.
        const float inv = 1.0f - t;
        p = 1.0f - inv * inv;
        const float f = std::clamp(t / 0.22f, 0.0f, 1.0f);
        alpha = f * f * (3.0f - 2.0f * f);
    }
    const RECT cur = LerpRect(g_startRect, g_endRect, p);
    AnimLog("tick mode=%d el=%llu t=%.3f p=%.3f a=%.3f\n", static_cast<int>(g_mode),
            static_cast<unsigned long long>(elapsed), t, p, alpha);
    const bool frameOk = PushOverlayFrame(cur, alpha);
    if (frameOk && t < 1.0f) return;
    FinishAnimation(hwnd);
}

void Shutdown(HWND hwnd) {
    g_mode = Mode::Idle;
    if (hwnd) KillTimer(hwnd, kAnimTimerId);
    if (g_overlay && IsWindow(g_overlay)) DestroyWindow(g_overlay);
    g_overlay = nullptr;
    FreeSnapshot();
    g_owner = nullptr;
}

} // namespace WindowAnim
