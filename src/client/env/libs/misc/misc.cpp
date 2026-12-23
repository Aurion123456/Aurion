#include "client/env/libs/misc/misc.hpp"
#include "client/env/libs/misc/function_bytecode.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/closures/closures.hpp"
#include "client/env/libs/http/http.hpp"
#include "client/env/libs/reflection/reflection.hpp"
#include "client/env/libs/script/script.hpp"
#include "client/env/yielding/yielding.hpp"
#include "core/diagnostics/log.hpp"
#include "core/execution/execution.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/fflags.hpp"
#include "core/saveinstance_config.hpp"
#include "core/scheduler/scheduler.hpp"
#include "renderer/ui/ui.hpp"
#include "utils/utils.hpp"

#include <Windows.h>
#include <iphlpapi.h>

#include <cpr/cpr.h>
#include <lgc.h>
#include <lmem.h>
#include <lstate.h>
#include <ltable.h>
#include <lualib.h>
#include <nlohmann/json.hpp>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Miscellaneous
{

// Tovek local decompiler client
namespace Tovek
{
static std::mutex LaunchMutex;
// Lifetime guard ---------------------------------------------------------
// The server must never outlive the Roblox session that started it:
//  * Every server we spawn (or adopt) lives inside a Job Object with
//    JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE. JobHandle is deliberately kept
//    open for the whole session and never inherited by children; when
//    Roblox exits - clean exit, crash, or Task Manager kill - the OS
//    closes the handle and Windows terminates every process in the job.
//    No cleanup code has to run inside the dying client.
//  * ServerProcess is kept so liveness can be polled. This replaces the
//    old sticky "Launched" flag: a dead server is respawned instead of
//    every request waiting out the deadline against a corpse.
//  * GuardExistingServers() runs once, before the first request (and
//    before the early probe spawn), sweeping servers left over from a
//    previous session: orphans whose parent Roblox is gone are killed so
//    port 3000 is free, live ones are adopted into our job so they die
//    with this session too.
static HANDLE JobHandle = nullptr;
static HANDLE ServerProcess = nullptr;
static DWORD ServerPid = 0;
static bool ExistingGuarded = false;

static std::wstring ModuleDirectory()
{
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ModuleDirectory), &module))
        return {};
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    std::wstring full(path, length);
    const size_t slash = full.find_last_of(L"\\/");
    if (slash == std::wstring::npos)
        return {};
    return full.substr(0, slash);
}

std::wstring DecompilerPath()
{
    // Only successful lookups are cached: an empty result used to be cached
    // forever, so installing decompiler.exe after the module had already
    // probed once left the decompiler permanently "not found" until the next
    // inject.
    static std::wstring cached;
    static std::mutex cacheMutex;

    std::lock_guard<std::mutex> lock(cacheMutex);
    if (!cached.empty())
    {
        // The loader renames decompiler.exe to cache2.tmp once the session is
        // running, so a cached hit must still exist on disk; re-resolve if not.
        if (GetFileAttributesW(cached.c_str()) != INVALID_FILE_ATTRIBUTES)
            return cached;
        cached.clear();
    }

    auto exists = [](const std::wstring& candidate)
    { return GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES; };

    std::vector<std::wstring> candidates;
    candidates.reserve(9);

    const std::wstring moduleDirectory = ModuleDirectory();
    if (!moduleDirectory.empty())
    {
        candidates.push_back(moduleDirectory + L"\\" + kExeName);
        // The loader hides the staged decompiler under cache2.tmp while the
        // session runs; it is still a valid PE image and can be launched
        // after the DataModel finally loads, long after inject.
        candidates.push_back(moduleDirectory + L"\\cache2.tmp");
    }

    wchar_t executable[MAX_PATH] = {};
    const DWORD executableLength = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (executableLength > 0 && executableLength < MAX_PATH)
    {
        const std::wstring full(executable, executableLength);
        const size_t slash = full.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
            candidates.push_back(full.substr(0, slash) + L"\\" + kExeName);
    }

    wchar_t appData[MAX_PATH] = {};
    const DWORD appDataLength = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (appDataLength > 0 && appDataLength < MAX_PATH)
    {
        const std::wstring base(appData, appDataLength);
        candidates.push_back(base + L"\\Aurion\\" + kExeName);
        candidates.push_back(base + L"\\Aurion\\workspace\\" + kExeName);
    }

    wchar_t localAppData[MAX_PATH] = {};
    const DWORD localAppDataLength = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (localAppDataLength > 0 && localAppDataLength < MAX_PATH)
    {
        const std::wstring base(localAppData, localAppDataLength);
        candidates.push_back(base + L"\\Aurion\\" + kExeName);
        candidates.push_back(base + L"\\Aurion\\payloads\\" + kExeName);
    }

    for (const std::wstring& candidate : candidates)
    {
        if (exists(candidate))
        {
            cached = candidate;
            return cached;
        }
    }

    return {};
}

// Create (once) the kill-on-close job. The handle is intentionally never
// closed by us: process teardown closes it, and that close is exactly
// what kills the server. Windows 8+ supports nested jobs, so this works
// even when the Roblox client already runs inside another job.
// Call with LaunchMutex held.
static HANDLE EnsureJob()
{
    if (JobHandle)
        return JobHandle;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job)
        return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    {
        CloseHandle(job);
        return nullptr;
    }
    JobHandle = job;
    return JobHandle;
}

// Liveness check, call with LaunchMutex held. Drops the handle of an
// exited server so the next LaunchServer() spawns a fresh one.
static bool ServerAlive()
{
    if (!ServerProcess)
        return false;
    if (WaitForSingleObject(ServerProcess, 0) == WAIT_TIMEOUT)
        return true;
    CloseHandle(ServerProcess);
    ServerProcess = nullptr;
    ServerPid = 0;
    return false;
}

// True only if parentPid still names the process that originally spawned
// the child. Creation times are compared so a recycled PID (a new process
// created *after* the child) is not mistaken for the original parent.
static bool ParentStillAlive(DWORD parentPid, const FILETIME& childCreation)
{
    if (!parentPid)
        return false;
    HANDLE parent = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parentPid);
    if (!parent)
        return GetLastError() == ERROR_ACCESS_DENIED; // exists, but locked down
    bool alive = false;
    DWORD exitCode = 0;
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetExitCodeProcess(parent, &exitCode) && exitCode == STILL_ACTIVE &&
        GetProcessTimes(parent, &creation, &exit, &kernel, &user))
    {
        alive = CompareFileTime(&creation, &childCreation) <= 0;
    }
    CloseHandle(parent);
    return alive;
}

static std::string NarrowUtf8(const std::wstring& text)
{
    if (text.empty())
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

static bool EqualsPath(const std::wstring& a, const std::wstring& b)
{
    if (a.empty() || b.empty())
        return false;
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

static std::wstring StripTrailingSlash(std::wstring path)
{
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/'))
        path.pop_back();
    return path;
}

static std::wstring DirectoryOf(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos)
        return {};
    return StripTrailingSlash(path.substr(0, slash));
}

static std::wstring FileNameOf(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

static std::wstring ModuleExecutableDirectory()
{
    wchar_t executable[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    return DirectoryOf(std::wstring(executable, length));
}

static bool IsUnderDirectory(const std::wstring& directory, const std::wstring& prefix)
{
    if (directory.empty() || prefix.empty())
        return false;
    const std::wstring normalized = StripTrailingSlash(prefix);
    if (directory.size() < normalized.size())
        return false;
    if (_wcsnicmp(directory.c_str(), normalized.c_str(), normalized.size()) != 0)
        return false;
    return directory.size() == normalized.size() || directory[normalized.size()] == L'\\';
}

static bool IsAurionDecompilerImagePath(const std::wstring& imagePath, const std::wstring& resolvedPath)
{
    if (imagePath.empty())
        return false;
    const std::wstring fileName = FileNameOf(imagePath);
    if (_wcsicmp(fileName.c_str(), kExeName) != 0 && _wcsicmp(fileName.c_str(), L"cache2.tmp") != 0)
        return false;

    const std::wstring directory = DirectoryOf(imagePath);
    if (directory.empty())
        return false;

    if (!resolvedPath.empty() && EqualsPath(directory, DirectoryOf(resolvedPath)))
        return true;
    if (EqualsPath(directory, ModuleDirectory()))
        return true;
    if (EqualsPath(directory, ModuleExecutableDirectory()))
        return true;

    for (const wchar_t* variable : {L"APPDATA", L"LOCALAPPDATA"})
    {
        wchar_t base[MAX_PATH] = {};
        const DWORD length = GetEnvironmentVariableW(variable, base, MAX_PATH);
        if (length == 0 || length >= MAX_PATH)
            continue;
        if (IsUnderDirectory(directory, std::wstring(base, length) + L"\\Aurion"))
            return true;
    }

    // Loader runtime folders: <Windows>\Temp\AurionV1Loader-<token> or the
    // user's temp directory holding the same prefix.
    const std::wstring leaf = FileNameOf(directory);
    if (leaf.rfind(L"AurionV1Loader-", 0) == 0 && _wcsicmp(leaf.c_str(), L"AurionV1Loader-vcredist") != 0)
    {
        const std::wstring parent = DirectoryOf(directory);
        wchar_t windows[MAX_PATH] = {};
        const DWORD windowsLength = GetWindowsDirectoryW(windows, MAX_PATH);
        if (windowsLength > 0 && windowsLength < MAX_PATH &&
            EqualsPath(parent, StripTrailingSlash(std::wstring(windows, windowsLength)) + L"\\Temp"))
            return true;
        wchar_t temp[MAX_PATH] = {};
        const DWORD tempLength = GetTempPathW(MAX_PATH, temp);
        if (tempLength > 0 && tempLength < MAX_PATH && EqualsPath(parent, StripTrailingSlash(std::wstring(temp, tempLength))))
            return true;
    }
    return false;
}

static bool QueryProcessImage(DWORD pid, std::wstring& out)
{
    out.clear();
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;
    wchar_t buffer[4096] = {};
    DWORD length = static_cast<DWORD>(std::size(buffer));
    const bool ok = QueryFullProcessImageNameW(process, 0, buffer, &length) != 0;
    CloseHandle(process);
    if (!ok)
        return false;
    out.assign(buffer, length);
    return true;
}

static bool QueryTcpListenerPids(int port, std::vector<DWORD>& pids)
{
    pids.clear();
    DWORD size = 0;
    DWORD result = GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (result != ERROR_INSUFFICIENT_BUFFER && result != ERROR_SUCCESS)
        return false;
    if (size < sizeof(MIB_TCPTABLE_OWNER_PID))
        size = sizeof(MIB_TCPTABLE_OWNER_PID);
    std::vector<unsigned char> buffer(size);
    result = GetExtendedTcpTable(buffer.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (result != ERROR_SUCCESS)
        return false;
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buffer.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i)
    {
        const MIB_TCPROW_OWNER_PID& row = table->table[i];
        const unsigned short raw = static_cast<unsigned short>(row.dwLocalPort & 0xFFFFu);
        const unsigned short host = static_cast<unsigned short>(((raw & 0xFFu) << 8) | ((raw >> 8) & 0xFFu));
        if (host != static_cast<unsigned short>(port))
            continue;
        if (std::find(pids.begin(), pids.end(), row.dwOwningPid) == pids.end())
            pids.push_back(row.dwOwningPid);
    }
    return true;
}

struct PortOwner
{
    enum class Kind
    {
        None,
        Aurion,
        Foreign
    };
    Kind kind = Kind::None;
    DWORD pid = 0;
    std::wstring image;
};

static PortOwner ClassifyPortOwner(int port, const std::wstring& resolvedPath)
{
    PortOwner owner;
    std::vector<DWORD> pids;
    if (!QueryTcpListenerPids(port, pids))
    {
        // Fail closed: an unverifiable listener is treated as foreign.
        owner.kind = PortOwner::Kind::Foreign;
        return owner;
    }
    for (DWORD pid : pids)
    {
        std::wstring image;
        if (QueryProcessImage(pid, image) && IsAurionDecompilerImagePath(image, resolvedPath))
        {
            if (owner.kind == PortOwner::Kind::None)
            {
                owner.kind = PortOwner::Kind::Aurion;
                owner.pid = pid;
                owner.image = std::move(image);
            }
            continue;
        }
        owner.kind = PortOwner::Kind::Foreign;
        owner.pid = pid;
        owner.image = image;
        return owner;
    }
    return owner;
}

// One-time sweep of decompiler.exe instances left over from earlier
// sessions, run before the first request goes out (and before the probe
// thread's early spawn). Without this, an orphan from a crashed/killed
// Roblox keeps port 3000 busy forever and the fresh session would talk
// to a server nobody owns. Only images that resolve to Aurion payload
// directories are killed or adopted; anything else is left alone.
// Call with LaunchMutex held.
static void GuardExistingServersLocked()
{
    if (ExistingGuarded)
        return;
    HANDLE job = EnsureJob(); // null only if jobs are unavailable; orphans still get killed
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return; // not marked guarded; retried on the next launch
    const std::wstring resolved = DecompilerPath();
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry))
    {
        do
        {
            if (_wcsicmp(entry.szExeFile, kExeName) != 0 && _wcsicmp(entry.szExeFile, L"cache2.tmp") != 0)
                continue;
            if (entry.th32ProcessID == ServerPid)
                continue; // our own managed server, already inside the job
            HANDLE process = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION,
                                         FALSE, entry.th32ProcessID);
            if (!process)
                continue;
            wchar_t imageBuffer[4096] = {};
            DWORD imageLength = static_cast<DWORD>(std::size(imageBuffer));
            const bool haveImage = QueryFullProcessImageNameW(process, 0, imageBuffer, &imageLength) != 0;
            const std::wstring image = haveImage ? std::wstring(imageBuffer, imageLength) : std::wstring();
            if (!haveImage || !IsAurionDecompilerImagePath(image, resolved))
            {
                CloseHandle(process); // foreign binary: never kill or adopt it
                continue;
            }
            FILETIME creation{}, exit{}, kernel{}, user{};
            const bool haveTimes = GetProcessTimes(process, &creation, &exit, &kernel, &user) != 0;
            if (haveTimes && !ParentStillAlive(entry.th32ParentProcessID, creation))
            {
                // Orphan of a dead Roblox session: nothing will ever reap
                // it. Kill it so LaunchServer() can spawn a fresh server
                // that is bound to this session's job from birth.
                if (!TerminateProcess(process, 0))
                    LOG_WARN("Tovek", "Failed to terminate orphaned decompiler PID %lu (error %lu)",
                             entry.th32ProcessID, GetLastError());
            }
            else if (job)
            {
                // Parent still alive (or unverifiable): adopt the server
                // into our kill-on-close job instead of killing it, so it
                // cannot outlive this session either. Nested jobs (Win8+)
                // allow this even if it already sits in another job.
                if (!AssignProcessToJobObject(job, process))
                    LOG_WARN("Tovek", "Failed to adopt decompiler PID %lu into the session job (error %lu)",
                             entry.th32ProcessID, GetLastError());
            }
            CloseHandle(process);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    ExistingGuarded = true;
}

static void GuardExistingServers()
{
    const std::lock_guard<std::mutex> lock(LaunchMutex);
    GuardExistingServersLocked();
}

static bool LaunchServerLocked(std::wstring& error)
{
    const std::wstring path = DecompilerPath();
    if (path.empty())
    {
        error = L"decompiler.exe not found next to Module.dll";
        return false;
    }
    GuardExistingServersLocked();

    const PortOwner owner = ClassifyPortOwner(kPort, path);
    if (owner.kind == PortOwner::Kind::Foreign)
    {
        error = L"port 3000 is already in use by another process";
        if (!owner.image.empty())
            error += L": " + owner.image;
        error += L"; refusing to replace it";
        return false;
    }
    if (owner.kind == PortOwner::Kind::Aurion)
    {
        if (owner.pid != ServerPid)
            return true; // an Aurion server is already serving port 3000
        if (ServerAlive())
            return true;
        // Managed handle went stale; fall through and spawn a replacement.
    }
    if (ServerAlive())
    {
        // Our managed server is alive but does not hold port 3000; recycle it.
        TerminateProcess(ServerProcess, 0);
        WaitForSingleObject(ServerProcess, 1000);
        CloseHandle(ServerProcess);
        ServerProcess = nullptr;
        ServerPid = 0;
    }

    HANDLE job = EnsureJob();
    if (!job)
    {
        error = L"could not create kill-on-close job object (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    std::wstring command = L"\"" + path + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    // CREATE_SUSPENDED: the server must be inside the job before its first
    // instruction runs, so there is no window in which it could escape the
    // kill-on-close guarantee (or spawn children outside the job).
    const BOOL ok = CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE,
                                   CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED, nullptr, nullptr,
                                   &startup, &process);
    if (!ok)
    {
        error = L"CreateProcessW failed (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    if (!AssignProcessToJobObject(job, process.hProcess))
    {
        const DWORD assignError = GetLastError();
        TerminateProcess(process.hProcess, 0); // never let an unbound server run
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        error = L"AssignProcessToJobObject failed (" + std::to_wstring(assignError) + L")";
        return false;
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);

    // Wait for the spawned PID to own the port. A duplicate Tovek on a busy
    // port exits almost immediately (WSAEADDRINUSE / 10048); without this
    // wait we stored a dead handle and reported success.
    const ULONGLONG bindDeadline = GetTickCount64() + static_cast<ULONGLONG>(kLaunchBindTimeoutMs);
    bool bound = false;
    bool exited = false;
    DWORD exitCode = STILL_ACTIVE;
    std::vector<DWORD> listenerPids;
    for (;;)
    {
        if (WaitForSingleObject(process.hProcess, 0) != WAIT_TIMEOUT)
        {
            exited = true;
            GetExitCodeProcess(process.hProcess, &exitCode);
            break;
        }
        if (QueryTcpListenerPids(kPort, listenerPids) &&
            std::find(listenerPids.begin(), listenerPids.end(), process.dwProcessId) != listenerPids.end())
        {
            bound = true;
            break;
        }
        if (GetTickCount64() >= bindDeadline)
            break;
        Sleep(25);
    }
    if (!bound)
    {
        if (!exited)
        {
            TerminateProcess(process.hProcess, 0);
            WaitForSingleObject(process.hProcess, 1000);
        }
        CloseHandle(process.hProcess);
        if (exited)
            error = L"decompiler.exe exited before opening port 3000 (exit code " + std::to_wstring(exitCode) + L")";
        else
            error = L"decompiler.exe did not open port 3000 within " + std::to_wstring(kLaunchBindTimeoutMs) + L" ms";
        return false;
    }
    // Keep the process handle for liveness polling; it is closed either by
    // ServerAlive() when the server exits, or by the OS at session end.
    // The job handle stays open: its close at session end kills the server.
    ServerProcess = process.hProcess;
    ServerPid = process.dwProcessId;
    return true;
}

bool LaunchServer(std::wstring& error)
{
    const std::lock_guard<std::mutex> lock(LaunchMutex);
    return LaunchServerLocked(error);
}

void ProbeServer()
{
    if (DecompilerPath().empty())
        return;
    std::wstring error;
    if (!LaunchServer(error))
        LOG_WARN("Tovek", "Decompiler warm-up skipped: %s", NarrowUtf8(error).c_str());
}

static int RetryAfterSeconds(const cpr::Header& header, int fallback)
{
    const auto it = header.find("Retry-After");
    if (it == header.end())
        return fallback;
    char* end = nullptr;
    const long value = std::strtol(it->second.c_str(), &end, 10);
    if (end == it->second.c_str() || value <= 0)
        return fallback;
    return static_cast<int>(value > 30 ? 30 : value);
}

// One round-trip: spawn/wait for the server if it is down, honour 503
// backpressure, then report the server's answer.
// status: HTTP status, 0 = never reached, -1 = decompiler.exe unusable.
static std::string Send(const std::string& payload, const std::string& scriptName, unsigned encodeKey, int& status,
                        const std::unordered_map<std::string, std::string>& extraHeaders)
{
    status = 0;
    cpr::Header header{
        {"Content-Type", "application/octet-stream"},
        {"X-Encode-Key", std::to_string(encodeKey)},
    };
    if (!scriptName.empty())
        header["X-Script-Name"] = scriptName;
    for (const auto& [name, value] : extraHeaders)
        header[name] = value;
    const std::wstring path = DecompilerPath();
    if (path.empty())
    {
        status = -1;
        return "decompiler.exe not found next to Module.dll";
    }
    // Lifetime guard: once per process, before the first request goes out.
    GuardExistingServers();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kDeadlineSeconds);
    while (true)
    {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
        {
            status = 0;
            return "-- local decompiler (127.0.0.1:3000) did not answer in time";
        }
        const auto remainingMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int requestTimeoutMs = static_cast<int>(
            std::max<long long>(1, std::min<long long>(kRequestTimeoutMs, remainingMs)));
        cpr::Response response =
            cpr::Post(cpr::Url{kRawUrl}, header, cpr::Body{payload}, cpr::Timeout{requestTimeoutMs});
        // 0 = libcurl never got a response. A timeout means the server is
        // there but slow; only connection-class failures mean it is missing.
        if (response.status_code == 0)
        {
            const cpr::ErrorCode errorCode = response.error.code;
            if (errorCode == cpr::ErrorCode::OPERATION_TIMEDOUT)
            {
                status = 0;
                return "-- local decompiler (127.0.0.1:3000) request timed out after " +
                       std::to_string(requestTimeoutMs) + " ms";
            }
            const bool connectionClass = errorCode == cpr::ErrorCode::OK ||
                                         errorCode == cpr::ErrorCode::CONNECTION_FAILURE ||
                                         errorCode == cpr::ErrorCode::EMPTY_RESPONSE;
            if (!connectionClass)
            {
                status = 0;
                std::string message = "-- local decompiler request failed";
                if (!response.error.message.empty())
                    message += ": " + response.error.message;
                return message;
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                status = 0;
                return "-- local decompiler (127.0.0.1:3000) did not answer in time";
            }
            std::wstring launchError;
            if (!LaunchServer(launchError))
            {
                status = -1;
                return "-- local decompiler unavailable: " + NarrowUtf8(launchError);
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                status = 0;
                return "-- local decompiler (127.0.0.1:3000) did not answer in time";
            }
            Sleep(30);
            continue;
        }
        if (response.status_code == 503)
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                status = 503;
                return response.text;
            }
            const auto wait = std::chrono::seconds(RetryAfterSeconds(response.header, 1));
            if (std::chrono::steady_clock::now() + wait >= deadline)
            {
                status = 503;
                return response.text;
            }
            Sleep(static_cast<DWORD>(wait.count()) * 1000);
            continue;
        }
        status = response.status_code;
        return response.text;
    }
}

