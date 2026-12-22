// Minimize / restore transition for the layered shell window.
#pragma once
#include <windows.h>

// The shell keeps its real window rect for the whole transition: an owned,
// click-through per-pixel-alpha overlay slides a snapshot of the shell into
// the taskbar (minimize) or grows it back out (restore) while the shell's own
// layered surface is blanked. The shell only minimizes at the end of the
// shrink, so the taskbar restore placement stays the real window rect.
namespace WindowAnim {
inline constexpr UINT_PTR kAnimTimerId = 2;

// True while the overlay owns the visible frame; the host must not paint the
// shell's layered surface during that window.
bool Active();
// Starts the shrink-to-taskbar transition. Returns true when the animation
// took ownership of the minimize (the module calls ShowWindow(SW_MINIMIZE)
// when it finishes); false means the caller should minimize as usual.
bool Minimize(HWND hwnd);
// Called from WM_SIZE for non-minimized sizes. Returns true when the restore
// transition started, in which case the caller must not invalidate the
// window: the module repaints it once the overlay has finished.
bool OnRestore(HWND hwnd);
// WM_SIZE(SIZE_MINIMIZED) hook: stops an in-flight shrink if Windows
// minimized the window by another path.
void OnMinimized(HWND hwnd);
// Animation frame; driven by WM_TIMER(kAnimTimerId).
void Tick(HWND hwnd);
// Releases timer, overlay and surfaces; called from WM_DESTROY.
void Shutdown(HWND hwnd);
} // namespace WindowAnim
