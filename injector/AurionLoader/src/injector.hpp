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
    std::wstring versionHash; // "version-43c2aca1168645f1" -> "43c2aca1168645f1"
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

// Reads the PE export directory straight from the DLL file on disk. Used before
// injection so a wrong or mismatched Module.dll never gets loaded remotely.
bool ParseExportRva(const std::wstring& dllPath, const char* exportName, uint32_t& outRva, std::string& error);

// LoadLibraryW into the target, locate the mapped image, call Aurion_emu_attach.
// `progress` receives one line per milestone and may be invoked from any thread.
InjectResult InjectModule(uint32_t pid, const std::wstring& dllPath, const ProgressFn& progress);