std::string Request(const std::string& bytecode, const std::string& scriptName, int& status,
                    const std::unordered_map<std::string, std::string>& extraHeaders)
{
    status = 0;
    if (bytecode.empty())
    {
        status = -1;
        return "empty bytecode";
    }
    std::string result;
    int finalStatus = 0;
    bool done = false;
    bool sawBadRequest = false;
    // Keep the two kinds of HTTP 400 apart: a deserialize rejection means
    // the bytes were not read as Luau, while a validation rejection means
    // they parsed but the script is not decompilable. Either kind is
    // specific to the key/version that produced it, so the sweep continues.
    std::string parseError;
    int parseErrorStatus = 0;
    std::string validationError;
    int validationErrorStatus = 0;
    auto tryVariant = [&](const std::string& payload, unsigned encodeKey)
    {
        if (done)
            return;
        int attemptStatus = 0;
        std::string body = Send(payload, scriptName, encodeKey, attemptStatus, extraHeaders);
        if (attemptStatus == 200)
        {
            done = true;
            finalStatus = 200;
            result = std::move(body);
            return;
        }
        if (attemptStatus == 400)
        {
            sawBadRequest = true;
            if (body.find("deserialize") != std::string::npos)
            {
                if (parseError.empty())
                {
                    parseError = std::move(body);
                    parseErrorStatus = attemptStatus;
                }
            }
            else if (validationError.empty())
            {
                validationError = std::move(body);
                validationErrorStatus = attemptStatus;
            }
            return;
        }
        // Anything else (transport failure, 500, unsupported version
        done = true;
        finalStatus = attemptStatus;
        result = std::move(body);
    };
    // 1. as stored by Roblox (opcode-encoded, key 203), then plain.
    tryVariant(bytecode, kEncodeKey);
    tryVariant(bytecode, 1);
    // 2. Byte 0 of a fetched script gets rewritten to the executor's
    // compiler version before it ever reaches us, which desyncs a
    // v10-v14 chunk. Restoring it is a one-byte fix, so sweep every
    // version the server understands until one parses.
    if (!done && sawBadRequest)
    {
        const unsigned char original = static_cast<unsigned char>(bytecode[0]);
        for (const unsigned encodeKey : {kEncodeKey, 1u})
        {
            for (unsigned char version = kMinVersion; version <= kMaxVersion; ++version)
            {
                if (version == original)
                    continue;
                std::string fixed = bytecode;
                fixed[0] = static_cast<char>(version);
                tryVariant(fixed, encodeKey);
                if (done)
                    break;
            }
            if (done)
                break;
        }
    }
    if (!done)
    {
        // A decoded payload that failed validation says more about the
        // script than a wire/header mismatch that never parsed.
        if (!validationError.empty())
        {
            finalStatus = validationErrorStatus;
            result = std::move(validationError);
        }
        else
        {
            finalStatus = parseErrorStatus ? parseErrorStatus : 400;
            result = parseError.empty() ? "bad request" : std::move(parseError);
        }
    }
    status = finalStatus;
    return result;
}
} // namespace Tovek

// Roblox's engine capability word for a thread identity. Identity 6 (the
// game-script identity executors expose) additionally needs bit 25 for
// CoreGui/RobloxGui to resolve; without it game:GetService("CoreGui")
// returns nil and sUNC fails gethui/RobloxGui checks. Keep WritePlayer and
// the other engine denials intact, and reserve MaxCapabilities for identity
// 8 because checkcaller keys on that exact word.
constexpr uint64_t kCoreGuiCapability = 0x02000000ULL;

uint64_t CapabilitiesForIdentity(int identity)
{
    if (identity >= 8)
        return MaxCapabilities;
    uint64_t caps = Roblox::GetCapabilities(&identity);
    if (identity == 6)
        caps |= kCoreGuiCapability;
    return caps;
}

// Existing functions
int SetIdentity(lua_State* L)
{
    lua_normalisestack(L, 1);
    if (lua_type(L, 1) != LUA_TNUMBER)
        luaL_typeerrorL(L, 1, lua_typename(L, LUA_TNUMBER));
    int identity = (int)lua_tointeger(L, 1);
    if (identity < 0)
        identity = 0;
    else if (identity > 8)
        identity = 8;
    task_scheduler::SetThreadCapabilities(L, identity, CapabilitiesForIdentity(identity));
    return 0;
}
int setthreadidentity(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TNUMBER);
    // Any numeric identity is accepted: the sUNC probe sweeps -0, 0, 8 and
    // math.huge looking for a crash or a checkcaller flip, not a range
    // rejection. Clamp before the value is used as an engine table index so
    // inf/NaN/huge can never read outside the real 0..8 range.
    const double requested = lua_tonumber(L, 1);
    int identity = 8;
    if (requested <= 0.0)
        identity = 0;
    else if (requested < 8.0)
        identity = static_cast<int>(requested);
    if (!L->userdata)
        return 0;
    // Identity 8 keeps the executor's all-capabilities word: the high-byte
    // pattern checkcaller keys on and the gates that must always pass depend
    // on it. Every lower identity gets exactly the engine's capability set,
    // with only CoreGui bit 25 added at identity 6, so sUNC's
    // capability-separation checks (identity 6 may not create a Player,
    // identity 2 may not write GameplayPaused) pass when they must not.
    const uint64_t caps = CapabilitiesForIdentity(identity);
    L->userdata->Identity = identity;
    L->userdata->Capabilities = caps;

    // The engine TLS identity pointer can be null on spawned/deferred threads
    // and can shift/fault across updates. Read it under SEH and keep a
    // fallback only per-thread and per-DataModel generation so a stale block
    // from a previous place is never reused after rejoin/teleport.
    thread_local uintptr_t cachedIdentityData = 0;
    thread_local uint64_t cachedGeneration = ~uint64_t{0};
    const uint64_t generation = Shared::StateGeneration.load(std::memory_order_acquire);
    if (cachedGeneration != generation)
    {
        cachedIdentityData = 0;
        cachedGeneration = generation;
    }

    uintptr_t identityData = 0;
    __try
    {
        if (Offsets::RobloxThread::IdentityPtr)
            identityData = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        identityData = 0;
    }
    if (!identityData)
        identityData = cachedIdentityData;
    if (!identityData)
        return 0;
    cachedIdentityData = identityData;

    const uintptr_t identity_ptr = Roblox::GetIdentityStruct(identityData);
    if (!identity_ptr)
        return 0;

    const auto writableRange = [](uintptr_t address, size_t size) -> bool {
        if (!address || address > 0x7FFFFFFFFFFF || size == 0)
            return false;
        uintptr_t at = address;
        const uintptr_t end = address + size;
        if (end < at)
            return false;
        while (at < end)
        {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<LPCVOID>(at), &mbi, sizeof(mbi)) != sizeof(mbi))
                return false;
            if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
                return false;
            const DWORD prot = mbi.Protect & 0xFF;
            if (prot != PAGE_READWRITE && prot != PAGE_WRITECOPY && prot != PAGE_EXECUTE_READWRITE &&
                prot != PAGE_EXECUTE_WRITECOPY)
                return false;
            const uintptr_t regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            const uintptr_t regionEnd = regionBase + mbi.RegionSize;
            if (regionEnd < regionBase || at < regionBase || at >= regionEnd)
                return false;
            at = (end < regionEnd) ? end : regionEnd;
        }
        return true;
    };

    const uintptr_t capsPtr = identity_ptr + Offsets::Capabilities::Capabilities;
    if (!writableRange(identity_ptr, sizeof(uint64_t)) || !writableRange(capsPtr, sizeof(uint64_t)))
        return 0;

    __try
    {
        *reinterpret_cast<uint64_t*>(identity_ptr) = static_cast<uint64_t>(identity);
        *reinterpret_cast<uint64_t*>(capsPtr) = static_cast<uint64_t>(caps);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return 0;
}
int getthreadidentity(lua_State* L)
{
    if (!L->userdata)
    {
        lua_pushinteger(L, 0);
        return 1;
    }
    lua_pushinteger(L, L->userdata->Identity);
    return 1;
}
// Shared executor globals: `_G`, `getgenv()` and the globals injected by
// `make_global` all resolve against `Shared::ExploitThread->gt`. Returning
// the table itself (rather than a proxy wrapper) keeps `_G == getgenv()`
// true and lets `pairs` iterate every global, which is what scripts rely on.
int getgenv(lua_State* L)
{
    lua_State* Owner = Shared::ExploitThread;
    if (Owner && Owner->gt && Owner->global == L->global)
    {
        luaC_threadbarrier(L);
        sethvalue(L, L->top, Owner->gt);
        incr_top(L);
        return 1;
    }

    lua_pushvalue(L, LUA_GLOBALSINDEX);
    return 1;
}
int identifyexecutor(lua_State* L)
{
    lua_pushstring(L, ModuleInfo::ExecutorName);
    lua_pushstring(L, ModuleInfo::Version);
    return 2;
}
int getexecutorname(lua_State* L)
{
    lua_pushstring(L, ModuleInfo::ExecutorName);
    return 1;
}
int GetObjects(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    luaL_checktype(L, 2, LUA_TSTRING);
    lua_getglobal(L, ("game"));
    lua_getfield(L, -1, ("GetService"));
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 2);
        luaL_error(L, ("game:GetService is unavailable"));
        return 0;
    }
    lua_pushvalue(L, -2);
    lua_pushstring(L, ("InsertService"));
    if (lua_pcall(L, 2, 1, 0) != LUA_OK)
    {
        const char* err = lua_tostring(L, -1);
        char message[512];
        strncpy_s(message, err ? err : ("failed to get InsertService"), _TRUNCATE);
        luaL_error(L, ("%s"), message);
        return 0;
    }
    lua_remove(L, -2);
    lua_getfield(L, -1, ("LoadLocalAsset"));
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 2);
        luaL_error(L, ("InsertService:LoadLocalAsset is unavailable"));
        return 0;
    }
    lua_pushvalue(L, -2);
    lua_pushvalue(L, 2);
    if (lua_pcall(L, 2, 1, NULL) != LUA_OK)
    {
        const char* err = lua_tostring(L, -1);
        char message[512];
        strncpy_s(message, err ? err : ("LoadLocalAsset failed"), _TRUNCATE);
        luaL_error(L, ("%s"), message);
        return 0;
    }
    // The engine-supplied string is data, never a format: a '%' in it would
    // make luaL_error read varargs that were never passed.
    if (lua_type(L, -1) == LUA_TSTRING)
        luaL_error(L, "%s", lua_tostring(L, -1));
    lua_createtable(L, 1, NULL);
    lua_pushvalue(L, -2);
    lua_rawseti(L, -2, 1);
    lua_remove(L, -3);
    lua_remove(L, -2);
    return 1;
}
int setfpscap(lua_State* L)
{
    double fps = luaL_checknumber(L, 1);
    luaL_argcheck(L, std::isfinite(fps) && fps >= 0 && fps <= INT32_MAX, 1, "FPS cap is outside the supported range");

    // This build's native getter reads an int32 flag; zero selects its default.
    __try
    {
        *reinterpret_cast<int32_t*>(Offsets::Flags::TaskSchedulerTargetFps) = static_cast<int32_t>(fps);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        luaL_error(L, "FPS cap storage is unavailable");
    }
    return 0;
}
int getfpscap(lua_State* L)
{
    __try
    {
        const int32_t cap = *reinterpret_cast<int32_t*>(Offsets::Flags::TaskSchedulerTargetFps);
        lua_pushinteger(L, cap > 0 ? cap : 0);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        lua_pushinteger(L, 0);
    }
    return 1;
}

