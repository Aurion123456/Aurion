#include "client/env/libs/input/Input.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/http/http.hpp"
#include "client/env/yielding/yielding.hpp"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

namespace
{
std::wstring Utf8ToWide(const std::string& text)
{
    if (text.empty())
        return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0)
        return {};
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), needed);
    return wide;
}

std::string WideToUtf8(const std::wstring& wide)
{
    if (wide.empty())
        return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0)
        return {};
    std::string text(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text.data(), needed, nullptr, nullptr);
    return text;
}

// MessageBox must stay off the game thread (debUNC requires Heartbeat to keep
// firing while the dialog is open) and return the button actually clicked.
// YieldWithCompletion suspends the calling script thread until the dialog
// closes; this single tracked worker serializes the dialogs, and the bounded
// FIFO stops repeated calls from manufacturing threads or windows without
// limit. ResetLibraryState joins the worker before the state that owns the
// yielded threads is torn down.
struct MessageBoxJob
{
    std::string text;
    std::string caption;
    UINT flags = MB_OK;
    std::function<void(Yielded)> complete;
};

constexpr size_t kMaxPendingMessageBoxes = 8;
std::mutex MessageBoxMutex;
std::condition_variable MessageBoxCv;
std::condition_variable MessageBoxIdleCv;
std::deque<MessageBoxJob> MessageBoxQueue;
std::thread MessageBoxWorkerThread;
bool MessageBoxStop = false;
DWORD MessageBoxThreadId = 0;

void CloseActiveMessageBox()
{
    DWORD threadId = 0;
    {
        std::lock_guard<std::mutex> lock(MessageBoxMutex);
        threadId = MessageBoxThreadId;
    }
    if (!threadId)
        return;

    EnumThreadWindows(
        threadId,
        [](HWND hwnd, LPARAM) -> BOOL
        {
            wchar_t className[32]{};
            if (GetClassNameW(hwnd, className, static_cast<int>(std::size(className))) &&
                wcscmp(className, L"#32770") == 0)
            {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
            return TRUE;
        },
        0);
}

void MessageBoxWorker()
{
    for (;;)
    {
        MessageBoxJob job;
        {
            std::unique_lock<std::mutex> lock(MessageBoxMutex);
            MessageBoxCv.wait(lock, [] { return MessageBoxStop || !MessageBoxQueue.empty(); });
            if (MessageBoxStop)
                return;
            job = std::move(MessageBoxQueue.front());
            MessageBoxQueue.pop_front();
            // Publish the worker id before creating the window so a reset can
            // keep posting WM_CLOSE until the dialog is actually visible.
            MessageBoxThreadId = GetCurrentThreadId();
        }

        const int result = MessageBoxA(nullptr, job.text.c_str(), job.caption.c_str(), job.flags);

        bool completeAllowed = false;
        {
            std::lock_guard<std::mutex> lock(MessageBoxMutex);
            MessageBoxThreadId = 0;
            completeAllowed = !MessageBoxStop;
            MessageBoxIdleCv.notify_all();
        }

        if (completeAllowed && job.complete)
        {
            try
            {
                job.complete(
                    [result](lua_State* L) -> int
                    {
                        lua_pushinteger(L, result);
                        return 1;
                    });
            }
            catch (...)
            {
                // A failed resume enqueue must not terminate the worker.
            }
        }
    }
}

bool EnqueueMessageBox(std::string text, std::string caption, UINT flags,
                       std::function<void(Yielded)> complete)
{
    std::lock_guard<std::mutex> lock(MessageBoxMutex);
    if (MessageBoxStop || MessageBoxQueue.size() >= kMaxPendingMessageBoxes)
        return false;

    try
    {
        MessageBoxQueue.push_back({std::move(text), std::move(caption), flags, std::move(complete)});
    }
    catch (...)
    {
        return false;
    }

    if (!MessageBoxWorkerThread.joinable())
    {
        try
        {
            MessageBoxWorkerThread = std::thread(MessageBoxWorker);
        }
        catch (const std::system_error&)
        {
            MessageBoxQueue.pop_back();
            return false;
        }
    }
    MessageBoxCv.notify_one();
    return true;
}

// Executor input has to reach Roblox even when it is not the foreground
// window, which keybd_event/mouse_event cannot do: those inject into the
// focused window's queue, so every debUNC input test failed with "the
// input wasn't detected while Roblox wasn't focused". Posting the messages
// straight to the client window works regardless of focus.
HWND RobloxWindow()
{
    // Pick the largest visible top-level window owned by this process: the
    // game view. The old code trusted the first window whose title was
    // "Roblox", but the client also creates small hidden windows with that
    // title, and mapping client coordinates through one of those put every
    // synthetic cursor move and click outside the real viewport.
    struct Finder
    {
        DWORD pid;
        HWND result;
        long long bestArea;
    } finder{GetCurrentProcessId(), nullptr, 0};

    EnumWindows(
        [](HWND hwnd, LPARAM param) -> BOOL
        {
            auto* f = reinterpret_cast<Finder*>(param);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != f->pid || !IsWindowVisible(hwnd))
                return TRUE;

            RECT rc{};
            if (!GetClientRect(hwnd, &rc))
                return TRUE;

            const long long width = static_cast<long long>(rc.right) - rc.left;
            const long long height = static_cast<long long>(rc.bottom) - rc.top;
            const long long area = width * height;
            if (width < 200 || height < 200 || area <= f->bestArea)
                return TRUE;

            f->result = hwnd;
            f->bestArea = area;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&finder));

    if (finder.result)
        return finder.result;

    if (HWND byClass = FindWindowA(("WINDOWSCLIENT"), nullptr))
        return byClass;

    return FindWindowA(nullptr, ("Roblox"));
}

