#include "config.hpp"

#include <Windows.h>

#include <filesystem>

namespace
{
constexpr wchar_t kSection[] = L"loader";
constexpr int kMinWidth = 860;
constexpr int kMinHeight = 560;

std::wstring ReadString(const wchar_t* key, const std::wstring& fallback = {})
{
    wchar_t buffer[2048]{};
    GetPrivateProfileStringW(kSection, key, fallback.c_str(), buffer, static_cast<DWORD>(std::size(buffer)),
                             ConfigFilePath().c_str());
    return buffer;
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
    if (config.windowW < kMinWidth)
        config.windowW = kMinWidth;
    if (config.windowH < kMinHeight)
        config.windowH = kMinHeight;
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
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, path.c_str()); // flush INI cache
}