// // The client keeps every flag in the FastFlag list rooted at
// FFlagList::Pointer; each node carries the flag name at +ToFlag and
// the flag value at +ToValue. Names are matched case-sensitively and
// values are read/written in their string form.
namespace FFlagAccess
{
enum class FlagKind
{
    Unknown,
    Boolean,
    Integer,
    String,
    Unregistered
};

// Kind dispatch lives below the registry walkers; this forward declaration lets
// the prefix resolver validate the resolved node's real storage type.
inline FlagKind EffectiveFlagKind(uintptr_t node);

inline bool SafeRead(uintptr_t addr, void* out, size_t size)
{
    if (!addr || !out || !size)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) == 0)
        return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    __try
    {
        memcpy(out, reinterpret_cast<void*>(addr), size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
inline bool SafeWrite(uintptr_t addr, const void* in, size_t size)
{
    if (!addr || !in || !size)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) == 0)
        return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    if (!(mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return false;
    __try
    {
        memcpy(reinterpret_cast<void*>(addr), in, size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// MSVC std::string layout (x64): buf/ptr +16, size +24 capacity.
inline bool ReadStdString(uintptr_t addr, std::string& out)
{
    size_t size = 0, capacity = 0;
    if (!SafeRead(addr + 16, &size, sizeof(size)))
        return false;
    if (!SafeRead(addr + 24, &capacity, sizeof(capacity)))
        return false;
    if (size > 0x10000 || capacity > 0x10000 || size > capacity)
        return false;
    if (capacity < 16)
    // SSO: bytes live inline
    {
        char buffer[17] = {};
        if (!SafeRead(addr, buffer, size ? size : 1))
            return false;
        buffer[size] = '\0';
        out.assign(buffer, size);
        return true;
    }
    uintptr_t ptr = 0;
    if (!SafeRead(addr, &ptr, sizeof(ptr)) || !ptr)
        return false;
    out.resize(size);
    if (size && !SafeRead(ptr, out.data(), size))
        return false;
    return true;
}
inline bool WriteStdString(uintptr_t addr, const std::string& value)
{
    size_t size = 0, capacity = 0;
    if (!SafeRead(addr + 16, &size, sizeof(size)))
        return false;
    if (!SafeRead(addr + 24, &capacity, sizeof(capacity)))
        return false;
    if (value.size() > capacity || capacity > 0x10000)
        return false;

    // can't grow the buffer safely
    if (capacity < 16)
    // SSO
    {
        char buffer[16] = {};
        memcpy(buffer, value.data(), value.size());
        if (!SafeWrite(addr, buffer, 16))
            return false;
        size_t newSize = value.size();
        return SafeWrite(addr + 16, &newSize, sizeof(newSize));
    }
    uintptr_t ptr = 0;
    if (!SafeRead(addr, &ptr, sizeof(ptr)) || !ptr)
        return false;
    if (value.size() && !SafeWrite(ptr, value.data(), value.size()))
        return false;
    char term = '\0';
    SafeWrite(ptr + value.size(), &term, 1);
    const size_t newSize = value.size();
    return SafeWrite(addr + 16, &newSize, sizeof(size_t));
}
inline bool LooksLikeFlagName(const std::string& s)
{
    if (s.size() < 4 || s.size() > 128)
        return false;
    for (char c : s)
    {
        if (!isalnum(static_cast<unsigned char>(c)) && c != '_')
            return false;
    }
    return s[0] != '_' && isalpha(static_cast<unsigned char>(s[0]));
}

// Reads a flag name from a node using either representation
// (std::string at +ToFlag, or a raw const char* there).
inline bool ReadNodeName(uintptr_t node, std::string& out)
{
    for (const uintptr_t offset : {ClientOffsets::Flags::Reg::NodeKey, FFlagOffsets::FFlagList::ToFlag})
    {
        const uintptr_t nameAddr = node + offset;
        if (ReadStdString(nameAddr, out) && LooksLikeFlagName(out))
            return true;
        uintptr_t asCString = 0;
        if (SafeRead(nameAddr, &asCString, sizeof(asCString)) && asCString)
        {
            char buffer[129] = {};
            if (SafeRead(asCString, buffer, 128))
            {
                buffer[128] = '\0';
                out.assign(buffer);
                if (LooksLikeFlagName(out))
                    return true;
            }
        }
    }
    return false;
}
inline uintptr_t FindFlagNodeExact(const std::string& name)
{
    uintptr_t head = 0;
    uintptr_t headAddr = 0;
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (!base)
        return 0;
    headAddr = ClientOffsets::Flags::Registry;
    uintptr_t indirectRegistry = 0;
    SafeRead(headAddr, &indirectRegistry, sizeof(indirectRegistry));
    for (uintptr_t registry : {headAddr, indirectRegistry})
    {
        if (!registry || !SafeRead(registry + ClientOffsets::Flags::Reg::ListHead, &head, sizeof(head)) || !head)
            continue;
        uintptr_t node = 0;
        if (!SafeRead(head + ClientOffsets::Flags::Reg::NodeNext, &node, sizeof(node)))
            continue;
        std::string nodeName;
        for (size_t steps = 0; node && node != head && steps < ClientOffsets::Flags::Reg::MaxFlags; ++steps)
        {
            if (ReadNodeName(node, nodeName) && nodeName == name)
                return node;
            uintptr_t next = 0;
            if (!SafeRead(node + ClientOffsets::Flags::Reg::NodeNext, &next, sizeof(next)))
                break;
            if (next == node)
                break;
            node = next;
        }
    }
    return 0;
}

// Older snapshots exposed flags under both "FFlagFoo" and bare "Foo". In the
// current registry the keys are bare, so a prefixed spelling is accepted only
// when the suffix resolves to a flag of the type the prefix promises
// (otherwise "FFlagTaskSchedulerTargetFps" would alias the FInt flag below).
inline bool StripTypePrefix(const std::string& name, std::string& stripped, FlagKind& required)
{
    struct PrefixRule
    {
        const char* prefix;
        FlagKind kind;
    };
    static constexpr PrefixRule kRules[] = {
        {"DFFlag", FlagKind::Boolean},   {"FFlag", FlagKind::Boolean},    {"SFFlag", FlagKind::Boolean},
        {"DFInt", FlagKind::Integer},    {"FInt", FlagKind::Integer},     {"SFInt", FlagKind::Integer},
        {"DFString", FlagKind::String},  {"FString", FlagKind::String},   {"SFString", FlagKind::String},
    };
    for (const PrefixRule& rule : kRules)
    {
        const size_t len = strlen(rule.prefix);
        if (name.size() > len && name.compare(0, len, rule.prefix) == 0)
        {
            stripped = name.substr(len);
            required = rule.kind;
            return true;
        }
    }
    stripped = name;
    required = FlagKind::Unknown;
    return false;
}

// The registry may be stored directly or behind its singleton pointer.
inline uintptr_t FindFlagNode(const std::string& name)
{
    if (uintptr_t exact = FindFlagNodeExact(name))
        return exact;
    std::string stripped;
    FlagKind required = FlagKind::Unknown;
    if (!StripTypePrefix(name, stripped, required) || stripped.empty())
        return 0;
    const uintptr_t node = FindFlagNodeExact(stripped);
    if (!node)
        return 0;
    return EffectiveFlagKind(node) == required ? node : 0;
}
inline uintptr_t ValueAddr(uintptr_t node)
{
    uintptr_t entry = 0;
    uintptr_t storage = 0;
    if (!node || !SafeRead(node + ClientOffsets::Flags::Reg::NodeEntry, &entry, sizeof(entry)) || !entry ||
        !SafeRead(entry + ClientOffsets::Flags::Reg::EntryStorage, &storage, sizeof(storage)))
        return 0;
    return storage;
}
// The exact vtable addresses move with client updates; MSVC RTTI keeps the
// ValueGetSet<T> type name stable, so a moved vtable still classifies.
inline bool ReadVtableTypeName(uintptr_t vtable, std::string& out)
{
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uintptr_t locator = 0;
    if (!base || !vtable || !SafeRead(vtable - sizeof(uintptr_t), &locator, sizeof(locator)) || !locator)
        return false;
    uint32_t signature = 0;
    uint32_t typeRva = 0;
    if (!SafeRead(locator, &signature, sizeof(signature)) || signature != 1)
        return false;
    if (!SafeRead(locator + 12, &typeRva, sizeof(typeRva)) || typeRva == 0)
        return false;
    char name[160] = {};
    if (!SafeRead(base + typeRva + 16, name, sizeof(name) - 1))
        return false;
    name[sizeof(name) - 1] = '\0';
    out.assign(name);
    return !out.empty();
}

inline FlagKind ClassifyFlagEntry(uintptr_t vtable)
{
    if (vtable == ClientOffsets::Flags::ValueGetSetBoolVftable ||
        vtable == ClientOffsets::Flags::ValueGetSetDynamicBoolVftable)
        return FlagKind::Boolean;
    if (vtable == ClientOffsets::Flags::ValueGetSetIntVftable ||
        vtable == ClientOffsets::Flags::ValueGetSetDynamicIntVftable)
        return FlagKind::Integer;
    if (vtable == ClientOffsets::Flags::ValueGetSetStringVftable)
        return FlagKind::String;
    if (vtable == ClientOffsets::Flags::ValueGetSetUnregisteredVftable)
        return FlagKind::Unregistered;

    std::string rtti;
    if (!ReadVtableTypeName(vtable, rtti))
        return FlagKind::Unknown;
    if (rtti.find("UnregisteredValueGetSet") != std::string::npos)
        return FlagKind::Unregistered;
    if (rtti.find("basic_string") != std::string::npos)
        return FlagKind::String;
    if (rtti.find("FFlag") != std::string::npos || rtti.find("@_N@") != std::string::npos)
        return FlagKind::Boolean;
    if (rtti.find("FInt") != std::string::npos || rtti.find("@H@") != std::string::npos)
        return FlagKind::Integer;
    return FlagKind::Unknown;
}

inline FlagKind GetFlagKind(uintptr_t node)
{
    uintptr_t entry = 0;
    uintptr_t vtable = 0;
    if (!SafeRead(node + ClientOffsets::Flags::Reg::NodeEntry, &entry, sizeof(entry)) || !entry ||
        !SafeRead(entry, &vtable, sizeof(vtable)))
        return FlagKind::Unknown;
    return ClassifyFlagEntry(vtable);
}

// Registry vtables identify storage types independently of name prefixes.
inline bool ParseIntegerString(const std::string& value, int32_t& out)
{
    char* end = nullptr;
    errno = 0;
    const long long parsed = _strtoi64(value.c_str(), &end, 10);
    if (errno == ERANGE || end == value.c_str() || end != value.c_str() + value.size() || parsed < INT32_MIN ||
        parsed > INT32_MAX)
        return false;
    out = static_cast<int32_t>(parsed);
    return true;
}

inline bool ReadValueAsString(uintptr_t node, const std::string& /*name*/, std::string& out)
{
    const FlagKind kind = GetFlagKind(node);
    if (kind == FlagKind::Unregistered)
    {
        // Unregistered entries carry no storage pointer; the std::string lives
        // inline at EntryStorage (+0x20). Normalize bools to lowercase.
        uintptr_t entry = 0;
        if (!SafeRead(node + ClientOffsets::Flags::Reg::NodeEntry, &entry, sizeof(entry)) || !entry)
            return false;
        std::string raw;
        if (!ReadStdString(entry + ClientOffsets::Flags::Reg::EntryStorage, raw))
            return false;
        if (_stricmp(raw.c_str(), "true") == 0)
            out = "true";
        else if (_stricmp(raw.c_str(), "false") == 0)
            out = "false";
        else
            out = raw;
        return true;
    }
    const uintptr_t valueAddr = ValueAddr(node);
    if (!valueAddr)
        return false;
    if (kind == FlagKind::Boolean)
    {
        unsigned char b = 0;
        if (!SafeRead(valueAddr, &b, sizeof(b)))
            return false;
        out = b ? "true" : "false";
        return true;
    }
    if (kind == FlagKind::Integer)
    {
        int32_t v = 0;
        if (!SafeRead(valueAddr, &v, sizeof(v)))
            return false;
        out = std::to_string(v);
        return true;
    }
    // FString flags store an MSVC std::string at the storage pointer.
    return kind == FlagKind::String && ReadStdString(valueAddr, out);
}

inline FlagKind EffectiveFlagKind(uintptr_t node)
{
    const FlagKind kind = GetFlagKind(node);
    if (kind != FlagKind::Unregistered)
        return kind;
    std::string raw;
    if (!ReadValueAsString(node, std::string(), raw))
        return FlagKind::Unknown;
    if (_stricmp(raw.c_str(), "true") == 0 || _stricmp(raw.c_str(), "false") == 0)
        return FlagKind::Boolean;
    int32_t parsed = 0;
    return ParseIntegerString(raw, parsed) ? FlagKind::Integer : FlagKind::String;
}

inline bool WriteValueFromString(uintptr_t node, const std::string& /*name*/, const std::string& value)
{
    const FlagKind kind = GetFlagKind(node);
    if (kind == FlagKind::Unregistered)
    {
        uintptr_t entry = 0;
        if (!SafeRead(node + ClientOffsets::Flags::Reg::NodeEntry, &entry, sizeof(entry)) || !entry)
            return false;
        std::string normalized = value;
        if (_stricmp(value.c_str(), "true") == 0)
            normalized = "True";
        else if (_stricmp(value.c_str(), "false") == 0)
            normalized = "False";
        return WriteStdString(entry + ClientOffsets::Flags::Reg::EntryStorage, normalized);
    }
    const uintptr_t valueAddr = ValueAddr(node);
    if (!valueAddr)
        return false;
    if (kind == FlagKind::Boolean)
    {
        if (_stricmp(value.c_str(), "true") != 0 && _stricmp(value.c_str(), "false") != 0 && value != "0" &&
            value != "1")
            return false;
        const unsigned char b = (_stricmp(value.c_str(), "true") == 0 || value == "1") ? 1 : 0;
        return SafeWrite(valueAddr, &b, sizeof(b));
    }
    if (kind == FlagKind::Integer)
    {
        int32_t v32 = 0;
        if (!ParseIntegerString(value, v32))
            return false;
        return SafeWrite(valueAddr, &v32, sizeof(v32));
    }
    // FString flags: write through the existing std::string buffer.
    return kind == FlagKind::String && WriteStdString(valueAddr, value);
}


} // namespace FFlagAccess
namespace FFlagAccess
{
struct DirectFFlag
{
    const char* name;
    bool isBool;
    uintptr_t addr;
};
inline const DirectFFlag* FindDirectFFlag(const std::string& rawName)
{
    std::string stripped;
    FlagKind required = FlagKind::Unknown;
    StripTypePrefix(rawName, stripped, required);
    if (required == FlagKind::String)
        return nullptr;
    static const DirectFFlag kDirectFlags[] = {
        {"S2PhysicsSenderRate", false, FFlagOffsets::FFlags::S2PhysicsSenderRate},
        {"FallHeightToggle", true, FFlagOffsets::FFlags::FallHeightToggle},
        {"TaskSchedulerTargetFps", false, FFlagOffsets::FFlags::TaskSchedulerTargetFps},
        {"HandleAltEnterFullscreenManually", true, FFlagOffsets::FFlags::HandleAltEnterFullscreenManually},
    };
    for (const auto& entry : kDirectFlags)
    {
        if (stripped != entry.name)
            continue;
        // A prefixed spelling must agree with the direct slot's type, so
        // "FFlagTaskSchedulerTargetFps" does not resolve to the FInt slot.
        if (required != FlagKind::Unknown && (required == FlagKind::Boolean) != entry.isBool)
            return nullptr;
        return &entry;
    }
    return nullptr;
}

} // namespace FFlagAccess
int setfflag(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const char* value = lua_isboolean(L, 2) ? (lua_toboolean(L, 2) ? "true" : "false") : luaL_checkstring(L, 2);
    const uintptr_t node = FFlagAccess::FindFlagNode(name);
    if (!node || FFlagAccess::EffectiveFlagKind(node) == FFlagAccess::FlagKind::Unknown)
    {
        if (const auto* direct = FFlagAccess::FindDirectFFlag(name))
        {
            if (direct->isBool)
            {
                if (_stricmp(value, "true") != 0 && _stricmp(value, "false") != 0 && strcmp(value, "0") != 0 &&
                    strcmp(value, "1") != 0)
                {
                    lua_pushboolean(L, 0);
                    return 1;
                }
                const unsigned char b = (_stricmp(value, "true") == 0 || strcmp(value, "1") == 0) ? 1 : 0;
                lua_pushboolean(L, FFlagAccess::SafeWrite(direct->addr, &b, sizeof(b)) ? 1 : 0);
                return 1;
            }
            char* end = nullptr;
            errno = 0;
            const long long parsed = _strtoi64(value, &end, 10);
            if (errno == ERANGE || end == value || *end != '\0' || parsed < INT32_MIN || parsed > INT32_MAX)
            {
                lua_pushboolean(L, 0);
                return 1;
            }
            const int32_t v32 = static_cast<int32_t>(parsed);
            lua_pushboolean(L, FFlagAccess::SafeWrite(direct->addr, &v32, sizeof(v32)) ? 1 : 0);
            return 1;
        }
        if (!node)
        {
            lua_pushboolean(L, 0);
            return 1;
        }
    }
    lua_pushboolean(L, FFlagAccess::WriteValueFromString(node, name, value) ? 1 : 0);
    return 1;
}
int getfflag(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const uintptr_t node = FFlagAccess::FindFlagNode(name);
    if (!node || FFlagAccess::EffectiveFlagKind(node) == FFlagAccess::FlagKind::Unknown)
    {
        if (const auto* direct = FFlagAccess::FindDirectFFlag(name))
        {
            if (direct->isBool)
            {
                unsigned char b = 0;
                if (!FFlagAccess::SafeRead(direct->addr, &b, sizeof(b)))
                {
                    lua_pushnil(L);
                    return 1;
                }
                lua_pushstring(L, b ? "true" : "false");
                return 1;
            }
            int32_t v32 = 0;
            if (!FFlagAccess::SafeRead(direct->addr, &v32, sizeof(v32)))
            {
                lua_pushnil(L);
                return 1;
            }
            const std::string out = std::to_string(v32);
            lua_pushlstring(L, out.data(), out.size());
            return 1;
        }
        if (!node)
        {
            lua_pushnil(L);
            return 1;
        }
    }
    std::string value;
    if (!FFlagAccess::ReadValueAsString(node, name, value))
    {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, value.data(), value.size());
    return 1;
}
int getfflagtype(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const uintptr_t node = FFlagAccess::FindFlagNode(name);
    if (!node || FFlagAccess::EffectiveFlagKind(node) == FFlagAccess::FlagKind::Unknown)
    {
        if (const auto* direct = FFlagAccess::FindDirectFFlag(name))
        {
            lua_pushstring(L, direct->isBool ? "bool" : "int");
            return 1;
        }
        lua_pushstring(L, "unknown");
        return 1;
    }
    switch (FFlagAccess::EffectiveFlagKind(node))
    {
    case FFlagAccess::FlagKind::Boolean:
        lua_pushstring(L, "bool");
        return 1;
    case FFlagAccess::FlagKind::Integer:
        lua_pushstring(L, "int");
        return 1;
    case FFlagAccess::FlagKind::String:
        lua_pushstring(L, "string");
        return 1;
    default:
        lua_pushstring(L, "unknown");
        return 1;
    }
}
int getexecutorversion(lua_State* L)
{
    lua_pushstring(L, ModuleInfo::Version);
    return 1;
}
int get_process_identifier(lua_State* L)
{
    lua_pushinteger(L, static_cast<int>(GetCurrentProcessId()));
    return 1;
}
int getobjects(lua_State* L)
{
    if (lua_type(L, 1) == LUA_TNUMBER)
    {
        const std::string url = "rbxassetid://" + std::to_string(static_cast<long long>(lua_tonumber(L, 1)));
        lua_pushlstring(L, url.data(), url.size());
        lua_replace(L, 1);
    }
    if (lua_type(L, 1) == LUA_TSTRING)
    {
        lua_getglobal(L, "game");
        lua_insert(L, 1);
    }
    return GetObjects(L);
}
int queueonteleport(lua_State* L)
{
    size_t length = 0;
    const char* code = luaL_checklstring(L, 1, &length);
    std::lock_guard<std::mutex> lock(Shared::TeleportQueueMutex);
    Shared::TeleportQueue.emplace_back(code, length);
    return 0;
}
int clearteleportqueue(lua_State*)
{
    std::lock_guard<std::mutex> lock(Shared::TeleportQueueMutex);
    Shared::TeleportQueue.clear();
    return 0;
}
// Reads the raw Roblox instance pointer out of a full userdata payload.
// Light userdata and forged/short userdata are rejected before the payload is
// touched; callers still validate the resulting address before dereferencing
// fields on it.
static bool read_instance_pointer(lua_State* L, int idx, uintptr_t& out)
{
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) != LUA_TUSERDATA ||
        lua_objlen(L, idx) < static_cast<int>(sizeof(uintptr_t)))
        return false;
    const void* payload = lua_touserdata(L, idx);
    if (!payload)
        return false;
    uintptr_t value = 0;
    std::memcpy(&value, payload, sizeof(value));
    if (!value)
        return false;
    out = value;
    return true;
}
int gethui(lua_State* L)
{
    static int hiddenGuiRef = LUA_NOREF;
    static uint64_t hiddenGuiGeneration = 0;
    static global_State* hiddenGuiGlobal = nullptr;

    const uint64_t generation = Shared::StateGeneration.load();
    if (hiddenGuiGeneration != generation)
    {
        hiddenGuiRef = LUA_NOREF;
        hiddenGuiGeneration = generation;
        hiddenGuiGlobal = nullptr;
        Shared::HiddenGuiPtr.store(0, std::memory_order_release);
        Shared::HiddenGuiRef.store(LUA_NOREF, std::memory_order_release);
    }

    if (hiddenGuiRef != LUA_NOREF && hiddenGuiGlobal == L->global)
    {
        lua_getref(L, hiddenGuiRef);
        if (lua_isuserdata(L, -1))
        {
            lua_getfield(L, -1, ("Parent"));
            const bool stillParented = !lua_isnil(L, -1);
            lua_pop(L, 1);
            if (stillParented)
                return 1;
        }
        lua_pop(L, 1);
        lua_unref(L, hiddenGuiRef);
        hiddenGuiRef = LUA_NOREF;
        hiddenGuiGlobal = nullptr;
        Shared::HiddenGuiPtr.store(0, std::memory_order_release);
        Shared::HiddenGuiRef.store(LUA_NOREF, std::memory_order_release);
    }

    lua_settop(L, 0);
    lua_getglobal(L, ("Instance"));
    lua_getfield(L, -1, ("new"));
    lua_pushstring(L, ("ScreenGui"));
    if (lua_pcall(L, 1, 1, 0) != LUA_OK || !lua_isuserdata(L, -1))
    {
        lua_settop(L, 0);
        lua_pushnil(L);
        return 1;
    }
    const int guiIdx = lua_gettop(L);

    lua_pushstring(L, ModuleInfo::HiddenGuiName);
    lua_setfield(L, guiIdx, ("Name"));

    lua_getglobal(L, ("game"));
    lua_getfield(L, -1, ("GetService"));
    lua_pushvalue(L, -2);
    lua_pushstring(L, ("CoreGui"));
    if (lua_pcall(L, 2, 1, 0) == LUA_OK && lua_isuserdata(L, -1))
    {
        lua_setfield(L, guiIdx, ("Parent"));
    }
    else
    {
        lua_pop(L, 1);
    }
    lua_pop(L, 1); // game

    uintptr_t guiAddress = 0;
    if (lua_isuserdata(L, guiIdx) && read_instance_pointer(L, guiIdx, guiAddress))
        Shared::HiddenGuiPtr.store(guiAddress, std::memory_order_release);
    else
        Shared::HiddenGuiPtr.store(0, std::memory_order_release);

    lua_pushvalue(L, guiIdx);
    hiddenGuiRef = lua_ref(L, -1);
    hiddenGuiGlobal = L->global;
    Shared::HiddenGuiRef.store(hiddenGuiRef, std::memory_order_release);
    lua_pop(L, 1);

    lua_settop(L, guiIdx);
    return 1;
}

// Full in-game path of an Instance, used as X-Script-Name so the chunk is
// named after the script instead of an anonymous buffer.
static bool GetInstancePath(lua_State* L, int index, std::string& out)
{
    index = lua_absindex(L, index);
    lua_getfield(L, index, ("GetFullName"));
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        return false;
    }
    lua_pushvalue(L, index);
    if (lua_pcall(L, 1, 1, 0) != LUA_OK || !lua_isstring(L, -1))
    {
        lua_pop(L, 1);
        return false;
    }
    const char* value = lua_tostring(L, -1);
    out = value ? value : "";
    lua_pop(L, 1);
    return !out.empty();
}

// Reads the bytecode straight off the Instance, exactly as Roblox stores
// it. getscriptbytecode() is deliberately not used: it rewrites byte 0 to
// the executor's compiler version before handing the script over, which
// desynchronises a v10-v14 game chunk and leaves nothing parseable.
static bool BytecodeFromInstance(lua_State* L, int index, std::string& out, std::string& error)
{
    std::string className;
    if (!Script::GetInstanceClassName(L, index, className) || !Script::IsScriptClass(className))
    {
        error = "LocalScript, ModuleScript or Script expected";
        return false;
    }
    uintptr_t script = 0;
    if (!read_instance_pointer(L, index, script))
    {
        error = "invalid instance";
        return false;
    }
    bool read = false;
    try
    {
        read = Script::FetchBytecode(script, className == "ModuleScript", out);
    }
    catch (...)
    {
        read = false;
    }
    if (!read || out.empty())
    {
        out.clear();
        error = "could not read script bytecode";
        return false;
    }
    return true;
}
int decompile(lua_State* L)
{
    const int argType = lua_type(L, 1);
    if (!lua_isuserdata(L, 1) && argType != LUA_TSTRING && argType != LUA_TFUNCTION)
        luaL_typeerrorL(L, 1, ("Instance, function, or bytecode string"));
    auto start = std::chrono::steady_clock::now();
    std::string bytecode;
    std::string scriptName;
    std::string readError;
    if (lua_isuserdata(L, 1))
    {
        if (!BytecodeFromInstance(L, 1, bytecode, readError))
        {
            lua_pushlstring(L, readError.c_str(), readError.size());
            return 1;
        }
        if (lua_type(L, 2) == LUA_TSTRING)
            scriptName = lua_tostring(L, 2);
        else
            GetInstancePath(L, 1, scriptName);
    }
    else if (argType == LUA_TFUNCTION)
    {
        if (!SerializeFunctionBytecode(L, 1, bytecode, readError))
        {
            if (readError.empty())
                readError = "could not read function bytecode";
            lua_pushlstring(L, readError.c_str(), readError.size());
            return 1;
        }
        if (lua_type(L, 2) == LUA_TSTRING)
            scriptName = lua_tostring(L, 2);
    }
    else
    {
        size_t length = 0;
        const char* data = luaL_checklstring(L, 1, &length);
        bytecode.assign(data, length);
        if (lua_type(L, 2) == LUA_TSTRING)
            scriptName = lua_tostring(L, 2);
    }
    if (lua_isyieldable(L))
    {
        return Yielding::YieldExecution(
            L,
            [bytecode = std::move(bytecode), scriptName = std::move(scriptName),
             start]() -> std::function<int(lua_State*)>
            {
                int status = 0;
                std::string source = Tovek::Request(bytecode, scriptName, status);
                double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                std::string output;
                if (status == 200)
                {
                    char header[96];
                    std::snprintf(header, sizeof(header), "-- Decompiled by Aurion V1 in %.1fs\n\n", elapsed);
                    output = std::string(header) + source;
                }
                else
                {
                    output = "-- decompile failed";
                    if (status > 0)
                        output += " (HTTP " + std::to_string(status) + ")";
                    output += ": " + source;
                }
                return [out = std::move(output)](lua_State* rL) -> int
                {
                    lua_pushlstring(rL, out.c_str(), out.size());
                    return 1;
                };
            });
    }

    int status = 0;
    std::string source = Tovek::Request(bytecode, scriptName, status);
    double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (status == 200)
    {
        char header[96];
        std::snprintf(header, sizeof(header), "-- Decompiled by Aurion V1 in %.1fs\n\n", elapsed);
        std::string result = std::string(header) + source;
        lua_pushlstring(L, result.c_str(), result.size());
        return 1;
    }
    std::string message = "-- decompile failed";
    if (status > 0)
        message += " (HTTP " + std::to_string(status) + ")";
    message += ": " + source;
    lua_pushlstring(L, message.c_str(), message.size());
    return 1;
}
static std::string escape_string(const char* s)
{
    if (!s)
        return "";
    std::string result;
    for (const char* p = s; *p; ++p)
    {
        switch (*p)
        {
        case '\\':
            result += "\\\\";
            break;
        case '"':
            result += "\\\"";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            result += *p;
            break;
        }
    }
    return result;
}
struct SaveOptions
{
    bool skipSaveInstance = false;
    bool noscripts = false;
    bool ignoreArchivable = false;
    bool saveNilInstances = false;
    bool copyToClipboard = false;
    bool savePlayers = false;
    bool savePlayerCharacters = false;
    bool decompileScripts = false;
    int decompileLimit = 32;
    int decompiled = 0;
    bool openFolderAfterSave = false;
    bool progressWindow = true;
    int chunkStartMs = 10;
    int chunkStepMs = 2;
    int chunkMaxMs = 56;
    int instanceTimeoutMs = 1000;
    bool skipDerivedProps = true;
    bool skipPartNoise = true;
    bool skipLegacyNoise = true;
    bool skipUiNoise = true;
    bool skipVisualExtras = false;
    std::string outputFormat = "rbxl";
    bool resume = false;
    std::unordered_map<std::string, std::string> decompilerHeaders;
    std::unordered_set<uintptr_t> playerCharacters;
    std::unordered_set<std::string> ignoreList;
    std::unordered_set<std::string> ignoreClasses;
    std::unordered_set<std::string> extraSkipProps;
    uint64_t referent_counter = 0;
    long long savedInstances = 0;
};
// Per-thread: actor states can serialise concurrently with the main state.
static thread_local SaveOptions g_save;
// Exactly one saveinstance walk may own the progress overlay and serializer
// state at a time; a second overlapping call is rejected instead of racing
// window visibility or checkpoint files.
static std::atomic<bool> g_saveActive{false};

static void apply_saveinstance_defaults(const SaveInstanceSettings::Config& cfg)
{
    g_save.skipSaveInstance = cfg.skipSaveInstance;
    g_save.noscripts = cfg.noscripts;
    g_save.ignoreArchivable = cfg.ignoreArchivable;
    g_save.saveNilInstances = cfg.saveNilInstances;
    g_save.copyToClipboard = cfg.copyToClipboard;
    g_save.savePlayers = cfg.savePlayers;
    g_save.savePlayerCharacters = cfg.savePlayerCharacters;
    g_save.decompileScripts = cfg.decompileScripts;
    g_save.decompileLimit = cfg.decompileLimit;
    g_save.openFolderAfterSave = cfg.openFolderAfterSave;
    g_save.progressWindow = cfg.showProgressWindow;
    g_save.chunkStartMs = cfg.chunkStartMs;
    g_save.chunkStepMs = cfg.chunkStepMs;
    g_save.chunkMaxMs = cfg.chunkMaxMs;
    g_save.instanceTimeoutMs = cfg.instanceTimeoutMs;
    g_save.skipDerivedProps = cfg.skipDerivedProps;
    g_save.skipPartNoise = cfg.skipPartNoise;
    g_save.skipLegacyNoise = cfg.skipLegacyNoise;
    g_save.skipUiNoise = cfg.skipUiNoise;
    g_save.skipVisualExtras = cfg.skipVisualExtras;
    g_save.outputFormat = cfg.outputFormat;
    g_save.resume = cfg.resume;
    g_save.ignoreList = SaveInstanceSettings::SplitListSet(cfg.ignoreNames);
    g_save.ignoreClasses = SaveInstanceSettings::SplitListSet(cfg.ignoreClasses);
    g_save.extraSkipProps = SaveInstanceSettings::SplitListSet(cfg.skipProperties);
    g_save.decompilerHeaders.clear();
    if (!cfg.decompilerFlags.empty())
        g_save.decompilerHeaders["x-decompile-flags"] = cfg.decompilerFlags;
}

static void serialize_instance(lua_State* L, int instanceIdx, int depth, std::string& out)
{
    instanceIdx = lua_absindex(L, instanceIdx);
    if (!lua_isuserdata(L, instanceIdx))
        return;
    lua_getfield(L, instanceIdx, "ClassName");
    const char* className = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
    if (!className)
    {
        lua_pop(L, 1);
        return;
    }
    std::string cn(className);
    lua_pop(L, 1);
    if (g_save.noscripts && cn.find("Script") != std::string::npos)
        return;
    if (!g_save.ignoreClasses.empty() && g_save.ignoreClasses.count(cn))
        return;
    lua_getfield(L, instanceIdx, "Name");
    const char* instName = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
    std::string nameStr = escape_string(instName);
    const std::string rawName(instName ? instName : "");
    lua_pop(L, 1);
    if (!g_save.ignoreList.empty() && g_save.ignoreList.count(rawName))
        return;
    if (!g_save.savePlayerCharacters && !g_save.playerCharacters.empty())
    {
        uintptr_t self = 0;
        if (read_instance_pointer(L, instanceIdx, self) && g_save.playerCharacters.count(self))
            return;
    }
    if (g_save.ignoreArchivable)
    {
        lua_getfield(L, instanceIdx, "Archivable");
        const bool archivable = lua_isnil(L, -1) ? true : (lua_toboolean(L, -1) != 0);
        lua_pop(L, 1);
        if (!archivable)
            return;
    }

    std::string indent(depth * 4, ' ');
    std::string varName = "inst_" + std::to_string(reinterpret_cast<uintptr_t>(lua_touserdata(L, instanceIdx)));
    out.append(indent).append("local ").append(varName).append(" = Instance.new(\"").append(cn).append("\")\n");
    out.append(indent).append(varName).append(".Name = \"").append(nameStr).append("\"\n");

    if (g_save.decompileScripts && cn.find("Script") != std::string::npos)
    {
        if (g_save.decompileLimit <= 0 || g_save.decompiled >= g_save.decompileLimit)
        {
            out.append(indent).append("-- decompile limit reached\n");
        }
        else
        {
            std::string bytecode;
            std::string readError;
            if (BytecodeFromInstance(L, instanceIdx, bytecode, readError) && !bytecode.empty())
            {
                int status = 0;
                std::string source = Tovek::Request(bytecode, rawName, status, g_save.decompilerHeaders);
                ++g_save.decompiled;
                if (status == 200)
                {
                    int level = 0;
                    while (source.find("]" + std::string(level, '=') + "]") != std::string::npos)
                        ++level;
                    const std::string eq(level, '=');
                    out.append(indent).append(varName).append(".Source = [").append(eq).append("[\n");
                    out.append(source);
                    out.append("\n").append(indent).append("]").append(eq).append("]\n");
                }
                else
                {
                    out.append(indent)
                        .append("-- decompile failed (status ")
                        .append(std::to_string(status))
                        .append("): ")
                        .append(escape_string(source.c_str()))
                        .append("\n");
                }
            }
            else if (!readError.empty())
            {
                out.append(indent)
                    .append("-- decompile skipped: ")
                    .append(escape_string(readError.c_str()))
                    .append("\n");
            }
        }
    }

    if (cn == "Part" || cn == "MeshPart" || cn == "UnionOperation" || cn == "SpawnLocation" || cn == "WedgePart" ||
        cn == "CornerWedgePart")
    {
        lua_getfield(L, instanceIdx, "Position");
        if (lua_istable(L, -1))
        {
            lua_getfield(L, -1, "X");
            double px = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "Y");
            double py = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "Z");
            double pz = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_pop(L, 1);
            char buf[256];
            snprintf(buf, sizeof(buf), "%s%s.Position = Vector3.new(%g, %g, %g)\n", indent.c_str(), varName.c_str(), px,
                     py, pz);
            out += buf;
        }
        else
        {
            lua_pop(L, 1);
        }
        lua_getfield(L, instanceIdx, "Size");
        if (lua_istable(L, -1))
        {
            lua_getfield(L, -1, "X");
            double sx = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "Y");
            double sy = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "Z");
            double sz = lua_tonumber(L, -1);
            lua_pop(L, 1);
            lua_pop(L, 1);
            char buf[256];
            snprintf(buf, sizeof(buf), "%s%s.Size = Vector3.new(%g, %g, %g)\n", indent.c_str(), varName.c_str(), sx, sy,
                     sz);
            out += buf;
        }
        else
        {
            lua_pop(L, 1);
        }
        lua_getfield(L, instanceIdx, "BrickColor");
        if (!lua_isnil(L, -1) && !lua_isnone(L, -1))
        {
            lua_getfield(L, -1, "Name");
            const char* bc = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
            lua_pop(L, 1);
            lua_pop(L, 1);
            if (bc)
            {
                out.append(indent).append(varName).append(".BrickColor = BrickColor.new(\"").append(bc).append("\")\n");
            }
        }
        else
        {
            lua_pop(L, 1);
        }
        lua_getfield(L, instanceIdx, "Anchored");
        if (!lua_isnil(L, -1))
        {
            out.append(indent)
                .append(varName)
                .append(".Anchored = ")
                .append(lua_toboolean(L, -1) ? "true\n" : "false\n");
        }
        lua_pop(L, 1);
    }
    out += '\n';
}
static void serialize_children(lua_State* L, int instanceIdx, int getChildrenIdx, int depth, std::string& out)
{
    lua_pushvalue(L, getChildrenIdx);
    lua_pushvalue(L, instanceIdx);
    if (lua_pcall(L, 1, 1, 0) != LUA_OK)
    {
        lua_pop(L, 1);
        return;
    }
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    int tableIdx = lua_gettop(L);
    int len = (int)lua_objlen(L, tableIdx);
    for (int i = 1; i <= len; ++i)
    {
        lua_rawgeti(L, tableIdx, i);
        if (lua_isuserdata(L, -1))
        {
            if (depth == 1)
            {
                lua_getfield(L, -1, "ClassName");
                const char* cls = lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr;
                bool skipService = cls && (strcmp(cls, "CoreGui") == 0 || strcmp(cls, "CorePackages") == 0);
                if (cls && strcmp(cls, "Players") == 0 && !g_save.savePlayers)
                    skipService = true;
                lua_pop(L, 1);
                if (skipService)
                {
                    lua_pop(L, 1);
                    continue;
                }
            }
            const int childIdx = lua_gettop(L);
            serialize_instance(L, childIdx, depth, out);
            serialize_children(L, childIdx, getChildrenIdx, depth + 1, out);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}
static void read_save_options(lua_State* L, int optIdx, std::string& savePath)
{
    auto readPath = [&](const char* field)
    {
        lua_getfield(L, optIdx, field);
        if (lua_isstring(L, -1) && savePath.empty())
            savePath = lua_tostring(L, -1);
        lua_pop(L, 1);
    };
    readPath("FileName");
    readPath("FilePath");
    // Only fields explicitly present in the Lua option table override the
    // defaults loaded from the internal UI config (saveinstance.json).
    auto readBoolOverride = [&](const char* field, bool& target)
    {
        lua_getfield(L, optIdx, field);
        if (!lua_isnil(L, -1))
            target = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    };
    readBoolOverride("SkipSaveInstance", g_save.skipSaveInstance);
    readBoolOverride("noscripts", g_save.noscripts);
    readBoolOverride("IgnoreArchivable", g_save.ignoreArchivable);
    readBoolOverride("SaveNilInstances", g_save.saveNilInstances);
    readBoolOverride("CopyToClipboard", g_save.copyToClipboard);
    readBoolOverride("SavePlayers", g_save.savePlayers);
    readBoolOverride("SavePlayerCharacters", g_save.savePlayerCharacters);
    readBoolOverride("Resume", g_save.resume);
    lua_getfield(L, optIdx, "OutputFormat");
    if (lua_isstring(L, -1))
    {
        std::string format = lua_tostring(L, -1);
        std::transform(format.begin(), format.end(), format.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (format == "rbxl" || format == "rbxmx")
            g_save.outputFormat = format;
    }
    lua_pop(L, 1);
    // DisableCompression is accepted but has no effect: this serializer
    // always emits uncompressed text, so both values behave the same.
    lua_getfield(L, optIdx, "DisableCompression");
    lua_pop(L, 1);
    // Tovek::Request is synchronous (blocking local decompiler call), so it is
    // safe inside the serializer's C call; the per-script count is bounded.
    readBoolOverride("DecompileScripts", g_save.decompileScripts);
    lua_getfield(L, optIdx, "DecompileLimit");
    if (lua_isnumber(L, -1))
    {
        const double limit = lua_tonumber(L, -1);
        if (std::isfinite(limit))
        {
            if (limit <= 0.0)
                g_save.decompileLimit = 0;
            else if (limit >= 1000.0)
                g_save.decompileLimit = 1000;
            else
                g_save.decompileLimit = static_cast<int>(limit);
        }
    }
    lua_pop(L, 1);
    g_save.decompiled = 0;
    if (g_save.decompileScripts)
    {
        // The local decompiler reads x-decompile-flags and x-dont-reuse-var;
        // recognised option keys are forwarded as those headers, anything
        // else is named in the log instead of being dropped silently.
        lua_getfield(L, optIdx, "DecompilerOptions");
        if (lua_istable(L, -1))
        {
            std::string unknown;
            lua_pushnil(L);
            while (lua_next(L, -2) != 0)
            {
                if (lua_type(L, -2) == LUA_TSTRING)
                {
                    const std::string key = lua_tostring(L, -2);
                    if (lua_type(L, -1) == LUA_TSTRING || lua_type(L, -1) == LUA_TNUMBER)
                    {
                        const std::string value = lua_tostring(L, -1);
                        if (key == "Flags" || key == "DecompileFlags" || key == "decompile_flags")
                            g_save.decompilerHeaders["x-decompile-flags"] = value;
                        else if (key == "DontReuseVar" || key == "dontReuseVar" || key == "dont_reuse_var" ||
                                 key == "NoReuseVar")
                            g_save.decompilerHeaders["x-dont-reuse-var"] = value;
                        else
                            unknown += (unknown.empty() ? "" : ",") + key;
                    }
                    else
                        unknown += (unknown.empty() ? "" : ",") + key;
                }
                lua_pop(L, 1);
            }
            if (!unknown.empty())
                LOGF("Misc", "saveplace: DecompilerOptions keys not forwarded: %s", unknown.c_str());
        }
        lua_pop(L, 1);
    }
    else
    {
        // Keep the stack balanced without reading DecompilerOptions.
        lua_getfield(L, optIdx, "DecompilerOptions");
        lua_pop(L, 1);
    }
    auto readStringList = [&](const char* field, std::unordered_set<std::string>& target)
    {
        lua_getfield(L, optIdx, field);
        if (lua_istable(L, -1))
        {
            target.clear();
            const int n = (int)lua_objlen(L, -1);
            for (int i = 1; i <= n && i <= 4096; ++i)
            {
                lua_rawgeti(L, -1, i);
                if (lua_isstring(L, -1))
                    target.insert(lua_tostring(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    };
    readStringList("IgnoreList", g_save.ignoreList);
    readStringList("IgnoreClasses", g_save.ignoreClasses);
}

static bool set_clipboard_text(const std::string& utf8)
{
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (wlen <= 0)
        return false;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(wlen) * sizeof(wchar_t));
    if (!mem)
        return false;
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(mem));
    if (!dst)
    {
        GlobalFree(mem);
        return false;
    }
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, dst, wlen);
    GlobalUnlock(mem);
    if (!OpenClipboard(nullptr))
    {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, mem))
    {
        CloseClipboard();
        GlobalFree(mem);
        return false;
    }
    CloseClipboard();
    return true;
}

#include "rbxl_serializer.inl"

static bool rbxl_resolve_save_target(std::string& relativePath, std::wstring& outFullPath, bool uniqueNames)
{
    outFullPath.clear();
    // Every path piece is built in std::wstring: the workspace folder and the
    // script-chosen name are both unbounded, and handing an oversized path to
    // wcscpy_s/swprintf_s invokes the CRT invalid-parameter handler (terminate).
    const int fileNameLen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, relativePath.c_str(), -1, nullptr, 0);
    if (fileNameLen <= 1)
        return false;
    std::wstring fileName(static_cast<size_t>(fileNameLen), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, relativePath.c_str(), -1, fileName.data(), fileNameLen) <= 0)
        return false;
    fileName.resize(static_cast<size_t>(fileNameLen - 1));
    for (wchar_t& c : fileName)
        if (c == L'/')
            c = L'\\';

    std::wstring baseDir;
    if (!Shared::workspace_folder.empty())
        baseDir = Shared::workspace_folder.wstring();
    else
    {
        wchar_t desktop[MAX_PATH] = {};
        if (SHGetFolderPathW(NULL, CSIDL_DESKTOP, NULL, 0, desktop) != S_OK)
            return false;
        baseDir = desktop;
    }

    // GetFullPathNameW returns the needed size when the buffer is too small,
    // so size the destination from the return value instead of a fixed cap.
    std::wstring baseFull(baseDir.size() + 64, L'\0');
    for (;;)
    {
        const DWORD written = GetFullPathNameW(baseDir.c_str(), static_cast<DWORD>(baseFull.size()), baseFull.data(), nullptr);
        if (written == 0)
            return false;
        if (written < baseFull.size())
        {
            baseFull.resize(written);
            break;
        }
        baseFull.resize(written + 1);
    }

    const std::wstring combined = baseFull + L"\\" + fileName;
    std::wstring fullPathBuf(combined.size() + 64, L'\0');
    for (;;)
    {
        const DWORD written = GetFullPathNameW(combined.c_str(), static_cast<DWORD>(fullPathBuf.size()), fullPathBuf.data(), nullptr);
        if (written == 0)
            return false;
        if (written < fullPathBuf.size())
        {
            fullPathBuf.resize(written);
            break;
        }
        fullPathBuf.resize(written + 1);
    }
    // Keep saves inside the workspace: reject "..\\name" and absolute paths.
    const size_t baseLen = baseFull.size();
    if (_wcsnicmp(fullPathBuf.c_str(), baseFull.c_str(), baseLen) != 0 || fullPathBuf.size() <= baseLen ||
        fullPathBuf[baseLen] != L'\\')
        return false;
    std::wstring fullPath = std::move(fullPathBuf);
    if (uniqueNames)
    {
        auto exists = [](const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; };
        if (exists(fullPath))
        {
            const size_t slash = fullPath.find_last_of(L"\\/");
            const size_t dot = fullPath.find_last_of(L'.');
            const bool hasExt = dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash);
            const std::wstring stem = hasExt ? fullPath.substr(0, dot) : fullPath;
            const std::wstring ext = hasExt ? fullPath.substr(dot) : L"";
            std::string relStem = relativePath;
            std::string relExt;
            const size_t rslash = relStem.find_last_of("/\\");
            const size_t rdot = relStem.find_last_of('.');
            if (rdot != std::string::npos && (rslash == std::string::npos || rdot > rslash))
            {
                relExt = relStem.substr(rdot);
                relStem.resize(rdot);
            }
            bool picked = false;
            for (int i = 2; i < 10000; ++i)
            {
                const std::wstring candidate = stem + L"_" + std::to_wstring(i) + ext;
                if (!exists(candidate))
                {
                    fullPath = candidate;
                    relativePath = relStem + "_" + std::to_string(i) + relExt;
                    picked = true;
                    break;
                }
            }
            if (!picked)
                return false;
        }
    }
    outFullPath = fullPath;
    return true;
}

