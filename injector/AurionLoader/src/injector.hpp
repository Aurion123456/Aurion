#pragma once

#include <Windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct RobloxProcess
{
    uint32_t pid = 0;
    std::wstring windowTitle;
    std::wstring exePath;
    std::wstring versionHash;
};

struct InjectResult
{
    bool ok = false;
    bool moduleLoaded = false;
    uintptr_t moduleBase = 0;
    DWORD loadThreadExit = 0;
    DWORD attachThreadExit = 0;
    std::string error;
};

using ProgressFn = std::function<void(const std::string&)>;

bool IsProcessElevated();
std::vector<RobloxProcess> EnumerateRobloxProcesses();



bool ParseExportRva(const std::wstring& dllPath, const char* exportName, uint32_t& outRva, std::string& error);



InjectResult InjectModule(uint32_t pid, const std::wstring& dllPath, const ProgressFn& progress);
