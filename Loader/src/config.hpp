#pragma once

#include <string>

struct LoaderConfig
{
    std::wstring lastScriptPath;
    std::wstring discordClientId;
    bool autoScroll = true;
    bool hasWindowRect = false;
    int windowX = 0;
    int windowY = 0;
    int windowW = 1000;
    int windowH = 650;
};

// %LOCALAPPDATA%\Aurion\loader.ini - same folder as the module's port token
// and instance registry so the loader never writes next to Module.dll.
std::wstring ConfigFilePath();
LoaderConfig LoadConfig();
void SaveConfig(const LoaderConfig& config);