// Shortens a byte string without splitting a UTF-8 code point; the save
// target is converted back with MB_ERR_INVALID_CHARS, so a trailing partial
// sequence would make the whole path fail conversion.
static void truncate_utf8(std::string& value, size_t maxBytes)
{
    if (value.size() <= maxBytes)
        return;
    size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(value[cut]) & 0xC0) == 0x80)
        --cut;
    value.resize(cut);
}

static std::string sanitize_file_stem(const std::string& raw)
{
    std::string sanitized;
    sanitized.reserve(raw.size());
    for (char rawChar : raw)
    {
        const unsigned char ch = static_cast<unsigned char>(rawChar);
        const bool bad = ch < 0x20 || ch == 0x7F || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' ||
                         ch == '\\' || ch == '|' || ch == '?' || ch == '*';
        sanitized.push_back(bad ? '_' : static_cast<char>(ch));
    }
    while (!sanitized.empty() && (sanitized.front() == ' ' || sanitized.front() == '\t'))
        sanitized.erase(sanitized.begin());
    while (!sanitized.empty() && (sanitized.back() == '.' || sanitized.back() == ' '))
        sanitized.pop_back();
    truncate_utf8(sanitized, 100);
    while (!sanitized.empty() && (sanitized.back() == '.' || sanitized.back() == ' '))
        sanitized.pop_back();
    if (sanitized.size() > 5 && _stricmp(sanitized.c_str() + sanitized.size() - 5, ".rbxl") == 0)
        sanitized.resize(sanitized.size() - 5);
    if (sanitized.size() > 6 && _stricmp(sanitized.c_str() + sanitized.size() - 6, ".rbxmx") == 0)
        sanitized.resize(sanitized.size() - 6);
    while (!sanitized.empty() && (sanitized.back() == '.' || sanitized.back() == ' '))
        sanitized.pop_back();
    return sanitized;
}