// Roblox's UserInputService only tracks keys that arrive while its window
// owns the input focus, so a plain PostMessage updates nothing. Send the
// key through the real input queue (SendInput) after making the client
// foreground, and keep the window's previous state so the caller's focus
// is not stolen permanently.
// Generic "become the foreground window" helper: attaching our input queue
// to the thread that currently owns the foreground window is what makes
// SetForegroundWindow legal for a background process.
void ForceForeground(HWND hwnd)
{
    if (!hwnd || GetForegroundWindow() == hwnd)
        return;

    // SetForegroundWindow is refused for a background process unless its
    // input queue is attached to the thread that currently owns the
    // foreground window, so attach to *that* thread before asking (the
    // previous code attached to the target thread, which never grants the
    // permission, so focus stealing silently failed and every synthetic
    // click and key landed in whatever app the user had in front).
    const DWORD thisThread = GetCurrentThreadId();
    HWND fg = GetForegroundWindow();
    const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD targetThread = GetWindowThreadProcessId(hwnd, nullptr);

    const bool attachFg = fgThread && fgThread != thisThread && AttachThreadInput(thisThread, fgThread, TRUE);
    const bool attachTarget = targetThread && targetThread != thisThread && targetThread != fgThread &&
                              AttachThreadInput(thisThread, targetThread, TRUE);

    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    SetFocus(hwnd);

    if (attachTarget)
        AttachThreadInput(thisThread, targetThread, FALSE);
    if (attachFg)
        AttachThreadInput(thisThread, fgThread, FALSE);
}

void BringClientForeground(HWND hwnd)
{
    if (!hwnd || GetForegroundWindow() == hwnd)
        return;
    ForceForeground(hwnd);
}

// Diagnostics / shim helper: try to make the client the foreground window
// and report whether the attempt succeeded.
bool FocusClient()
{
    HWND hwnd = RobloxWindow();
    if (!hwnd)
        return false;
    BringClientForeground(hwnd);
    return GetForegroundWindow() == hwnd;
}

void PostKey(UINT message, WPARAM key, LPARAM extra = 0)
{
    HWND hwnd = RobloxWindow();
    if (!hwnd)
        return;

    BringClientForeground(hwnd);

    const bool up = (message == WM_KEYUP || message == WM_SYSKEYUP);

    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = static_cast<WORD>(key);
    in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC));
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    SendInput(1, &in, sizeof(INPUT));

    // Mirror the message so window-proc based handlers also see it.
    const UINT scan = MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC) << 16;
    PostMessageA(hwnd, message, key, scan | extra);
}

// Synthetic clicks only register when the cursor actually sits inside the
// game's client area, so park it in the middle of the viewport first when
// it is somewhere else (other monitor, over another window, off-screen).
void EnsureCursorInClient(HWND hwnd)
{
    RECT rc{};
    POINT p{};
    if (!GetClientRect(hwnd, &rc) || !GetCursorPos(&p))
        return;

    POINT client = p;
    ScreenToClient(hwnd, &client);
    if (client.x >= 0 && client.y >= 0 && client.x < rc.right && client.y < rc.bottom)
        return;

    client.x = (rc.right - rc.left) / 2;
    client.y = (rc.bottom - rc.top) / 2;
    ClientToScreen(hwnd, &client);
    SetCursorPos(client.x, client.y);
}

