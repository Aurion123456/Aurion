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
    bool mcpEnabled = false;
    int mcpPort = 8765;
    bool mcpReadOnly = true;
    int mcpBind = 0;
    std::wstring themeName = L"Aurion V1";
    std::wstring accounts;
    std::wstring activeAccount;
    bool multiInstance = false;
    int language = 0;
    bool langAuto = false;


    std::wstring settings;
};



std::wstring ConfigFilePath();
LoaderConfig LoadConfig();
void SaveConfig(const LoaderConfig& config);




std::wstring McpMarkerPath();
void SetMcpMarker(bool enabled);