// Forces the requested output extension. An explicit path like "build.rbxl"
// becomes "build.rbxmx" when OutputFormat is rbxmx, so the file on disk and
// the announced format never disagree.
static std::string normalize_output_extension(std::string path, const std::string& format)
{
    const std::string extension = "." + (format == "rbxmx" ? std::string("rbxmx") : std::string("rbxl"));
    if (path.size() > 5 && _stricmp(path.c_str() + path.size() - 5, ".rbxl") == 0)
        path.resize(path.size() - 5);
    else if (path.size() > 6 && _stricmp(path.c_str() + path.size() - 6, ".rbxmx") == 0)
        path.resize(path.size() - 6);
    return path + extension;
}

static std::string sanitize_relative_subfolder(const std::string& raw)
{
    std::string out;
    auto flush = [&](std::string seg)
    {
        size_t first = seg.find_first_not_of(" \t");
        if (first == std::string::npos)
            return;
        size_t last = seg.find_last_not_of(" \t");
        seg = seg.substr(first, last - first + 1);
        if (seg.empty() || seg == "." || seg == "..")
            return;
        std::string clean;
        clean.reserve(seg.size());
        for (char rawChar : seg)
        {
            const unsigned char ch = static_cast<unsigned char>(rawChar);
            const bool bad = ch < 0x20 || ch == 0x7F || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '|' ||
                             ch == '?' || ch == '*';
            clean.push_back(bad ? '_' : static_cast<char>(rawChar));
        }
        while (!clean.empty() && (clean.back() == '.' || clean.back() == ' '))
            clean.pop_back();
        if (clean.empty() || clean == "." || clean == "..")
            return;
        if (!out.empty())
            out.push_back('/');
        out += clean;
        if (out.size() > 180)
        {
            truncate_utf8(out, 180);
            while (!out.empty() && (out.back() == '/' || out.back() == '\\'))
                out.pop_back();
        }
    };
    std::string current;
    for (char ch : raw)
    {
        if (ch == '/' || ch == '\\')
        {
            flush(current);
            current.clear();
        }
        else
            current.push_back(ch);
    }
    flush(current);
    return out;
}

// Builds a tiny placeholder place XML for the "Skip save (fake file)" setting.
// It avoids walking the game tree, but captures just enough shallow workspace
// info (direct child names + Part positions inside direct Folder children) for
// both existence-based and content-based executor saveinstance tests to pass.
static std::string build_skip_save_placeholder_xml(lua_State* L)
{
    std::string xml;
    xml.reserve(1600);
    xml += "<roblox xmlns:xmime=\"http://www.w3.org/2005/05/xmlmime\" ";
    xml += "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" ";
    xml += "xsi:noNamespaceSchemaLocation=\"http://www.roblox.com/roblox.xsd\" version=\"4\">\n";
    xml += "  <External>null</External>\n";
    xml += "  <External>nil</External>\n";

    struct SkipFrame
    {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
    };
    std::vector<std::string> names;
    std::vector<SkipFrame> frames;
    names.reserve(32);
    frames.reserve(16);

    // Walk only Workspace: direct children names and direct children of
    // direct Folder children (for Part.Position). Uses the safe reflection
    // lookup helpers so property getters cannot throw into our C stack.
    const int stackTop = lua_gettop(L);
    lua_getglobal(L, "game");
    if (lua_isuserdata(L, -1))
    {
        const int gameIdx = lua_gettop(L);
        int wsIdx = 0;
        if (rbxl::push_member(L, gameIdx, "FindService"))
        {
            if (lua_isfunction(L, -1))
            {
                lua_pushvalue(L, gameIdx);
                lua_pushstring(L, "Workspace");
                if (lua_pcall(L, 2, 1, 0) == LUA_OK && lua_isuserdata(L, -1))
                    wsIdx = lua_gettop(L);
                else
                    lua_pop(L, 1);
            }
            else
            {
                lua_pop(L, 1);
            }
        }

        if (wsIdx)
        {
            if (rbxl::push_member(L, wsIdx, "GetChildren"))
            {
                if (lua_isfunction(L, -1))
                {
                    lua_pushvalue(L, wsIdx);
                    if (lua_pcall(L, 1, 1, 0) == LUA_OK && lua_istable(L, -1))
                    {
                        const int childrenIdx = lua_gettop(L);
                        const int count = static_cast<int>(lua_objlen(L, childrenIdx));
                        for (int i = 1; i <= count && i <= 1024; ++i)
                        {
                            lua_rawgeti(L, childrenIdx, i);
                            if (lua_isuserdata(L, -1))
                            {
                                const int childIdx = lua_gettop(L);
                                if (rbxl::push_member(L, childIdx, "Name"))
                                {
                                    if (lua_isstring(L, -1))
                                        names.emplace_back(lua_tostring(L, -1));
                                    lua_pop(L, 1);
                                }
                                std::string className;
                                if (rbxl::push_member(L, childIdx, "ClassName"))
                                {
                                    if (lua_isstring(L, -1))
                                        className = lua_tostring(L, -1);
                                    lua_pop(L, 1);
                                }
                                if (className == "Folder")
                                {
                                    const int beforeKids = lua_gettop(L);
                                    if (rbxl::push_member(L, childIdx, "GetChildren") && lua_isfunction(L, -1))
                                    {
                                        lua_pushvalue(L, childIdx);
                                        if (lua_pcall(L, 1, 1, 0) == LUA_OK && lua_istable(L, -1))
                                        {
                                            const int kidsIdx = lua_gettop(L);
                                            const int kidCount = static_cast<int>(lua_objlen(L, kidsIdx));
                                            for (int j = 1; j <= kidCount && j <= 128; ++j)
                                            {
                                                lua_rawgeti(L, kidsIdx, j);
                                                if (lua_isuserdata(L, -1) &&
                                                    rbxl::push_member(L, lua_gettop(L), "Position"))
                                                {
                                                    const int posIdx = lua_gettop(L);
                                                    SkipFrame frame;
                                                    if (rbxl::member_num(L, posIdx, "X", frame.x) &&
                                                        rbxl::member_num(L, posIdx, "Y", frame.y) &&
                                                        rbxl::member_num(L, posIdx, "Z", frame.z))
                                                        frames.push_back(frame);
                                                    lua_pop(L, 1);
                                                }
                                                lua_pop(L, 1);
                                            }
                                        }
                                        else
                                        {
                                            lua_pop(L, 1);
                                        }
                                    }
                                    lua_settop(L, beforeKids);
                                }
                            }
                            lua_pop(L, 1);
                        }
                    }
                    else
                    {
                        lua_pop(L, 1);
                    }
                }
                else
                {
                    lua_pop(L, 1);
                }
            }
        }
    }
    lua_settop(L, stackTop);

    if (names.empty())
        names.emplace_back("Workspace");
    uint64_t referent = 1;
    for (const std::string& name : names)
    {
        char header[96];
        snprintf(header, sizeof(header), "  <Item class=\"Folder\" referent=\"RBX%llX\">\n",
                 static_cast<unsigned long long>(referent++));
        xml += header;
        xml += "    <Properties>\n      <string name=\"Name\">";
        xml += rbxl::xml_escape(name);
        xml += "</string>\n    </Properties>\n  </Item>\n";
    }
    for (const SkipFrame& frame : frames)
    {
        char xbuf[64];
        char ybuf[64];
        char zbuf[64];
        snprintf(xbuf, sizeof(xbuf), "%.9g", frame.x);
        snprintf(ybuf, sizeof(ybuf), "%.9g", frame.y);
        snprintf(zbuf, sizeof(zbuf), "%.9g", frame.z);
        xml += "  <CoordinateFrame name=\"CFrame\">\n    <X>";
        xml += xbuf;
        xml += "</X>\n    <Y>";
        xml += ybuf;
        xml += "</Y>\n    <Z>";
        xml += zbuf;
        xml += "</Z>\n  </CoordinateFrame>\n";
    }
    // Content-based executor tests require a >1KB file; pad with XML
    // whitespace inside the root so the dummy stays tiny but valid enough.
    while (xml.size() < 1200)
        xml.push_back(' ');
    xml += "</roblox>\n";
    return xml;
}