int clamp_to_int(long long v)
{
    if (v > INT_MAX)
        return INT_MAX;
    if (v < INT_MIN)
        return INT_MIN;
    return static_cast<int>(v);
}

int scale_wheel_delta(lua_Integer delta)
{
    constexpr long long kMaxNotches = INT_MAX / WHEEL_DELTA;
    long long notches = static_cast<long long>(delta);
    if (notches > kMaxNotches)
        notches = kMaxNotches;
    if (notches < -kMaxNotches)
        notches = -kMaxNotches;
    return static_cast<int>(notches * WHEEL_DELTA);
}

void PostMouse(UINT message, WPARAM flags, int x, int y)
{
    HWND hwnd = RobloxWindow();
    if (!hwnd)
        return;

    BringClientForeground(hwnd);

    if (message == WM_MOUSEMOVE)
    {
        // Roblox samples the real cursor, so SetCursorPos alone is what the
        // game sees. The previous SendInput(MOUSEEVENTF_ABSOLUTE) pair used
        // the already-converted screen point as if it were a 0..65535
        // fraction, which threw the cursor to a corner and pinned it there:
        // every mouse test then read one frozen GetMouseLocation value.
        RECT rc{};
        if (GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0)
        {
            if (x < 0)
                x = 0;
            if (y < 0)
                y = 0;
            if (x > rc.right - 1)
                x = rc.right - 1;
            if (y > rc.bottom - 1)
                y = rc.bottom - 1;
        }

        POINT screen{x, y};
        ClientToScreen(hwnd, &screen);
        SetCursorPos(screen.x, screen.y);
        return;
    }

    EnsureCursorInClient(hwnd);
    PostMessageA(hwnd, message, flags, MAKELPARAM(x, y));
}
} // namespace

int Input::setclipboard(lua_State* L)
{
    if (!lua_isstring(L, 1))
        return 0;

    size_t len = 0;
    const char* text = lua_tolstring(L, 1, &len);
    if (!text)
        return 0;

    // The OS clipboard is the single source of truth; no process-side cache,
    // so external clipboard changes are visible to getclipboard immediately.
    const std::string utf8(text, len);
    const std::wstring wide = Utf8ToWide(utf8);

    // Best-effort write to the OS clipboard. One attempt, no retry loop: a
    // held clipboard must never stall the script thread waiting on WaitFor.
    if (OpenClipboard(nullptr))
    {
        EmptyClipboard();
        if (!wide.empty())
        {
            const size_t wideBytes = (wide.size() + 1) * sizeof(wchar_t);
            HGLOBAL hWide = GlobalAlloc(GMEM_MOVEABLE, wideBytes);
            if (hWide)
            {
                wchar_t* pWide = static_cast<wchar_t*>(GlobalLock(hWide));
                if (pWide)
                {
                    std::memcpy(pWide, wide.c_str(), wideBytes);
                    GlobalUnlock(hWide);
                    if (!SetClipboardData(CF_UNICODETEXT, hWide))
                        GlobalFree(hWide);
                }
                else
                {
                    GlobalFree(hWide);
                }
            }
            // Legacy CF_TEXT mirror for ANSI-only paste targets.
            if (len > 0 && len < static_cast<size_t>(-1))
            {
                HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, len + 1);
                if (hMem)
                {
                    char* pMem = static_cast<char*>(GlobalLock(hMem));
                    if (pMem)
                    {
                        std::memcpy(pMem, text, len);
                        pMem[len] = '\0';
                        GlobalUnlock(hMem);
                        if (!SetClipboardData(CF_TEXT, hMem))
                            GlobalFree(hMem);
                    }
                    else
                    {
                        GlobalFree(hMem);
                    }
                }
            }
        }
        CloseClipboard();
    }
    return 0;
}

