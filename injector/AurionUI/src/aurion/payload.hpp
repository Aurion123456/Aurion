#pragma once

#include <Windows.h>

#include <functional>
#include <string>
#include <vector>





namespace RuntimePayload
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




bool ClearSystemStaging(const ProgressFn& progress, std::string& error);




bool StageAll(const ProgressFn& progress, RuntimePayloads& out, std::string& error);






void PrefetchPayloads(const ProgressFn& progress);




std::vector<Removal> RemoveAll(const RuntimePayloads& payloads);


void SweepRuntimeDirectory(const RuntimePayloads& payloads);




bool PurgePayloadCache(const ProgressFn& progress);
}