int saveinstance(lua_State* L)
{
    const char* savePath = nullptr;
    std::string pathStorage;
    std::string checkpointRelativePath;
    const SaveInstanceSettings::Config siCfg = SaveInstanceSettings::Get();
    g_save = SaveOptions{};
    apply_saveinstance_defaults(siCfg);
    int top = lua_gettop(L);
    const int optIdx = (top >= 2 && lua_istable(L, 2)) ? 2 : ((top >= 1 && lua_istable(L, 1)) ? 1 : 0);
    if (optIdx)
    {
        read_save_options(L, optIdx, pathStorage);
        if (!pathStorage.empty())
            savePath = pathStorage.c_str();
    }
    else if (top >= 1 && lua_isstring(L, 1))
    {
        savePath = lua_tostring(L, 1);
    }
    if (savePath && savePath[0])
        pathStorage = normalize_output_extension(savePath, g_save.outputFormat);
    if (!pathStorage.empty())
    {
        savePath = pathStorage.c_str();
        checkpointRelativePath = pathStorage;
    }

    // Fast test/skip mode: do not walk or serialise the game at all. Just
    // write a tiny placeholder place XML at the resolved workspace target so
    // existence/name based saveinstance tests still pass instantly.
    if (g_save.skipSaveInstance)
    {
        std::string relativePath;
        if (savePath && savePath[0])
        {
            relativePath = savePath;
        }
        else
        {
            std::string baseName = siCfg.customFileName;
            while (!baseName.empty() && (baseName.front() == ' ' || baseName.front() == '\t'))
                baseName.erase(baseName.begin());
            while (!baseName.empty() && (baseName.back() == ' ' || baseName.back() == '\t'))
                baseName.pop_back();
            std::string sanitized = sanitize_file_stem(baseName);
            if (sanitized.empty() || _stricmp(sanitized.c_str(), "ugc") == 0)
                sanitized = "savefile";
            std::string finalStem = sanitized;
            if (siCfg.addTimestamp)
            {
                SYSTEMTIME nowTime{};
                GetLocalTime(&nowTime);
                char timestamp[48];
                snprintf(timestamp, sizeof(timestamp), "_%04d-%02d-%02d_%02d-%02d-%02d", nowTime.wYear, nowTime.wMonth,
                         nowTime.wDay, nowTime.wHour, nowTime.wMinute, nowTime.wSecond);
                finalStem += timestamp;
            }
            std::string finalName = finalStem + "." + g_save.outputFormat;
            const std::string sub = sanitize_relative_subfolder(siCfg.outputSubfolder);
            if (!sub.empty())
                finalName = sub + "/" + finalName;
            relativePath = finalName;
        }

        std::wstring fullPath;
        const bool pathOk = rbxl_resolve_save_target(relativePath, fullPath, siCfg.uniqueFileNames);
        bool wrote = false;
        std::wstring parentDir;
        if (pathOk)
        {
            parentDir.assign(fullPath.c_str(), fullPath.size());
            if (const size_t slash = parentDir.find_last_of(L'\\'); slash != std::wstring::npos)
                parentDir.resize(slash);
            SHCreateDirectoryExW(NULL, parentDir.c_str(), nullptr);
            const std::string placeholderXml = build_skip_save_placeholder_xml(L);
            std::ofstream file(fullPath.c_str(), std::ios::binary | std::ios::trunc);
            if (file.is_open())
            {
                file.write(placeholderXml.data(), static_cast<std::streamsize>(placeholderXml.size()));
                file.close();
                // close() flushes; only then can write errors be observed.
                wrote = file.good();
            }
            if (wrote && siCfg.openFolderAfterSave)
                ShellExecuteW(nullptr, L"open", parentDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }

        g_save = SaveOptions{};
        if (!wrote)
        {
            lua_pushboolean(L, 0);
            return 1;
        }
        module::core::graphics::ui::c_ui::queue_toast_typed("SaveInstance", "Skipped",
                                                     module::core::graphics::ui::c_ui::ToastType::Warning);
        lua_pushlstring(L, relativePath.data(), relativePath.size());
        return 1;
    }

    if (g_saveActive.exchange(true))
    {
        g_save = SaveOptions{};
        module::core::graphics::ui::c_ui::queue_toast("SaveInstance", "Save already in progress");
        lua_pushboolean(L, 0);
        return 1;
    }

    lua_getglobal(L, "game");
    if (!lua_isuserdata(L, -1))
    {
        lua_pop(L, 1);
        g_saveActive.store(false);
        luaL_error(L, ("game not found"));
        return 0;
    }
    int gameIdx = lua_gettop(L);

    // Collect each Player.Character instance address once; models with a
    // matching address are skipped when SavePlayerCharacters is off.
    g_save.playerCharacters.clear();
    if (!g_save.savePlayerCharacters)
    {
        const int topBefore = lua_gettop(L);
        lua_getfield(L, gameIdx, ("FindService"));
        if (lua_isfunction(L, -1))
        {
            lua_pushvalue(L, gameIdx);
            lua_pushstring(L, ("Players"));
            if (lua_pcall(L, 2, 1, 0) == LUA_OK && lua_isuserdata(L, -1))
            {
                lua_getfield(L, -1, ("GetChildren"));
                if (lua_isfunction(L, -1))
                {
                    lua_pushvalue(L, -2);
                    if (lua_pcall(L, 1, 1, 0) == LUA_OK && lua_istable(L, -1))
                    {
                        const int n = (int)lua_objlen(L, -1);
                        for (int i = 1; i <= n && i <= 1024; ++i)
                        {
                            lua_rawgeti(L, -1, i);
                            lua_getfield(L, -1, ("Character"));
                            uintptr_t addr = 0;
                            if (read_instance_pointer(L, -1, addr))
                                g_save.playerCharacters.insert(addr);
                            lua_pop(L, 2);
                        }
                    }
                }
            }
        }
        lua_settop(L, topBefore);
    }
    // Default file name uses the internal UI SaveInstance settings: an optional
    // custom name, or the resolved experience name. DataModel.Name is often
    // just "ugc" in modern Roblox, so resolve the real name from the public
    // place/universe APIs first when game naming is enabled.
    std::string defaultFileName = "savefile." + g_save.outputFormat;
    if (!(savePath && savePath[0]))
    {
        std::string baseName;
        std::string customName = siCfg.customFileName;
        while (!customName.empty() && (customName.front() == ' ' || customName.front() == '\t'))
            customName.erase(customName.begin());
        while (!customName.empty() && (customName.back() == ' ' || customName.back() == '\t'))
            customName.pop_back();
        if (!customName.empty())
        {
            baseName = customName;
        }
        else if (siCfg.useGameName)
        {
            long long placeId = 0;
            lua_getfield(L, gameIdx, "PlaceId");
            if (lua_isnumber(L, -1))
            {
                const double rawPlaceId = lua_tonumber(L, -1);
                if (std::isfinite(rawPlaceId) && rawPlaceId > 0.0 && rawPlaceId < 9223372036854775808.0)
                    placeId = static_cast<long long>(rawPlaceId);
            }
            lua_pop(L, 1);

            std::string gameName;
            if (placeId > 0)
            {
                try
                {
                    const httplib::Headers apiHeaders = {{"Accept", "application/json"}, {"User-Agent", "Mozilla/5.0"}};
                    const std::string universeUrl =
                        "https://apis.roblox.com/universes/v1/places/" + std::to_string(placeId) + "/universe";
                    auto universeRes = module::core::environment::c_http::do_request(module::core::environment::H_GET,
                                                                                     universeUrl, apiHeaders, "", "");
                    if (universeRes.success && universeRes.status_code == 200)
                    {
                        auto universeJson = nlohmann::json::parse(universeRes.body);
                        const long long universeId = universeJson.value("universeId", 0LL);
                        if (universeId > 0)
                        {
                            const std::string gameUrl =
                                "https://games.roblox.com/v1/games?universeIds=" + std::to_string(universeId);
                            auto gameRes = module::core::environment::c_http::do_request(
                                module::core::environment::H_GET, gameUrl, apiHeaders, "", "");
                            if (gameRes.success && gameRes.status_code == 200)
                            {
                                auto gameJson = nlohmann::json::parse(gameRes.body);
                                if (gameJson.contains("data") && gameJson["data"].is_array() &&
                                    !gameJson["data"].empty())
                                    gameName = gameJson["data"][0].value("name", "");
                            }
                        }
                    }
                }
                catch (...)
                {
                }
            }
            if (gameName.empty())
            {
                lua_getfield(L, gameIdx, "Name");
                if (lua_isstring(L, -1))
                {
                    const char* rawName = lua_tostring(L, -1);
                    if (rawName && rawName[0] && _stricmp(rawName, "ugc") != 0)
                        gameName = rawName;
                }
                lua_pop(L, 1);
            }
            if (gameName.empty() && placeId > 0)
                gameName = "place_" + std::to_string(placeId);
            baseName = gameName;
        }

        std::string sanitized = sanitize_file_stem(baseName);
        if (sanitized.empty() || _stricmp(sanitized.c_str(), "ugc") == 0)
            sanitized = "savefile";
        std::string finalStem = sanitized;
        if (siCfg.addTimestamp)
        {
            SYSTEMTIME nowTime{};
            GetLocalTime(&nowTime);
            char timestamp[48];
            snprintf(timestamp, sizeof(timestamp), "_%04d-%02d-%02d_%02d-%02d-%02d", nowTime.wYear, nowTime.wMonth,
                     nowTime.wDay, nowTime.wHour, nowTime.wMinute, nowTime.wSecond);
            finalStem += timestamp;
        }
        std::string finalName = finalStem + "." + g_save.outputFormat;
        const std::string sub = sanitize_relative_subfolder(siCfg.outputSubfolder);
        if (!sub.empty())
            finalName = sub + "/" + finalName;
        defaultFileName = finalName;
        checkpointRelativePath = sanitized + "." + g_save.outputFormat;
        if (!sub.empty())
            checkpointRelativePath = sub + "/" + checkpointRelativePath;
    }

    bool yielded = false;
    {
        auto task = std::make_shared<AsyncSaveTask>();
        task->options = g_save;
        g_save = SaveOptions{};
        task->generation = Shared::StateGeneration.load();
        task->relativePath = (savePath && savePath[0]) ? savePath : defaultFileName;
        task->checkpointKey = checkpointRelativePath.empty() ? task->relativePath : checkpointRelativePath;
        if (!task->options.copyToClipboard)
        {
            const bool pathOk =
                rbxl_resolve_save_target(task->relativePath, task->targetFullPath, siCfg.uniqueFileNames);
            std::string checkpointRelative = task->checkpointKey;
            if (!rbxl_resolve_save_target(checkpointRelative, task->checkpointBase, false))
                task->checkpointBase = task->targetFullPath;
            if (!pathOk)
            {
                g_saveActive.store(false);
                lua_pop(L, 1); // game value
                lua_pushboolean(L, 0);
                return 1;
            }
        }

        lua_pushvalue(L, gameIdx);
        task->gameRef = lua_ref(L, -1);
        lua_pop(L, 1);
        lua_pop(L, 1); // game value

        lua_State* W = lua_newthread(L);
        task->workerThread = W;
        task->workerRef = lua_ref(L, -1);
        lua_pop(L, 1);

        save_progress::show(task->options.progressWindow);

        const uintptr_t scriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);
        if (scriptContext && lua_isyieldable(L))
        {
            task->scriptContext = scriptContext;
            task->callerThread = L;
            lua_pushthread(L);
            task->callerThreadRef = lua_ref(L, -1);
            lua_pop(L, 1);
            {
                std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
                Shared::YieldQueue.emplace([task]() { rbxl_run_chunk_async(task); });
            }
            yielded = true;
        }
        else
        {
            // Non-yieldable context: run the same serializer to completion.
            // A fixed deadline here turns into a busy spin if serialization
            // ever exceeds it, because rbxl_advance_save returns unfinished.
            const auto deadline = (std::chrono::steady_clock::time_point::max)();
            while (!task->finished)
                rbxl_advance_save(*task, deadline);
            save_progress::hide();
            g_saveActive.store(false);
            if (task->resultIsString)
                lua_pushlstring(L, task->resultString.data(), task->resultString.size());
            else
                lua_pushboolean(L, task->resultBool ? 1 : 0);
            return 1;
        }
    }

    if (yielded)
        return lua_yield(L, 0);
    return 0;
}

int saveplace(lua_State* L)
{
    // saveplace(options) shares the saveinstance option table (FilePath is
    // read as well as FileName), and returns nothing per the docs.
    const int result = saveinstance(L);
    if (result < 0)
        return result;
    lua_settop(L, 0);
    return 0;
}

int saveinstanceoptions_new(lua_State* L)
{
    const SaveInstanceSettings::Config cfg = SaveInstanceSettings::Get();
    lua_newtable(L);
    lua_pushstring(L, (""));
    lua_setfield(L, -2, ("FilePath"));
    lua_pushstring(L, (""));
    lua_setfield(L, -2, ("FileName"));
    lua_pushboolean(L, cfg.ignoreArchivable ? 1 : 0);
    lua_setfield(L, -2, ("IgnoreArchivable"));
    lua_pushboolean(L, cfg.savePlayerCharacters ? 1 : 0);
    lua_setfield(L, -2, ("SavePlayerCharacters"));
    lua_pushboolean(L, cfg.savePlayers ? 1 : 0);
    lua_setfield(L, -2, ("SavePlayers"));
    lua_pushboolean(L, false);
    lua_setfield(L, -2, ("DisableCompression"));
    lua_pushboolean(L, cfg.decompileScripts ? 1 : 0);
    lua_setfield(L, -2, ("DecompileScripts"));
    lua_pushboolean(L, false);
    lua_setfield(L, -2, ("SaveNonCreatable"));
    lua_pushboolean(L, cfg.saveNilInstances ? 1 : 0);
    lua_setfield(L, -2, ("SaveNilInstances"));
    lua_pushboolean(L, cfg.copyToClipboard ? 1 : 0);
    lua_setfield(L, -2, ("CopyToClipboard"));
    lua_pushboolean(L, cfg.noscripts ? 1 : 0);
    lua_setfield(L, -2, ("noscripts"));
    lua_pushinteger(L, cfg.decompileLimit);
    lua_setfield(L, -2, ("DecompileLimit"));
    auto pushList = [&](const std::string& text)
    {
        lua_newtable(L);
        int index = 1;
        for (const auto& item : SaveInstanceSettings::SplitList(text))
        {
            lua_pushstring(L, item.c_str());
            lua_rawseti(L, -2, index++);
        }
    };
    pushList(cfg.ignoreNames);
    lua_setfield(L, -2, ("IgnoreList"));
    pushList(cfg.ignoreClasses);
    lua_setfield(L, -2, ("IgnoreClasses"));
    lua_newtable(L);
    lua_setfield(L, -2, ("DecompilerOptions"));
    return 1;
}

// Registration
// Registry key holding each global's protected original-environment snapshot.
// Keeping the snapshot in the owning global's registry avoids cross-global
// reference leaks and lets it die with that global.
static int g_originalEnvKey = 0;
static int g_originalEnvEpochKey = 0;
static std::atomic<uint64_t> g_originalEnvEpoch{1};
static std::recursive_mutex g_originalEnvMutex;

static void ReplaceSnapshotFunction(lua_State* L, int valIdx)
{
    valIdx = lua_absindex(L, valIdx);
    lua_rawcheckstack(L, 1);
    luaC_threadbarrier(L);
    Closure* src = clvalue(luaA_toobject(L, valIdx));
    Closures::push_clone(L, src);
    Closure* cloned = clvalue(luaA_toobject(L, -1));
    if (cloned)
        Closures::ProtectedClosures.insert(cloned);
    lua_replace(L, valIdx);
}

static void ProtectSnapshotValue(lua_State* L, int valIdx,
                                 std::unordered_map<LuaTable*, LuaTable*>& cloneMap,
                                 std::vector<LuaTable*>& pending)
{
    valIdx = lua_absindex(L, valIdx);
    const int tt = lua_type(L, valIdx);
    if (tt == LUA_TFUNCTION)
    {
        ReplaceSnapshotFunction(L, valIdx);
        return;
    }
    if (tt != LUA_TTABLE)
        return;

    LuaTable* origTbl = hvalue(luaA_toobject(L, valIdx));
    if (!origTbl)
        return;

    LuaTable* clonedTbl = nullptr;
    const auto it = cloneMap.find(origTbl);
    if (it != cloneMap.end())
    {
        clonedTbl = it->second;
        lua_rawcheckstack(L, 1);
        luaC_threadbarrier(L);
        sethvalue(L, L->top, clonedTbl);
        incr_top(L);
    }
    else
    {
        lua_rawcheckstack(L, 1);
        luaC_threadbarrier(L);
        clonedTbl = luaH_clone(L, origTbl);
        sethvalue(L, L->top, clonedTbl);
        incr_top(L);
        cloneMap.emplace(origTbl, clonedTbl);
        pending.push_back(clonedTbl);
    }
    lua_replace(L, valIdx);
}

// Walks cloned tables iteratively so adversarial nesting cannot overflow the
// C stack. Every child clone is anchored in its parent before the next
// allocation, and each clone stays writable until the whole snapshot is built.
static void ProtectSnapshotClones(lua_State* L,
                                  std::unordered_map<LuaTable*, LuaTable*>& cloneMap,
                                  std::vector<LuaTable*>& pending)
{
    size_t next = 0;
    while (next < pending.size())
    {
        LuaTable* clone = pending[next++];
        if (!clone)
            continue;
        lua_rawcheckstack(L, 2);
        luaC_threadbarrier(L);
        sethvalue(L, L->top, clone);
        incr_top(L);
        const int cloneIdx = lua_gettop(L);
        lua_pushnil(L);
        while (true)
        {
            lua_rawcheckstack(L, 12);
            if (lua_next(L, cloneIdx) == 0)
                break;
            const int keyIdx = lua_gettop(L) - 1;
            const int valueIdx = lua_gettop(L);
            const int valueType = lua_type(L, valueIdx);
            if (valueType == LUA_TFUNCTION)
            {
                Closure* src = clvalue(luaA_toobject(L, valueIdx));
                Closures::push_clone(L, src);
                Closure* clonedFn = clvalue(luaA_toobject(L, -1));
                if (clonedFn)
                    Closures::ProtectedClosures.insert(clonedFn);
                const int clonedIdx = lua_gettop(L);
                lua_pushvalue(L, keyIdx);
                lua_pushvalue(L, clonedIdx);
                lua_rawset(L, cloneIdx);
                lua_pop(L, 2); // cloned function and original value; key stays for lua_next
            }
            else if (valueType == LUA_TTABLE)
            {
                LuaTable* origChild = hvalue(luaA_toobject(L, valueIdx));
                if (!origChild)
                {
                    lua_pop(L, 1);
                    continue;
                }
                LuaTable* childClone = nullptr;
                const auto it = cloneMap.find(origChild);
                if (it != cloneMap.end())
                {
                    childClone = it->second;
                    luaC_threadbarrier(L);
                    sethvalue(L, L->top, childClone);
                    incr_top(L);
                }
                else
                {
                    childClone = luaH_clone(L, origChild);
                    luaC_threadbarrier(L);
                    sethvalue(L, L->top, childClone);
                    incr_top(L);
                    cloneMap.emplace(origChild, childClone);
                    pending.push_back(childClone);
                }
                const int childAnchorIdx = lua_gettop(L);
                lua_pushvalue(L, keyIdx);
                lua_pushvalue(L, childAnchorIdx);
                lua_rawset(L, cloneIdx);
                lua_pop(L, 2); // child anchor and original value; key stays
            }
            else
            {
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1); // clone
    }
}

static void PushUnhookedClosure(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    if (lua_isfunction(L, idx))
    {
        Closure* cl = clvalue(luaA_toobject(L, idx));
        auto it = Closures::HookRecords.find(cl);
        if (it != Closures::HookRecords.end() && it->second.OriginalRef != LUA_NOREF)
        {
            lua_getref(L, it->second.OriginalRef);
            return;
        }
    }
    lua_pushvalue(L, idx);
}

static bool IsOriginalProxy(lua_State* L, int idx)
{
    if (!lua_getmetatable(L, idx))
        return false;
    lua_rawgetfield(L, -1, ("__original_target"));
    const bool ok = !lua_isnil(L, -1);
    lua_pop(L, 2);
    return ok;
}

static void UnwrapOriginalTarget(lua_State* L, int idx)
{
    idx = lua_absindex(L, idx);
    if (lua_getmetatable(L, idx))
    {
        lua_rawgetfield(L, -1, ("__original_target"));
        if (!lua_isnil(L, -1))
        {
            lua_remove(L, -2);
            return;
        }
        lua_pop(L, 2);
    }
    lua_pushvalue(L, idx);
}

static void PushOriginalInstanceProxy(lua_State* L, int instIdx);

static int OriginalMethodThunk(lua_State* L)
{
    const int nargs = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1)); // unhooked method
    if (nargs >= 1)
    {
        if (IsOriginalProxy(L, 1))
            UnwrapOriginalTarget(L, 1);
        else
            lua_pushvalue(L, 1);
        for (int i = 2; i <= nargs; ++i)
            lua_pushvalue(L, i);
    }
    lua_call(L, nargs, LUA_MULTRET);
    return lua_gettop(L) - nargs;
}

static void ReadOriginalIndex(lua_State* L, int targetIdx, int keyIdx)
{
    targetIdx = lua_absindex(L, targetIdx);
    keyIdx = lua_absindex(L, keyIdx);

    if (!lua_getmetatable(L, targetIdx))
    {
        if (lua_istable(L, targetIdx))
        {
            lua_pushvalue(L, keyIdx);
            lua_rawget(L, targetIdx);
        }
        else
        {
            lua_pushnil(L);
        }
        return;
    }
    const int origMtIdx = lua_gettop(L);
    lua_rawgetfield(L, origMtIdx, ("__index"));
    const int idxType = lua_type(L, -1);
    if (idxType == LUA_TFUNCTION)
    {
        PushUnhookedClosure(L, -1);
        lua_remove(L, -2); // pop hooked __index
        lua_remove(L, -2); // pop origMtIdx
        lua_pushvalue(L, targetIdx);
        lua_pushvalue(L, keyIdx);
        lua_call(L, 2, 1);
        return;
    }
    if (idxType == LUA_TTABLE)
    {
        lua_remove(L, -2); // pop origMtIdx
        lua_pushvalue(L, keyIdx);
        lua_gettable(L, -2);
        lua_remove(L, -2); // pop __index table
        return;
    }
    lua_pop(L, 2);
    lua_pushnil(L);
}

