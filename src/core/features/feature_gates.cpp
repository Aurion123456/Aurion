#include "core/features/feature_gates.hpp"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace FeatureGates
{
namespace
{
std::wstring AppDataDirectory()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return L".";

    std::wstring path(buffer, len);
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/'))
        path.pop_back();
    return path;
}

std::wstring AurionDataDirectory()
{
    return AppDataDirectory() + L"\\Aurion";
}

std::wstring MarkerPath(const wchar_t* name)
{
    return AurionDataDirectory() + L"\\" + name;
}

bool MarkerPresent(const wchar_t* name)
{
    const std::wstring path = MarkerPath(name);
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES;
}

// One cached marker poll: present is refreshed at most every 500 ms, and only
// the caller that claims the tick slot pays the GetFileAttributes call.
struct PolledMarker
{
    std::atomic<bool> present{false};
    std::atomic<ULONGLONG> lastPollTick{0};
    // Set* bumps the generation under publishMutex before publishing the new
    // cached state. A poll that started its filesystem check before that bump
    // must not overwrite the newer value when it finishes.
    std::atomic<uint64_t> generation{0};
    std::mutex publishMutex;
};

PolledMarker& LogsMarker()
{
    static PolledMarker marker;
    return marker;
}

PolledMarker& InternalUIMarker()
{
    static PolledMarker marker;
    return marker;
}

PolledMarker& AutoUpdateMarker()
{
    static PolledMarker marker;
    return marker;
}

PolledMarker& AutoExecMarker()
{
    static PolledMarker marker;
    return marker;
}

PolledMarker& McpMarker()
{
    static PolledMarker marker;
    return marker;
}

bool PollMarker(PolledMarker& marker, const wchar_t* name)
{
    const ULONGLONG now = GetTickCount64();
    ULONGLONG last = marker.lastPollTick.load(std::memory_order_acquire);
    if (now - last >= 500 && marker.lastPollTick.compare_exchange_strong(last, now, std::memory_order_acq_rel))
    {
        const uint64_t generationBefore = marker.generation.load(std::memory_order_acquire);
        const bool present = MarkerPresent(name);
        std::lock_guard<std::mutex> lock(marker.publishMutex);
        if (marker.generation.load(std::memory_order_acquire) == generationBefore)
            marker.present.store(present, std::memory_order_release);
    }
    return marker.present.load(std::memory_order_acquire);
}

void UpdatePolledMarker(PolledMarker& marker, bool present)
{
    std::lock_guard<std::mutex> lock(marker.publishMutex);
    marker.generation.fetch_add(1, std::memory_order_acq_rel);
    marker.present.store(present, std::memory_order_release);
    marker.lastPollTick.store(GetTickCount64(), std::memory_order_release);
}

bool SetMarkerPresent(const wchar_t* name, bool present)
{
    const std::wstring dir = AurionDataDirectory();
    CreateDirectoryW(dir.c_str(), nullptr);

    const std::wstring path = MarkerPath(name);
    if (!present)
    {
        if (DeleteFileW(path.c_str()))
            return true;
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
    {
        CloseHandle(file);
        return true;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS)
        return true;

    file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    CloseHandle(file);
    return true;
}
} // namespace

bool OthEnabled()
{
    return !MarkerPresent(L"oth.off");
}

bool RaknetEnabled()
{
    return !MarkerPresent(L"raknet.off");
}

bool NetEnabled()
{
    return MarkerPresent(L"net.on");
}

bool Logs()
{
    return PollMarker(LogsMarker(), L"logs.on");
}

bool InternalUI()
{
    return !PollMarker(InternalUIMarker(), L"internal-ui.off");
}

bool AutoUpdateEnabled()
{
    return PollMarker(AutoUpdateMarker(), L"auto-update.on");
}

bool AutoExecEnabled()
{
    return !PollMarker(AutoExecMarker(), L"autoexec.off");
}

bool McpEnabled()
{
    return PollMarker(McpMarker(), L"mcp.on");
}

void SetOthEnabled(bool enabled)
{
    SetMarkerPresent(L"oth.off", !enabled);
}

void SetRaknetEnabled(bool enabled)
{
    SetMarkerPresent(L"raknet.off", !enabled);
}

void SetLogsEnabled(bool enabled)
{
    if (SetMarkerPresent(L"logs.on", enabled))
        UpdatePolledMarker(LogsMarker(), enabled);
}

void SetInternalUIEnabled(bool enabled)
{
    if (SetMarkerPresent(L"internal-ui.off", !enabled))
        UpdatePolledMarker(InternalUIMarker(), !enabled);
}

void SetAutoUpdateEnabled(bool enabled)
{
    if (SetMarkerPresent(L"auto-update.on", enabled))
        UpdatePolledMarker(AutoUpdateMarker(), enabled);
}

void SetAutoExecEnabled(bool enabled)
{
    if (SetMarkerPresent(L"autoexec.off", !enabled))
        UpdatePolledMarker(AutoExecMarker(), !enabled);
}

void SetMcpEnabled(bool enabled)
{
    if (SetMarkerPresent(L"mcp.on", enabled))
        UpdatePolledMarker(McpMarker(), enabled);
}
} // namespace FeatureGates