int Input::getclipboard(lua_State* L)
{
    std::string value;
    if (OpenClipboard(nullptr))
    {
        if (HANDLE hData = GetClipboardData(CF_UNICODETEXT))
        {
            const wchar_t* pWide = static_cast<const wchar_t*>(GlobalLock(hData));
            if (pWide)
            {
                const SIZE_T bytes = GlobalSize(hData);
                size_t wideLen = 0;
                const size_t capacity = bytes / sizeof(wchar_t);
                while (wideLen < capacity && pWide[wideLen] != L'\0')
                    ++wideLen;
                value = WideToUtf8(std::wstring(pWide, wideLen));
                GlobalUnlock(hData);
            }
        }
        else if (HANDLE hText = GetClipboardData(CF_TEXT))
        {
            const char* pszText = static_cast<const char*>(GlobalLock(hText));
            if (pszText)
            {
                const SIZE_T size = GlobalSize(hText);
                size_t textLen = 0;
                if (size > 0)
                {
                    const char* end = pszText + size;
                    while (pszText + textLen < end && pszText[textLen] != '\0')
                        ++textLen;
                }
                // CF_TEXT is in the system ANSI code page; widen then encode UTF-8
                // so non-ASCII text survives the Luau string boundary.
                if (textLen > 0)
                {
                    const int needed = MultiByteToWideChar(CP_ACP, 0, pszText, static_cast<int>(textLen), nullptr, 0);
                    if (needed > 0)
                    {
                        std::wstring wide(static_cast<size_t>(needed), L'\0');
                        MultiByteToWideChar(CP_ACP, 0, pszText, static_cast<int>(textLen), wide.data(), needed);
                        value = WideToUtf8(wide);
                    }
                }
                GlobalUnlock(hText);
            }
        }
        CloseClipboard();
    }
    lua_pushlstring(L, value.data(), value.size());
    return 1;
}

int Input::messagebox(lua_State* L)
{
    const char* text = luaL_checkstring(L, 1);
    const char* caption = luaL_checkstring(L, 2);
    int flags = luaL_optinteger(L, 3, MB_OK);

    std::string sText = text ? text : "";
    std::string sCaption = caption ? caption : "";
    const UINT flagsValue = static_cast<UINT>(flags);

    // Yield instead of returning a guessed default: the dialog owns a worker
    // thread, the script thread suspends until the user closes it, and the
    // resume pushes the real MessageBoxA button id (IDOK/IDYES/IDCANCEL/...).
    if (lua_isyieldable(L))
    {
        auto start = [text = std::move(sText), caption = std::move(sCaption), flagsValue](
                         std::function<void(Yielded)> complete) mutable
        {
            return EnqueueMessageBox(std::move(text), std::move(caption), flagsValue, std::move(complete));
        };
        return Yielding::YieldWithCompletion(L, start);
    }

    // No yielding allowed on this Lua thread: the only way to report the
    // clicked button is the blocking call. Script execution paths are
    // yieldable, so this is reserved for unusual native callers.
    const int result = MessageBoxA(nullptr, sText.c_str(), sCaption.c_str(), flagsValue);
    lua_pushinteger(L, result);
    return 1;
}

void Input::ResetLibraryState()
{
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(MessageBoxMutex);
        MessageBoxStop = true;
        MessageBoxQueue.clear();
        worker = std::move(MessageBoxWorkerThread);
    }
    MessageBoxCv.notify_all();

    // The worker may have popped a job but not created its window yet, so keep
    // closing until it drops the active thread id instead of joining a thread
    // that is about to block in MessageBoxA.
    for (;;)
    {
        CloseActiveMessageBox();
        std::unique_lock<std::mutex> lock(MessageBoxMutex);
        if (MessageBoxThreadId == 0)
            break;
        MessageBoxIdleCv.wait_for(lock, std::chrono::milliseconds(10));
    }

    if (worker.joinable())
    {
        if (worker.get_id() == std::this_thread::get_id())
            worker.detach();
        else
            worker.join();
    }

    std::lock_guard<std::mutex> lock(MessageBoxMutex);
    MessageBoxStop = false;
    MessageBoxThreadId = 0;
}

int Input::isrbxactive(lua_State* L)
{
    // RobloxWindow() already picks the game view; FindWindowA("Roblox")
    // hit stale helper windows and reported false negatives.
    HWND hwnd = RobloxWindow();
    const bool active = hwnd && GetForegroundWindow() == hwnd;
    lua_pushboolean(L, active ? 1 : 0);
    return 1;
}

int Input::iswindowactive(lua_State* L)
{
    HWND hwnd = GetForegroundWindow();
    DWORD pid = 0;
    if (hwnd)
        GetWindowThreadProcessId(hwnd, &pid);
    lua_pushboolean(L, pid != 0 && pid == GetCurrentProcessId() ? 1 : 0);
    return 1;
}