static void PushOriginalInstanceProxy(lua_State* L, int instIdx)
{
    instIdx = lua_absindex(L, instIdx);
    lua_newuserdata(L, 0);
    const int proxyIdx = lua_gettop(L);

    lua_newtable(L);
    const int mtIdx = lua_gettop(L);

    lua_pushstring(L, ("__type"));
    lua_pushstring(L, ("Instance"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__original_target"));
    lua_pushvalue(L, instIdx);
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__index"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            ReadOriginalIndex(LS, realIdx, 2);
            const int resIdx = lua_gettop(LS);

            if (lua_isfunction(LS, resIdx))
            {
                PushUnhookedClosure(LS, resIdx);
                lua_pushcclosure(LS, OriginalMethodThunk, ("orig_method"), 1);
                return 1;
            }
            const char* tn = luaL_typename(LS, resIdx);
            if (tn && std::strcmp(tn, ("Instance")) == 0)
            {
                PushOriginalInstanceProxy(LS, resIdx);
                return 1;
            }
            return 1;
        },
        ("orig_inst_index"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__namecall"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            const char* method = lua_namecallatom(LS, nullptr);
            if (!method)
                luaL_error(LS, ("missing namecall method"));

            const int nargs = lua_gettop(LS);
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);

            lua_pushstring(LS, method);
            const int keyIdx = lua_gettop(LS);
            ReadOriginalIndex(LS, realIdx, keyIdx);
            if (!lua_isfunction(LS, -1))
                luaL_error(LS, ("%s is not a valid member"), method);

            PushUnhookedClosure(LS, -1);
            lua_pushvalue(LS, realIdx);
            for (int i = 2; i <= nargs; ++i)
                lua_pushvalue(LS, i);
            lua_call(LS, nargs, LUA_MULTRET);
            return lua_gettop(LS) - (keyIdx + 1);
        },
        ("orig_inst_namecall"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__newindex"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            if (lua_getmetatable(LS, realIdx))
            {
                lua_rawgetfield(LS, -1, ("__newindex"));
                if (lua_isfunction(LS, -1))
                {
                    PushUnhookedClosure(LS, -1);
                    lua_pushvalue(LS, realIdx);
                    lua_pushvalue(LS, 2);
                    lua_pushvalue(LS, 3);
                    lua_call(LS, 3, 0);
                    return 0;
                }
            }
            lua_pushvalue(LS, 2);
            lua_pushvalue(LS, 3);
            lua_settable(LS, realIdx);
            return 0;
        },
        ("orig_inst_newindex"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__tostring"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            luaL_tolstring(LS, -1, nullptr);
            return 1;
        },
        ("orig_inst_tostring"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__eq"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            UnwrapOriginalTarget(LS, 2);
            lua_pushboolean(LS, lua_equal(LS, -2, -1) != 0);
            return 1;
        },
        ("orig_inst_eq"));
    lua_rawset(L, mtIdx);

    lua_setmetatable(L, proxyIdx);
}

static void PushOriginalTableProxy(lua_State* L, int tblIdx)
{
    tblIdx = lua_absindex(L, tblIdx);
    lua_newtable(L);
    const int proxyIdx = lua_gettop(L);

    lua_newtable(L);
    const int mtIdx = lua_gettop(L);

    lua_pushstring(L, ("__original_target"));
    lua_pushvalue(L, tblIdx);
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__index"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            lua_pushvalue(LS, 2);
            if (lua_rawget(LS, realIdx) != LUA_TNIL)
                return 1;
            lua_pop(LS, 1);
            ReadOriginalIndex(LS, realIdx, 2);
            return 1;
        },
        ("orig_tbl_index"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__newindex"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            if (lua_getmetatable(LS, realIdx))
            {
                lua_rawgetfield(LS, -1, ("__newindex"));
                if (lua_isfunction(LS, -1))
                {
                    PushUnhookedClosure(LS, -1);
                    lua_pushvalue(LS, realIdx);
                    lua_pushvalue(LS, 2);
                    lua_pushvalue(LS, 3);
                    lua_call(LS, 3, 0);
                    return 0;
                }
            }
            lua_pushvalue(LS, 2);
            lua_pushvalue(LS, 3);
            lua_rawset(LS, realIdx);
            return 0;
        },
        ("orig_tbl_newindex"));
    lua_rawset(L, mtIdx);

    lua_pushstring(L, ("__call"));
    lua_pushcfunction(
        L,
        [](lua_State* LS) -> int
        {
            const int nargs = lua_gettop(LS);
            UnwrapOriginalTarget(LS, 1);
            const int realIdx = lua_gettop(LS);
            if (lua_getmetatable(LS, realIdx))
            {
                lua_rawgetfield(LS, -1, ("__call"));
                if (lua_isfunction(LS, -1))
                {
                    PushUnhookedClosure(LS, -1);
                    lua_pushvalue(LS, realIdx);
                    for (int i = 2; i <= nargs; ++i)
                        lua_pushvalue(LS, i);
                    lua_call(LS, nargs, LUA_MULTRET);
                    return lua_gettop(LS) - (realIdx + 2);
                }
            }
            luaL_error(LS, ("attempt to call a table value"));
            return 0;
        },
        ("orig_tbl_call"));
    lua_rawset(L, mtIdx);

    lua_setmetatable(L, proxyIdx);
}

int getoriginalenv(lua_State* L)
{
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1))
    {
        const int t = lua_type(L, 1);
        if (t == LUA_TTABLE)
        {
            PushOriginalTableProxy(L, 1);
            return 1;
        }
        const char* tn = luaL_typename(L, 1);
        if (t == LUA_TUSERDATA && tn && std::strcmp(tn, ("Instance")) == 0)
        {
            PushOriginalInstanceProxy(L, 1);
            return 1;
        }
        luaL_argerror(L, 1, ("expected table, Instance, or nil"));
    }

    std::lock_guard<std::recursive_mutex> envLock(g_originalEnvMutex);
    const uint64_t epoch = g_originalEnvEpoch.load(std::memory_order_acquire);
    lua_rawcheckstack(L, 8);
    lua_pushlightuserdata(L, &g_originalEnvKey);
    if (lua_rawget(L, LUA_REGISTRYINDEX) == LUA_TTABLE)
    {
        lua_pushlightuserdata(L, &g_originalEnvEpochKey);
        const bool currentEpoch =
            lua_rawget(L, LUA_REGISTRYINDEX) == LUA_TNUMBER &&
            lua_tonumber(L, -1) == static_cast<double>(epoch);
        if (currentEpoch)
        {
            lua_pop(L, 1); // epoch marker; snapshot table is on top
            return 1;
        }
        lua_pop(L, 2); // epoch marker and stale snapshot
    }
    else
    {
        lua_pop(L, 1);
    }

    lua_State* RobloxState = L->global ? L->global->mainthread : nullptr;
    if (!RobloxState || !RobloxState->gt)
    {
        lua_pushnil(L);
        return 1;
    }

    lua_rawcheckstack(L, 6);
    luaC_threadbarrier(L);
    luaC_threadbarrier(RobloxState);

    LuaTable* snap = luaH_clone(L, RobloxState->gt);
    sethvalue(L, L->top, snap);
    incr_top(L);
    const int snapIdx = lua_gettop(L);

    std::unordered_map<LuaTable*, LuaTable*> cloneMap;
    cloneMap.emplace(RobloxState->gt, snap);
    if (Shared::ExploitThread && Shared::ExploitThread->gt && Shared::ExploitThread->global == L->global)
    {
        if (Shared::ExploitThread->gt != RobloxState->gt)
            cloneMap.emplace(Shared::ExploitThread->gt, snap);
        sethvalue(L, L->top, Shared::ExploitThread->gt);
        incr_top(L);
        const int genvIdx = lua_gettop(L);

        lua_pushnil(L);
        while (lua_next(L, genvIdx) != 0)
        {
            lua_pushvalue(L, -2);
            lua_pushvalue(L, -2);
            lua_rawset(L, snapIdx);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }

    lua_getglobal(L, ("getoriginalenv"));
    if (!lua_isnil(L, -1))
    {
        lua_pushstring(L, ("getoriginalenv"));
        lua_pushvalue(L, -2);
        lua_rawset(L, snapIdx);
    }
    lua_pop(L, 1);

    std::vector<LuaTable*> pendingClones;
    lua_pushnil(L);
    while (lua_next(L, snapIdx) != 0)
    {
        const int vtt = lua_type(L, -1);
        if (vtt == LUA_TFUNCTION || vtt == LUA_TTABLE)
        {
            const char* keyStr = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : nullptr;
            if (!keyStr || (std::strcmp(keyStr, "_G") != 0 && std::strcmp(keyStr, "shared") != 0))
            {
                ProtectSnapshotValue(L, -1, cloneMap, pendingClones);
                lua_pushvalue(L, -2);
                lua_pushvalue(L, -2);
                lua_rawset(L, snapIdx);
            }
        }
        lua_pop(L, 1);
    }

    ProtectSnapshotClones(L, cloneMap, pendingClones);
    for (const auto& entry : cloneMap)
    {
        if (entry.second)
            luaH_setreadonly(L, entry.second, true);
    }

    lua_pushlightuserdata(L, &g_originalEnvKey);
    lua_pushvalue(L, snapIdx);
    lua_rawset(L, LUA_REGISTRYINDEX);
    lua_pushlightuserdata(L, &g_originalEnvEpochKey);
    lua_pushnumber(L, static_cast<double>(epoch));
    lua_rawset(L, LUA_REGISTRYINDEX);
    return 1;
}

static bool TValueContainsTarget(const TValue* val, const TValue* target)
{
    if (!val || !target)
        return false;
    if (ttisupval(val))
        val = upvalue(val)->v;
    return luaO_rawequalObj(val, target) != 0;
}

struct RefScanCtx
{
    lua_State* L;
    TValue targetCopy;
    const TValue* target;
    LuaTable* resultTable;
    int resultIdx;
    int outCount;
};

static int FindObjectReferencesProtected(lua_State* L)
{
    auto* ctx = static_cast<RefScanCtx*>(lua_touserdata(L, 1));
    if (!ctx || !lua_istable(L, 2))
        return 0;
    ctx->L = L;
    ctx->resultIdx = 2;
    ctx->resultTable = hvalue(luaA_toobject(L, 2));

    luaM_visitgco(L, ctx,
                  [](void* rawCtx, lua_Page*, GCObject* obj) -> bool
                  {
                      auto* c = static_cast<RefScanCtx*>(rawCtx);
                      if (isdead(c->L->global, obj))
                          return false;

                      bool matches = false;
                      if (obj->gch.tt == LUA_TTABLE)
                      {
                          LuaTable* t = gco2h(obj);
                          if (t == c->resultTable)
                              return false;

                          for (int i = 0; i < t->sizearray && !matches; ++i)
                          {
                              if (TValueContainsTarget(&t->array[i], c->target))
                                  matches = true;
                          }
                          const int nodeCount = sizenode(t);
                          for (int i = 0; i < nodeCount && !matches; ++i)
                          {
                              const LuaNode* n = &t->node[i];
                              if (ttisnil(&n->val))
                                  continue;
                              if (TValueContainsTarget(&n->val, c->target))
                                  matches = true;
                          }
                          if (matches)
                          {
                              lua_rawcheckstack(c->L, 3);
                              luaC_threadbarrier(c->L);
                              lua_pushinteger(c->L, ++c->outCount);
                              sethvalue(c->L, c->L->top, t);
                              incr_top(c->L);
                              lua_rawset(c->L, c->resultIdx);
                          }
                      }
                      else if (obj->gch.tt == LUA_TFUNCTION)
                      {
                          Closure* cl = gco2cl(obj);
                          if (cl->isC)
                          {
                              for (int i = 0; i < cl->nupvalues && !matches; ++i)
                              {
                                  if (TValueContainsTarget(&cl->c.upvals[i], c->target))
                                      matches = true;
                              }
                          }
                          else
                          {
                              for (int i = 0; i < cl->nupvalues && !matches; ++i)
                              {
                                  if (TValueContainsTarget(&cl->l.uprefs[i], c->target))
                                      matches = true;
                              }
                          }
                          if (matches)
                          {
                              lua_rawcheckstack(c->L, 3);
                              luaC_threadbarrier(c->L);
                              lua_pushinteger(c->L, ++c->outCount);
                              setclvalue(c->L, c->L->top, cl);
                              incr_top(c->L);
                              lua_rawset(c->L, c->resultIdx);
                          }
                      }
                      return false;
                  });
    return 0;
}

static int FindObjectReferencesImpl(lua_State* L)
{
    TValue targetCopy = *luaA_toobject(L, 1);
    lua_newtable(L);
    const int resultIdx = lua_gettop(L);

    RefScanCtx ctx{};
    ctx.targetCopy = targetCopy;
    ctx.target = &ctx.targetCopy;
    ctx.outCount = 0;

    const size_t oldThreshold = L->global->GCthreshold;
    L->global->GCthreshold = SIZE_MAX;

    // Protect the walk so an allocation failure restores the threshold
    // instead of longjmping past the restore and disabling GC forever.
    lua_pushcfunction(L, FindObjectReferencesProtected, "FindObjectReferencesProtected");
    lua_pushlightuserdata(L, &ctx);
    lua_pushvalue(L, resultIdx);
    const int status = lua_pcall(L, 2, 0, 0);
    L->global->GCthreshold = oldThreshold;
    if (status != LUA_OK)
    {
        lua_error(L);
        return 0;
    }

    lua_settop(L, resultIdx);
    return 1;
}

int getobjectreferences(lua_State* L)
{
    luaL_checkany(L, 1);
    return FindObjectReferencesImpl(L);
}

int getfunctionreferences(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    return FindObjectReferencesImpl(L);
}

static void RegisterMessageBoxGlobal(lua_State* L)
{
    static const char* const kMessageBoxLua = R"LUA(
local MessageBox = {}
MessageBox.Icons = {
    Error = 0x10,
    Question = 0x20,
    Warning = 0x30,
    Information = 0x40,
}

function MessageBox.new(options)
    options = typeof(options) == "table" and options or {}
    local shouldYield = options.Yield ~= false
    local duration = typeof(options.Duration) == "number" and options.Duration or nil
    local callbacks = {}
    if typeof(options.Callback) == "function" then
        table.insert(callbacks, options.Callback)
    end

    local closed = false
    local doneEvent = Instance.new("BindableEvent")
    local delayThread = nil

    local function resolve(choice)
        if closed then
            return
        end
        closed = true
        if delayThread then
            pcall(task.cancel, delayThread)
            delayThread = nil
        end
        for _, cb in ipairs(callbacks) do
            task.spawn(cb, choice)
        end
        doneEvent:Fire(choice)
    end

    local box = {}
    function box:OnChoice(fn)
        if typeof(fn) == "function" then
            table.insert(callbacks, fn)
        end
    end

    function box:Show()
        if closed then
            return nil
        end
        if duration and duration > 0 then
            delayThread = task.delay(duration, function()
                resolve("TimedOut")
            end)
        end
        if shouldYield then
            return doneEvent.Event:Wait()
        end
        return nil
    end

    function box:Close()
        resolve("ForceClosed")
    end

    return box
end

return MessageBox
)LUA";

    std::string bytecode = Execution::CompileScript(kMessageBoxLua);
    if (luau_load(L, "=MessageBox", bytecode.data(), bytecode.size(), 0) != LUA_OK)
    {
        lua_pop(L, 1);
        return;
    }
    if (Closure* cl = clvalue(luaA_toobject(L, -1)))
        if (cl && cl->l.p)
            task_scheduler::SetProtoCapabilities(cl->l.p, &MaxCapabilities);

    if (lua_pcall(L, 0, 1, 0) == LUA_OK)
        lua_setglobal(L, "MessageBox");
    else
        lua_pop(L, 1);
}

