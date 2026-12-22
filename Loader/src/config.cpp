#include "config.hpp"

#include <Windows.h>

#include <filesystem>
#include <vector>

namespace
{
constexpr wchar_t kSection[] = L"loader";
constexpr int kMinWidth = 860;
constexpr int kMinHeight = 560;
constexpr int kMcpPortMin = 3000;
constexpr int kMcpPortMax = 9000;

std::wstring ReadString(const wchar_t* key, const std::wstring& fallback = {})
{
    wchar_t buffer[2048]{};
    GetPrivateProfileStringW(kSection, key, fallback.c_str(), buffer, static_cast<DWORD>(std::size(buffer)),
                             ConfigFilePath().c_str());
    return buffer;
}

std::wstring ReadLongString(const wchar_t* key, const std::wstring& fallback = {})
{
    std::wstring path = ConfigFilePath();
    // Accounts persist as a single escaped field; read with a larger ceiling
    // than the fixed INI buffer so a long local profile list is not truncated.
    std::vector<wchar_t> buffer(16384);
    GetPrivateProfileStringW(kSection, key, fallback.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()), path.c_str());
    return std::wstring(buffer.data());
}

std::wstring AppDataPath()
{
    wchar_t appData[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    std::filesystem::path base;
    if (len > 0 && len < MAX_PATH)
        base = std::filesystem::path(appData) / L"Aurion";
    else
        base = std::filesystem::path(L"Aurion");
    return base.wstring();
}
} // namespace

std::wstring ConfigFilePath()
{
    wchar_t localAppData[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    std::filesystem::path base;
    if (len > 0 && len < MAX_PATH)
        base = std::filesystem::path(localAppData) / L"Aurion";
    else
        base = std::filesystem::path(L"Aurion");
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    return (base / L"loader.ini").wstring();
}

LoaderConfig LoadConfig()
{
    LoaderConfig config;
    config.lastScriptPath = ReadString(L"last_script");
    config.discordClientId = ReadString(L"discord_client_id");
    config.autoScroll = GetPrivateProfileIntW(kSection, L"auto_scroll", 1, ConfigFilePath().c_str()) != 0;
    config.hasWindowRect = GetPrivateProfileIntW(kSection, L"has_window_rect", 0, ConfigFilePath().c_str()) != 0;
    config.windowX = GetPrivateProfileIntW(kSection, L"window_x", 0, ConfigFilePath().c_str());
    config.windowY = GetPrivateProfileIntW(kSection, L"window_y", 0, ConfigFilePath().c_str());
    config.windowW = GetPrivateProfileIntW(kSection, L"window_w", 1000, ConfigFilePath().c_str());
    config.windowH = GetPrivateProfileIntW(kSection, L"window_h", 650, ConfigFilePath().c_str());
    config.mcpEnabled = GetPrivateProfileIntW(kSection, L"mcp_enabled", 0, ConfigFilePath().c_str()) != 0;
    config.mcpPort = GetPrivateProfileIntW(kSection, L"mcp_port", 8765, ConfigFilePath().c_str());
    if (config.mcpPort < kMcpPortMin)
        config.mcpPort = kMcpPortMin;
    if (config.mcpPort > kMcpPortMax)
        config.mcpPort = kMcpPortMax;
    config.mcpReadOnly = GetPrivateProfileIntW(kSection, L"mcp_read_only", 1, ConfigFilePath().c_str()) != 0;
    config.mcpBind = GetPrivateProfileIntW(kSection, L"mcp_bind", 0, ConfigFilePath().c_str());
    if (config.mcpBind < 0 || config.mcpBind > 1)
        config.mcpBind = 0;
    if (config.windowW < kMinWidth)
        config.windowW = kMinWidth;
    if (config.windowH < kMinHeight)
        config.windowH = kMinHeight;
    config.themeName = ReadString(L"theme", L"Aurion V1");
    if (config.themeName.empty())
        config.themeName = L"Aurion V1";
    config.accounts = ReadLongString(L"accounts");
    config.activeAccount = ReadString(L"active_account");
    config.multiInstance = GetPrivateProfileIntW(kSection, L"multi_instance", 0, ConfigFilePath().c_str()) != 0;
    config.language = GetPrivateProfileIntW(kSection, L"language", 0, ConfigFilePath().c_str());
    if (config.language < 0 || config.language > 5)
        config.language = 0;
    config.langAuto = GetPrivateProfileIntW(kSection, L"lang_auto", 0, ConfigFilePath().c_str()) != 0;
    config.settings = ReadLongString(L"settings");
    return config;
}

void SaveConfig(const LoaderConfig& config)
{
    const std::wstring path = ConfigFilePath();
    WritePrivateProfileStringW(kSection, L"last_script", config.lastScriptPath.c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"discord_client_id", config.discordClientId.c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"auto_scroll", config.autoScroll ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(kSection, L"has_window_rect", config.hasWindowRect ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(kSection, L"window_x", std::to_wstring(config.windowX).c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"window_y", std::to_wstring(config.windowY).c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"window_w", std::to_wstring(config.windowW).c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"window_h", std::to_wstring(config.windowH).c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"mcp_enabled", config.mcpEnabled ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(kSection, L"mcp_port", std::to_wstring(config.mcpPort).c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"mcp_read_only", config.mcpReadOnly ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(kSection, L"mcp_bind", std::to_wstring(config.mcpBind).c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"theme", config.themeName.c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"accounts", config.accounts.c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"active_account", config.activeAccount.c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"multi_instance", config.multiInstance ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(kSection, L"language", std::to_wstring(config.language).c_str(), path.c_str());
    WritePrivateProfileStringW(kSection, L"lang_auto", config.langAuto ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(kSection, L"settings", config.settings.c_str(), path.c_str());
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, path.c_str()); // flush INI cache
}

std::wstring McpMarkerPath()
{
    const std::wstring dir = AppDataPath();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + L"\\mcp.on";
}

void SetMcpMarker(bool enabled)
{
    const std::wstring path = McpMarkerPath();
    if (!enabled)
    {
        DeleteFileW(path.c_str());
        return;
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
}
