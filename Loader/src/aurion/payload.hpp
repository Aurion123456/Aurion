#pragma once

#include <Windows.h>

#include <functional>
#include <string>
#include <vector>

// Downloads the pinned Module.dll + decompiler.exe, verifies notarization with
// SHA-256, briefly stages them in C:\Windows\System, then moves them into a
// private per-injection runtime folder so the mapped DLL never locks the
// visible system path. Cleanup deletes both files and sweeps the runtime folder.
namespace AurionPayload
{
using ProgressFn = std::function<void(const std::string&)>;

struct RuntimePayloads
{
    std::wstring runtimeDirectory;
    std::wstring modulePath;
    std::wstring decompilerPath;
};

struct Removal
{
    enum class State
    {
        Deleted,
        Absent,
        ScheduledForReboot,
        Failed,
    };

    std::wstring path;
    State state = State::Failed;
    DWORD error = 0;
};

std::wstring StagingDirectory();
std::wstring StagedPath(const wchar_t* fileName);

// Removes (or, when locked by an older injected session, relocates and
// schedules deletion of) leftover Module.dll / decompiler.exe in the system
// staging directory.
bool ClearSystemStaging(const ProgressFn& progress, std::string& error);

// Downloads both payloads over HTTPS (or reuses the SHA-verified startup
// cache), checks size + SHA-256 in memory, stages them in StagingDirectory(),
// then moves them into a private runtime folder.
bool StageAll(const ProgressFn& progress, RuntimePayloads& out, std::string& error);

// Background auto-download of both pinned payloads into the verified
// local cache (%LOCALAPPDATA%\Aurion\payloads). StageAll consumes the
// cache when its SHA-256 matches the pin, so inject never waits on the
// network after a successful prefetch. Safe to call on a detached thread;
// failures are reported and retried at inject time.
void PrefetchPayloads(const ProgressFn& progress);

// Tries immediate deletion for both runtime files. A mapped DLL or running
// decompiler.exe is locked by Windows until the target exits, so those get
// PendingFileRenameOperations scheduled for the next boot.
std::vector<Removal> RemoveAll(const RuntimePayloads& payloads);

// Deletes the private runtime folder tree once the Roblox PID has exited.
void SweepRuntimeDirectory(const RuntimePayloads& payloads);

// Removes %LOCALAPPDATA%\Aurion\payloads (the verified download cache) and
// cancels the background prefetch so it cannot recreate the folder. Called
// after an injection succeeds; returns true when the folder is gone.
bool PurgePayloadCache(const ProgressFn& progress);
} // namespace AurionPayload
