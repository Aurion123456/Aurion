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
    // Compact id=value;... snapshot of Settings toggles/sliders so every
    // preference survives a restart without one INI key per row.
    std::wstring settings;
};

// %LOCALAPPDATA%\Aurion\loader.ini - same folder as the module's port token
// and instance registry so the loader never writes next to Module.dll.
std::wstring ConfigFilePath();
LoaderConfig LoadConfig();
void SaveConfig(const LoaderConfig& config);

// %APPDATA%\Aurion\mcp.on is the module-side MCP gate. The loader owns the
// marker so the MCP setting survives reloads and takes effect on the next
// watcher poll.
std::wstring McpMarkerPath();
void SetMcpMarker(bool enabled);