int Input::keypress(lua_State* L)
{
    const lua_Integer key = luaL_checkinteger(L, 1);
    if (key < 0 || key > 255)
    {
        return 0;
    }

    PostKey(WM_KEYDOWN, static_cast<WPARAM>(key));
    return 0;
}

int Input::keyrelease(lua_State* L)
{
    const lua_Integer key = luaL_checkinteger(L, 1);
    if (key < 0 || key > 255)
    {
        return 0;
    }

    // 0xC0000000 is the "previous state down" bit a key-up must carry.
    PostKey(WM_KEYUP, static_cast<WPARAM>(key), 0xC0000000);
    return 0;
}

static POINT CurrentClientCursor()
{
    POINT cursor{};
    GetCursorPos(&cursor);
    HWND hwnd = RobloxWindow();
    if (hwnd)
        ScreenToClient(hwnd, &cursor);
    return cursor;
}

int Input::mouse1click(lua_State* L)
{
    POINT p = CurrentClientCursor();
    PostMouse(WM_LBUTTONDOWN, MK_LBUTTON, p.x, p.y);
    PostMouse(WM_LBUTTONUP, 0, p.x, p.y);
    return 0;
}

int Input::mouse1press(lua_State* L)
{
    POINT p = CurrentClientCursor();
    PostMouse(WM_LBUTTONDOWN, MK_LBUTTON, p.x, p.y);
    return 0;
}

int Input::mouse1release(lua_State* L)
{
    POINT p = CurrentClientCursor();
    PostMouse(WM_LBUTTONUP, 0, p.x, p.y);
    return 0;
}

int Input::mouse2click(lua_State* L)
{
    POINT p = CurrentClientCursor();
    PostMouse(WM_RBUTTONDOWN, MK_RBUTTON, p.x, p.y);
    PostMouse(WM_RBUTTONUP, 0, p.x, p.y);
    return 0;
}

int Input::mouse2press(lua_State* L)
{
    POINT p = CurrentClientCursor();
    PostMouse(WM_RBUTTONDOWN, MK_RBUTTON, p.x, p.y);
    return 0;
}

int Input::mouse2release(lua_State* L)
{
    POINT p = CurrentClientCursor();
    PostMouse(WM_RBUTTONUP, 0, p.x, p.y);
    return 0;
}

int Input::mousemoverel(lua_State* L)
{
    const long long x = luaL_checkinteger(L, 1);
    const long long y = luaL_checkinteger(L, 2);

    // Roblox tracks the client-relative cursor, so apply the offset to the
    // current position and post an absolute move inside the window.
    POINT cursor{};
    GetCursorPos(&cursor);
    HWND hwnd = RobloxWindow();
    if (hwnd)
        ScreenToClient(hwnd, &cursor);

    PostMouse(WM_MOUSEMOVE, 0, clamp_to_int(static_cast<long long>(cursor.x) + x),
              clamp_to_int(static_cast<long long>(cursor.y) + y));
    return 0;
}

int Input::mousemoveabs(lua_State* L)
{
    const long long x = luaL_checkinteger(L, 1);
    const long long y = luaL_checkinteger(L, 2);

    PostMouse(WM_MOUSEMOVE, 0, clamp_to_int(x), clamp_to_int(y));
    return 0;
}

int Input::inputdiag(lua_State* L)
{
    HWND hwnd = RobloxWindow();
    RECT rc{};
    POINT origin{0, 0}, cursor{};
    if (hwnd)
    {
        GetClientRect(hwnd, &rc);
        ClientToScreen(hwnd, &origin);
    }
    GetCursorPos(&cursor);

    HWND fg = GetForegroundWindow();
    char fgTitle[128]{};
    if (fg)
        GetWindowTextA(fg, fgTitle, sizeof(fgTitle) - 1);

    lua_newtable(L);
    lua_pushboolean(L, hwnd != nullptr);
    lua_setfield(L, -2, "found");
    lua_pushboolean(L, hwnd && fg == hwnd);
    lua_setfield(L, -2, "foreground");
    lua_pushstring(L, fgTitle);
    lua_setfield(L, -2, "fg_title");
    lua_pushinteger(L, rc.right - rc.left);
    lua_setfield(L, -2, "client_w");
    lua_pushinteger(L, rc.bottom - rc.top);
    lua_setfield(L, -2, "client_h");
    lua_pushinteger(L, origin.x);
    lua_setfield(L, -2, "origin_x");
    lua_pushinteger(L, origin.y);
    lua_setfield(L, -2, "origin_y");
    lua_pushinteger(L, cursor.x);
    lua_setfield(L, -2, "cursor_x");
    lua_pushinteger(L, cursor.y);
    lua_setfield(L, -2, "cursor_y");
    return 1;
}