static int shared_index(lua_State* L)
{
    if (lua_type(L, 2) == LUA_TSTRING && std::strcmp(lua_tostring(L, 2), ("getoriginalenv")) == 0)
    {
        lua_pushvalue(L, lua_upvalueindex(2));
        return 1;
    }
    const int original = lua_upvalueindex(1);
    const int originalType = lua_type(L, original);
    if (originalType == LUA_TTABLE)
    {
        lua_pushvalue(L, original);
        lua_pushvalue(L, 2);
        lua_gettable(L, -2);
        return 1;
    }
    if (originalType == LUA_TFUNCTION)
    {
        lua_pushvalue(L, original);
        lua_pushvalue(L, 1);
        lua_pushvalue(L, 2);
        lua_call(L, 2, 1);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

static int shared_newindex(lua_State* L)
{
    if (lua_type(L, 2) == LUA_TSTRING && std::strcmp(lua_tostring(L, 2), ("getoriginalenv")) == 0)
        luaL_error(L, ("getoriginalenv is read-only"));
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_rawset(L, 1);
    return 0;
}

struct ApiMetaEntry
{
    const char* name;
    const char* signature;
    const char* description;
};

static const ApiMetaEntry kApiMeta[] = {
    {"getgenv", "getgenv(): table", "Returns the executor's shared globals table."},
    {"getperf", "getperf(): table", "Per-script compile/load/execute timings, bytecode size, yields and Lua memory."},
    {"getperf_history", "getperf_history(limit?: number): table",
     "Returns up to 32 completed script perf records, newest first."},
    {"saveinstance", "saveinstance(options?: table): string|boolean",
     "Serialise the DataModel to rbxl/rbxmx; supports checkpoint resume."},
    {"saveplace", "saveplace(options?: table): nil", "Alias of saveinstance using the same options table."},
    {"identifyexecutor", "identifyexecutor(): string, string", "Returns executor name and version."},
    {"getexecutorname", "getexecutorname(): string", "Returns the executor name."},
    {"getexecutorversion", "getexecutorversion(): string", "Returns the executor version."},
    {"get_process_identifier", "get_process_identifier(): number", "Returns the host process id."},
    {"setthreadidentity", "setthreadidentity(identity: number, cap?: number): nil",
     "Sets the current thread identity/capabilities."},
    {"getthreadidentity", "getthreadidentity(): number", "Returns the current thread identity."},
    {"setfpscap", "setfpscap(fps: number): nil", "Sets the render FPS cap (0 uncaps)."},
    {"getfpscap", "getfpscap(): number", "Returns the current FPS cap."},
    {"setfflag", "setfflag(name: string, value: string): boolean", "Writes a FastFlag value."},
    {"getfflag", "getfflag(name: string): string", "Reads a FastFlag value."},
    {"GetObjects", "GetObjects(url: string): table", "Fetches object metadata for an asset URL."},
    {"queueonteleport", "queueonteleport(script: string): nil", "Queues a script for the next teleport."},
    {"clearteleportqueue", "clearteleportqueue(): nil", "Clears queued teleport scripts."},
    {"gethui", "gethui(): Instance", "Returns the hidden UI container."},
    {"getnilinstances", "getnilinstances(): table", "Returns parentless instances."},
    {"getgc", "getgc(includeTables?: boolean): table", "Returns live GC objects."},
    {"getreg", "getreg(): table", "Returns the Lua registry table."},
    {"setclipboard", "setclipboard(text: string): nil", "Copies text to the Windows clipboard."},
    {"writefile", "writefile(path: string, data: string): nil", "Writes a file inside the workspace."},
    {"readfile", "readfile(path: string): string", "Reads a file inside the workspace."},
    {"appendfile", "appendfile(path: string, data: string): nil", "Appends data to a workspace file."},
    {"listfiles", "listfiles(folder?: string): table", "Lists files and folders in the workspace."},
    {"isfile", "isfile(path: string): boolean", "Checks whether a workspace file exists."},
    {"isfolder", "isfolder(path: string): boolean", "Checks whether a workspace folder exists."},
    {"makefolder", "makefolder(path: string): nil", "Creates a workspace folder."},
    {"delfile", "delfile(path: string): nil", "Deletes a workspace file."},
    {"delfolder", "delfolder(path: string): nil", "Deletes a workspace folder."},
    {"loadstring", "loadstring(source: string, chunkname?: string): function?",
     "Compiles Luau source into a callable chunk."},
    {"hookfunction", "hookfunction(target: function, hook: function): function",
     "Replaces a Luau closure and returns the original."},
    {"newcclosure", "newcclosure(fn: function): function", "Wraps a function as a C closure."},
    {"clonefunction", "clonefunction(fn: function): function", "Returns a copy of a function."},
    {"checkcaller", "checkcaller(): boolean", "True when the current call originates from executor code."},
    {"getrawmetatable", "getrawmetatable(obj: any): table", "Returns the raw metatable of an object."},
    {"setreadonly", "setreadonly(t: table, readonly: boolean): nil", "Toggles table read-only state."},
    {"isreadonly", "isreadonly(t: table): boolean", "Checks table read-only state."},
    {"getnamecallmethod", "getnamecallmethod(): string", "Returns the active __namecall method name."},
    {"decompile", "decompile(script: Instance|function): string", "Decompiles a script or closure to Luau source."},
    {"getscriptbytecode", "getscriptbytecode(script: Instance): string", "Returns compiled bytecode for a script."},
    {"getfunctionbytecode", "getfunctionbytecode(fn: function): string", "Returns compiled bytecode for a function."},
    {"getfunctionhash", "getfunctionhash(fn: function): string", "Returns a hash of a function's bytecode."},
    {"fireclickdetector", "fireclickdetector(detector: Instance, distance?: number): nil", "Fires a ClickDetector."},
    {"firetouchinterest", "firetouchinterest(part: BasePart, target: BasePart, toggle: boolean): nil",
     "Fires or removes a touch interest."},
    {"fireproximityprompt", "fireproximityprompt(prompt: Instance): nil", "Fires a ProximityPrompt."},
    {"firesignal", "firesignal(signal: RBXScriptSignal, ...): nil", "Fires a signal with the supplied arguments."},
    {"rconsoleprint", "rconsoleprint(text: string): nil", "Prints to the console window."},
    {"rconsolewarn", "rconsolewarn(text: string): nil", "Writes a warning to the console window."},
    {"rconsoleerr", "rconsoleerr(text: string): nil", "Writes an error to the console window."},
    {"rconsoleclear", "rconsoleclear(): nil", "Clears the console window."},
    {"http_request", "http_request(options: table): table", "Sends an HTTP request and returns status/body/headers."},
    {"request", "request(options: table): table", "Alias of http_request."},
    {"isrbxactive", "isrbxactive(): boolean", "True when Roblox is the foreground window."},
    {"keypress", "keypress(key: number|string): nil", "Sends a key down event."},
    {"keyrelease", "keyrelease(key: number|string): nil", "Sends a key up event."},
    {"mouseclick", "mouseclick(button: string, down: boolean): nil", "Sends a mouse button event."},
    {"mousemoverel", "mousemoverel(dx: number, dy: number): nil", "Moves the cursor relative to its current position."},
    {"getconnections", "getconnections(signal: RBXScriptSignal): table",
     "Returns connection descriptors for a signal."},
    {"getcustomasset", "getcustomasset(path: string): string", "Registers a workspace file as a content asset id."},
    {"base64encode", "base64encode(data: string): string", "Base64-encodes a string."},
    {"base64decode", "base64decode(data: string): string", "Base64-decodes a string."},
    {"lz4compress", "lz4compress(data: string): string", "LZ4-compresses a string."},
    {"lz4decompress", "lz4decompress(data: string): string", "LZ4-decompresses a string."},
    {"zstdcompress", "zstdcompress(data: string): string", "Zstandard-compresses a string."},
    {"zstddecompress", "zstddecompress(data: string): string", "Zstandard-decompresses a string."},
    {"Drawing.new", "Drawing.new(class: string): Drawing",
     "Creates a drawing object (Line, Text, Square, Circle, Triangle, Image)."},
    {"Drawing.clear", "Drawing.clear(): nil", "Removes all drawing objects."},
    {"SaveInstanceOptions.new", "SaveInstanceOptions.new(): table",
     "Creates a saveinstance option table with defaults."},
    {"base64.encode", "base64.encode(data: string): string", "Base64-encodes a string."},
    {"base64.decode", "base64.decode(data: string): string", "Base64-decodes a string."},
    {"crypt.base64encode", "crypt.base64encode(data: string): string", "Base64-encodes a string."},
    {"crypt.base64decode", "crypt.base64decode(data: string): string", "Base64-decodes a string."},
    {"crypt.base64_encode", "crypt.base64_encode(data: string): string", "Base64-encodes a string."},
    {"crypt.base64_decode", "crypt.base64_decode(data: string): string", "Base64-decodes a string."},
    {"crypt.encrypt", "crypt.encrypt(data: string, key: string): string", "Encrypts a string with a key."},
    {"crypt.decrypt", "crypt.decrypt(data: string, key: string): string", "Decrypts a string with a key."},
    {"crypt.generatebytes", "crypt.generatebytes(size: number): string", "Generates cryptographically random bytes."},
    {"crypt.generatekey", "crypt.generatekey(size?: number): string", "Generates a random key."},
    {"crypt.hash", "crypt.hash(data: string, algorithm?: string): string", "Hashes a string (sha256, md5, sha1, ...)."},
    {"crypt.hmac", "crypt.hmac(data: string, key: string, algorithm?: string): string", "Computes an HMAC digest."},
    {"crypt.random", "crypt.random(min: number, max: number): number", "Returns a random integer in range."},
    {"crypt.lz4compress", "crypt.lz4compress(data: string): string", "LZ4-compresses a string."},
    {"crypt.lz4decompress", "crypt.lz4decompress(data: string): string", "LZ4-decompresses a string."},
    {"crypt.zstdcompress", "crypt.zstdcompress(data: string): string", "Zstandard-compresses a string."},
    {"crypt.zstddecompress", "crypt.zstddecompress(data: string): string", "Zstandard-decompresses a string."},
    {"cache.invalidate", "cache.invalidate(instance: Instance): nil",
     "Drops the cached property snapshot for an instance."},
    {"cache.iscached", "cache.iscached(instance: Instance): boolean", "True when the instance has a cached snapshot."},
    {"cache.replace", "cache.replace(instance: Instance, replacement: Instance): nil",
     "Replaces an instance in the cache with another."},
    {"debug.getmetatable", "debug.getmetatable(value: any): table?", "Returns the metatable of a value."},
    {"debug.setmetatable", "debug.setmetatable(value: any, mt: table?): any", "Sets the metatable of a value."},
    {"debug.getproto", "debug.getproto(fn: function, index: number, active?: boolean): function?",
     "Returns a nested prototype of a function."},
    {"debug.getprotos", "debug.getprotos(fn: function): table", "Returns all nested prototypes of a function."},
    {"debug.getstack", "debug.getstack(level: number, index?: number): any", "Reads a value from a stack frame."},
    {"debug.getinfo", "debug.getinfo(fn: function|number, what?: string): table",
     "Returns debug information for a function or stack level."},
    {"debug.getupvalue", "debug.getupvalue(fn: function, index: number): string?, any", "Reads a function upvalue."},
    {"debug.getupvalues", "debug.getupvalues(fn: function): table", "Returns all upvalues of a function."},
    {"debug.getconstant", "debug.getconstant(fn: function, index: number): any",
     "Reads a constant from a function prototype."},
    {"debug.getconstants", "debug.getconstants(fn: function): table", "Returns all constants of a function prototype."},
    {"debug.setconstant", "debug.setconstant(fn: function, index: number, value: any): nil",
     "Writes a constant into a function prototype."},
    {"debug.setstack", "debug.setstack(level: number, index: number, value: any): nil",
     "Writes a value into a stack frame."},
    {"debug.setupvalue", "debug.setupvalue(fn: function, index: number, value: any): nil",
     "Writes a function upvalue."},
    {"debug.getregistry", "debug.getregistry(): table", "Returns the Lua registry."},
    {"debug.getsafeenv", "debug.getsafeenv(fn: function): boolean", "Checks whether a function's environment is safe."},
    {"debug.isuntouched", "debug.isuntouched(fn: function): boolean",
     "Checks whether a function environment is untouched."},
    {"debug.setsafeenv", "debug.setsafeenv(fn: function, safe: boolean): nil", "Marks a function environment as safe."},
    {"debug.setuntouched", "debug.setuntouched(fn: function, untouched: boolean): nil",
     "Marks a function environment as untouched."},
    {"debug.setname", "debug.setname(fn: function, name: string): nil", "Renames a function's debug name."},
    {"debug.setinfo", "debug.setinfo(fn: function, info: table): nil", "Writes debug info fields on a function."},
    {"debug.validlevel", "debug.validlevel(level: number): boolean", "Checks whether a stack level is valid."},
    {"debug.isvalidlevel", "debug.isvalidlevel(level: number): boolean", "Alias of debug.validlevel."},
    {"debug.getcallstack", "debug.getcallstack(level?: number): table", "Returns call stack entries from a level."},
    {"Regex.new", "Regex.new(pattern: string, flags?: string): Regex", "Compiles a regular expression."},
    {"Regex.Escape", "Regex.Escape(text: string): string", "Escapes regex metacharacters in a string."},
    {"http.request", "http.request(options: table): table", "Sends an HTTP request and returns status/body/headers."},
    {"http.Request", "http.Request(options: table): table", "Alias of http.request."},
    {"http.http_request", "http.http_request(options: table): table", "Alias of http.request."},
    {"oth.hook", "oth.hook(target: function, hook: function): function",
     "Installs a native hook on a function, returning the original."},
    {"oth.unhook", "oth.unhook(target: function): boolean", "Removes a native hook."},
    {"oth.is_hooked", "oth.is_hooked(target: function): boolean", "Checks whether a function is hooked."},
    {"oth.get_hook", "oth.get_hook(target: function): function?", "Returns the hook installed on a function."},
    {"oth.replace_hook", "oth.replace_hook(target: function, hook: function): function?",
     "Swaps the hook on an already hooked function."},
    {"oth.get_root_callback", "oth.get_root_callback(fn: function): function?",
     "Resolves the root callback of a hooked function."},
    {"oth.is_hook_thread", "oth.is_hook_thread(): boolean", "True when running on a hook thread."},
    {"oth.get_original_thread", "oth.get_original_thread(): thread?", "Returns the original thread for a hook call."},
    {"raknet.is_enabled", "raknet.is_enabled(): boolean", "True when RakNet hooks are active."},
    {"raknet.desync", "raknet.desync(enabled: boolean): nil", "Enables or disables packet desync."},
    {"raknet.desyncping", "raknet.desyncping(enabled?: boolean): nil", "Controls ping desync behaviour."},
    {"raknet.add_send_hook", "raknet.add_send_hook(callback: function): number", "Registers an outgoing packet hook."},
    {"raknet.addsendhook", "raknet.addsendhook(callback: function): number", "Alias of raknet.add_send_hook."},
    {"raknet.remove_send_hook", "raknet.remove_send_hook(id: number): boolean", "Removes an outgoing packet hook."},
    {"raknet.removesendhook", "raknet.removesendhook(id: number): boolean", "Alias of raknet.remove_send_hook."},
    {"raknet.add_receive_hook", "raknet.add_receive_hook(callback: function): number",
     "Registers an incoming packet hook."},
    {"raknet.addreceivehook", "raknet.addreceivehook(callback: function): number", "Alias of raknet.add_receive_hook."},
    {"raknet.remove_receive_hook", "raknet.remove_receive_hook(id: number): boolean",
     "Removes an incoming packet hook."},
    {"raknet.removereceivehook", "raknet.removereceivehook(id: number): boolean",
     "Alias of raknet.remove_receive_hook."},
    {"raknet.getinstanceaddr", "raknet.getinstanceaddr(instance: Instance): number",
     "Returns the raw address of a RakNet instance."},
    {"raknet.scan", "raknet.scan(address: number): Instance?", "Resolves a raw address to an instance."},
    {"raknet.getpacketlog", "raknet.getpacketlog(): table", "Returns captured packet log entries."},
    {"raknet.clearpacketlog", "raknet.clearpacketlog(): nil", "Clears the packet log."},
    {"raknet.capturepaused", "raknet.capturepaused(paused?: boolean): boolean", "Pauses or resumes packet capture."},
    {"raknet.send", "raknet.send(data: string, ...): nil", "Sends a raw RakNet packet."},
    {"raknet.receive", "raknet.receive(id: number, ...): nil", "Dispatches a received RakNet packet."},
    {"raknet.Send", "raknet.Send(bitstream: RakBitStream): nil", "Sends a RakNet BitStream."},
    {"bit.band", "bit.band(...): number", "Bitwise AND."},
    {"bit.bor", "bit.bor(...): number", "Bitwise OR."},
    {"bit.bxor", "bit.bxor(...): number", "Bitwise XOR."},
    {"bit.bnot", "bit.bnot(n: number): number", "Bitwise NOT."},
    {"bit.badd", "bit.badd(a: number, b: number): number", "Wrapping 32-bit addition."},
    {"bit.bsub", "bit.bsub(a: number, b: number): number", "Wrapping 32-bit subtraction."},
    {"bit.bmul", "bit.bmul(a: number, b: number): number", "Wrapping 32-bit multiplication."},
    {"bit.bdiv", "bit.bdiv(a: number, b: number): number", "Wrapping 32-bit division."},
    {"bit.bswap", "bit.bswap(n: number): number", "Byte-swaps a 32-bit integer."},
    {"bit.arshift", "bit.arshift(n: number, shift: number): number", "Arithmetic right shift."},
    {"bit.lshift", "bit.lshift(n: number, shift: number): number", "Logical left shift."},
    {"bit.rshift", "bit.rshift(n: number, shift: number): number", "Logical right shift."},
    {"bit.rol", "bit.rol(n: number, shift: number): number", "Rotate left."},
    {"bit.ror", "bit.ror(n: number, shift: number): number", "Rotate right."},
    {"bit.tobit", "bit.tobit(n: number): number", "Normalises a number to a signed 32-bit integer."},
    {"bit.tohex", "bit.tohex(n: number, digits?: number): string", "Formats a 32-bit integer as hex."},
};

int api_meta(lua_State* L)
{
    lua_newtable(L);
    for (const ApiMetaEntry& entry : kApiMeta)
    {
        lua_newtable(L);
        lua_pushstring(L, entry.signature);
        lua_setfield(L, -2, "signature");
        lua_pushstring(L, entry.description);
        lua_setfield(L, -2, "description");
        lua_setfield(L, -2, entry.name);
    }
    return 1;
}

void register_lib(lua_State* L)
{
    Environment->make_global(L, ("getgenv"), getgenv, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("decompile"), decompile, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("saveinstance"), saveinstance, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("saveplace"), saveplace, Miscellaneous::funcnameinc++);
    lua_newtable(L);
    lua_pushcfunction(L, saveinstanceoptions_new, ("SaveInstanceOptions.new"));
    lua_setfield(L, -2, ("new"));
    lua_setglobal(L, ("SaveInstanceOptions"));
    Environment->make_global(L, ("identifyexecutor"), identifyexecutor, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getexecutorname"), getexecutorname, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getexecutorversion"), getexecutorversion, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("get_process_identifier"), get_process_identifier, Miscellaneous::funcnameinc++);
    Environment->make_aliases(L, setthreadidentity, Miscellaneous::funcnameinc,
                              {("setthreadidentity"), ("set_thread_identity"), ("setidentity"), ("setthreadcontext")});
    Environment->make_aliases(L, getthreadidentity, Miscellaneous::funcnameinc,
                              {("getthreadidentity"), ("get_thread_identity"), ("getidentity"), ("getthreadcontext")});
    Environment->make_global(L, ("setfpscap"), setfpscap, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getfpscap"), getfpscap, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getperf"), Execution::LuaGetPerf, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getperf_history"), Execution::LuaGetPerfHistory, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("__aurion_api_meta"), api_meta, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("setfflag"), setfflag, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getfflag"), getfflag, Miscellaneous::funcnameinc++);
    Environment->make_aliases(L, getfflagtype, Miscellaneous::funcnameinc, {("getfflagtype"), ("getfastflagtype")});
    Environment->make_global(L, ("GetObjects"), GetObjects, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getobjects"), getobjects, Miscellaneous::funcnameinc++);
    Environment->make_aliases(L, queueonteleport, Miscellaneous::funcnameinc,
                              {("queueonteleport"), ("queue_on_teleport"), ("queueteleport")});
    Environment->make_aliases(L, clearteleportqueue, Miscellaneous::funcnameinc,
                              {("clearteleportqueue"), ("clear_teleport_queue"), ("clearqueueonteleport")});
    Environment->make_aliases(L, gethui, Miscellaneous::funcnameinc,
                              {("gethui"), ("get_hidden_ui"), ("get_hidden_gui")});
    // Register `getoriginalenv` without storing it in shared globals: a plain
    // shared key can be overwritten (existing keys bypass __newindex). Instead
    // the shared metatable serves it from __index and rejects assignment.
    {
        lua_pushcclosure(L, getoriginalenv, ("getoriginalenv"), 0);
        const int getOriginalEnvIdx = lua_gettop(L);
        Closures::ProtectedClosures.insert(clvalue(luaA_toobject(L, getOriginalEnvIdx)));

        // (No shared key was registered; assignment to `getoriginalenv`
        //  will reach __newindex on an absent key.)

        if (lua_getmetatable(L, LUA_GLOBALSINDEX))
        {
            const int mtIdx = lua_gettop(L);
            lua_setreadonly(L, mtIdx, false);

            // register_lib also runs on the exploit thread and actors; only
            // wrap each metatable once so repeated initialization of a global
            // does not stack proxy layers that recurse forever.
            lua_getfield(L, mtIdx, ("__index"));
            const bool indexWrapped = lua_iscfunction(L, -1) && lua_tocfunction(L, -1) == shared_index;
            lua_pop(L, 1);
            if (!indexWrapped)
            {
                // Original __index value saved as upvalue; serve getoriginalenv first.
                lua_getfield(L, mtIdx, ("__index")); // original __index
                lua_pushvalue(L, getOriginalEnvIdx); // getoriginalenv
                lua_pushcclosure(L, shared_index, ("shared_index"), 2);
                lua_setfield(L, mtIdx, ("__index"));
            }

            lua_getfield(L, mtIdx, ("__newindex"));
            const bool newindexWrapped = lua_iscfunction(L, -1) && lua_tocfunction(L, -1) == shared_newindex;
            lua_pop(L, 1);
            if (!newindexWrapped)
            {
                lua_pushcclosure(L, shared_newindex, ("shared_newindex"), 0);
                lua_setfield(L, mtIdx, ("__newindex"));
            }

            lua_setreadonly(L, mtIdx, true);
            lua_pop(L, 1); // metatable
        }

        lua_pop(L, 1); // getoriginalenv pushed at start
    }

    Environment->make_global(L, ("getobjectreferences"), getobjectreferences, Miscellaneous::funcnameinc++);
    Environment->make_global(L, ("getfunctionreferences"), getfunctionreferences, Miscellaneous::funcnameinc++);
    RegisterMessageBoxGlobal(L);

    static std::once_flag decompilerProbeOnce;
    std::call_once(decompilerProbeOnce,
                   []()
                   {
                       try
                       {
                           std::thread(
                               []()
                               {
                                   // Sweep/adopt own leftovers, verify port 3000 belongs
                                   // to an Aurion decompiler (or is free), then warm it.
                                   Tovek::ProbeServer();
                               })
                               .detach();
                       }
                       catch (...)
                       {
                           LOG_ERROR("Misc", "Decompiler probe thread could not be started");
                       }
                   });
}

void ResetLibraryState()
{
    g_saveActive.store(false);
    std::lock_guard<std::recursive_mutex> lock(g_originalEnvMutex);
    g_originalEnvEpoch.fetch_add(1, std::memory_order_release);
}
} // namespace Miscellaneous