int Input::inputsinject(lua_State* L)
{
    HWND hwnd = RobloxWindow();
    if (!hwnd)
        return 0;

    // Force the client truly to the front, then report whether Windows agreed.
    ShowWindow(hwnd, SW_RESTORE);
    const DWORD targetThread = GetWindowThreadProcessId(hwnd, nullptr);
    const DWORD thisThread = GetCurrentThreadId();
    if (targetThread != thisThread)
        AttachThreadInput(thisThread, targetThread, TRUE);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    SetFocus(hwnd);
    if (targetThread != thisThread)
        AttachThreadInput(thisThread, targetThread, FALSE);

    lua_pushboolean(L, GetForegroundWindow() == hwnd);
    return 1;
}

int Input::mousescroll(lua_State* L)
{
    const lua_Integer delta = luaL_checkinteger(L, 1);

    HWND hwnd = RobloxWindow();
    if (!hwnd)
        return 0;

    BringClientForeground(hwnd);
    EnsureCursorInClient(hwnd);

    // A real wheel injection is what UserInputService reacts to; the window
    // message is only kept as a mirror for handlers that read wParam.
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.mouseData = static_cast<DWORD>(scale_wheel_delta(delta));
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    SendInput(1, &in, sizeof(INPUT));

    // Mirror the message for handlers that read wParam: the injected wheel only
    // updates the input queue, and window-proc based code never sees it.
    POINT cursor{};
    GetCursorPos(&cursor); // screen coordinates for WM_MOUSEWHEEL

    PostMessageA(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(scale_wheel_delta(delta))),
                 MAKELPARAM(cursor.x, cursor.y));
    return 0;
}

int Input::keyclick(lua_State* L)
{
    const lua_Integer key = luaL_checkinteger(L, 1);
    if (key < 0 || key > 255)
    {
        return 0;
    }

    PostKey(WM_KEYDOWN, static_cast<WPARAM>(key));
    PostKey(WM_KEYUP, static_cast<WPARAM>(key), 0xC0000000);
    return 0;
}

inline int Input::gethwid(lua_State* L)
{
    const std::string hwid = module::core::environment::c_http::get_hwid();
    lua_pushlstring(L, hwid.data(), hwid.size());
    return 1;
}

void Input::register_lib(lua_State* L)
{
    if (!L)
        return;

    Environment->make_global(L, ("setclipboard"), Input::setclipboard, Input::funcnameinc++);
    Environment->make_global(L, ("setrbxclipboard"), Input::setclipboard, Input::funcnameinc++);
    Environment->make_global(L, ("getclipboard"), Input::getclipboard, Input::funcnameinc++);
    Environment->make_global(L, ("toclipboard"), Input::setclipboard, Input::funcnameinc++);

    Environment->make_global(L, ("messagebox"), Input::messagebox, Input::funcnameinc++);
    Environment->make_global(L, ("gethwid"), Input::gethwid, Input::funcnameinc++);
    Environment->make_global(L, ("isrbxactive"), Input::isrbxactive, Input::funcnameinc++);
    Environment->make_global(L, ("isgameactive"), Input::isrbxactive, Input::funcnameinc++);
    Environment->make_global(L, ("iswindowactive"), Input::iswindowactive, Input::funcnameinc++);

    Environment->make_global(L, ("keypress"), Input::keypress, Input::funcnameinc++);
    Environment->make_global(L, ("keyclick"), Input::keyclick, Input::funcnameinc++);
    Environment->make_global(L, ("keytap"), Input::keyclick, Input::funcnameinc++);
    Environment->make_global(L, ("keyrelease"), Input::keyrelease, Input::funcnameinc++);

    Environment->make_global(L, ("mouse1click"), Input::mouse1click, Input::funcnameinc++);
    Environment->make_global(L, ("mouse1press"), Input::mouse1press, Input::funcnameinc++);
    Environment->make_global(L, ("mouse1release"), Input::mouse1release, Input::funcnameinc++);
    Environment->make_global(L, ("mouse2click"), Input::mouse2click, Input::funcnameinc++);
    Environment->make_global(L, ("mouse2press"), Input::mouse2press, Input::funcnameinc++);
    Environment->make_global(L, ("mouse2release"), Input::mouse2release, Input::funcnameinc++);
    Environment->make_global(L, ("mousemoverel"), Input::mousemoverel, Input::funcnameinc++);
    Environment->make_global(L, ("mousemoveabs"), Input::mousemoveabs, Input::funcnameinc++);
    Environment->make_global(L, ("__inputdiag"), Input::inputdiag, Input::funcnameinc++);
    Environment->make_global(L, ("__inputsinject"), Input::inputsinject, Input::funcnameinc++);
    Environment->make_global(
        L, ("__client_focused"),
        +[](lua_State* L) -> int
        {
            // Read-only check: never steal focus. Grabbing focus makes the camera
            // lock the mouse, which then breaks every following input test.
            HWND hwnd = RobloxWindow();
            lua_pushboolean(L, hwnd && GetForegroundWindow() == hwnd);
            return 1;
        },
        Input::funcnameinc++);

    Environment->make_global(
        L, ("__wheel_os"),
        +[](lua_State* L) -> int
        {
            // VirtualInputManager collapses every wheel notch to +1, so scrolling
            // down zoomed in exactly like scrolling up. A real Win32 wheel keeps
            // both sign and magnitude but is only delivered to the foreground
            // window, so borrow the foreground for the injection and hand it
            // straight back - leaving the game focused makes the camera lock the
            // mouse and breaks the input tests that follow.
            const lua_Integer delta = luaL_checkinteger(L, 1);
            HWND hwnd = RobloxWindow();
            if (!hwnd)
            {
                lua_pushboolean(L, 0);
                return 1;
            }

            EnsureCursorInClient(hwnd);
            HWND previous = GetForegroundWindow();
            if (previous != hwnd)
                ForceForeground(hwnd);

            const bool injected = GetForegroundWindow() == hwnd;
            if (injected)
            {
                INPUT in{};
                in.type = INPUT_MOUSE;
                in.mi.mouseData = static_cast<DWORD>(scale_wheel_delta(delta));
                in.mi.dwFlags = MOUSEEVENTF_WHEEL;
                SendInput(1, &in, sizeof(INPUT));
            }

            if (injected && previous && previous != hwnd)
                ForceForeground(previous);

            lua_pushboolean(L, injected);
            return 1;
        },
        Input::funcnameinc++);

    Environment->make_global(
        L, ("__wheel_os_cycle"),
        +[](lua_State* L) -> int
        {
            // Roblox only feeds a wheel event into UserInputService when the window
            // owns the foreground, and VirtualInputManager flattens every notch to
            // +1 so scrolling down zoomed in. Borrow the foreground for a single
            // frame, inject a real wheel event that keeps the caller's sign, then
            // hand the foreground back before the next frame can lock the camera.
            const lua_Integer delta = luaL_checkinteger(L, 1);

            HWND hwnd = RobloxWindow();
            if (!hwnd)
            {
                lua_pushboolean(L, 0);
                return 1;
            }

            EnsureCursorInClient(hwnd);

            HWND previous = GetForegroundWindow();
            if (previous != hwnd)
                ForceForeground(hwnd);

            if (GetForegroundWindow() != hwnd)
            {
                lua_pushboolean(L, 0);
                return 1;
            }

            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.mouseData = static_cast<DWORD>(scale_wheel_delta(delta));
            in.mi.dwFlags = MOUSEEVENTF_WHEEL;
            SendInput(1, &in, sizeof(INPUT));

            // Let the client pump translate the wheel into an InputObject before the
            // foreground is released; 90ms covers two frames at 60Hz.
            Sleep(90);

            if (previous && previous != hwnd)
                ForceForeground(previous);

            lua_pushboolean(L, 1);
            return 1;
        },
        Input::funcnameinc++);

    Environment->make_global(
        L, ("__focus_client"),
        +[](lua_State* L) -> int
        {
            // Try to pull the client window to the front. Only when this succeeds is
            // SendInput routed at the game; otherwise the shim keeps using the
            // VirtualInputManager path, which works while unfocused.
            lua_pushboolean(L, FocusClient());
            return 1;
        },
        Input::funcnameinc++);
    Environment->make_global(L, ("mousescroll"), Input::mousescroll, Input::funcnameinc++);
}
