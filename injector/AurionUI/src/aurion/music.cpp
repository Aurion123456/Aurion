#include "music.hpp"
#include "install_layout.hpp"

#include <Windows.h>
#include <mmsystem.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>

namespace AurionMusic
{
namespace
{
constexpr int kSampleRate = 22050;
constexpr int kSeconds = 4;
constexpr DWORD kAlias = 0; // alias is aurionbg
constexpr const wchar_t* kAliasName = L"aurionbg";

bool g_open = false;
bool g_playing = false;
int g_volume = 45;
bool g_enabled = false;
bool g_muteWhenUnfocused = true;
bool g_foreground = true;
bool g_hasApplied = false;
bool g_lastEnabled = false;
int g_lastVolume = -1;
bool g_lastMute = true;
bool g_lastFocused = true;

std::wstring AmbiencePath()
{
    return (std::filesystem::path(AurionInstall::ThemesDirectory()) / L"ambient.wav").wstring();
}

void WriteLe16(std::string& out, uint16_t value)
{
    out.push_back(static_cast<char>(value & 0xFF));
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
}

void WriteLe32(std::string& out, uint32_t value)
{
    out.push_back(static_cast<char>(value & 0xFF));
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
    out.push_back(static_cast<char>((value >> 16) & 0xFF));
    out.push_back(static_cast<char>((value >> 24) & 0xFF));
}

// Seamless loop: every partial completes an integer number of cycles across
// four seconds, and the slow envelope has one full period over the same span.
bool EnsureAmbienceFile()
{
    const std::filesystem::path path(AmbiencePath());
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec))
        return true;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
        return false;

    const int frames = kSampleRate * kSeconds;
    const uint32_t dataBytes = static_cast<uint32_t>(frames * 2);
    std::string wav;
    wav.reserve(44 + dataBytes);
    wav += "RIFF";
    WriteLe32(wav, 36 + dataBytes);
    wav += "WAVEfmt ";
    WriteLe32(wav, 16);
    WriteLe16(wav, 1); // PCM
    WriteLe16(wav, 1); // mono
    WriteLe32(wav, kSampleRate);
    WriteLe32(wav, kSampleRate * 2);
    WriteLe16(wav, 2);
    WriteLe16(wav, 16);
    wav += "data";
    WriteLe32(wav, dataBytes);

    constexpr double twoPi = 6.28318530717958647692;
    for (int i = 0; i < frames; ++i)
    {
        const double t = static_cast<double>(i) / static_cast<double>(kSampleRate);
        const double env = 0.55 + 0.45 * std::sin(twoPi * 0.25 * t - 1.2);
        double sample = 0.0;
        sample += 0.50 * std::sin(twoPi * 220.0 * t);   // 880 cycles
        sample += 0.32 * std::sin(twoPi * 277.0 * t);   // 1108 cycles
        sample += 0.22 * std::sin(twoPi * 330.0 * t);   // 1320 cycles
        sample += 0.14 * std::sin(twoPi * 440.0 * t);   // detuned shimmer
        sample *= 0.085 * env;
        const int value = static_cast<int>(std::lround(sample * 32767.0));
        const uint16_t pcm = static_cast<uint16_t>(value < 0 ? value + 65536 : value);
        WriteLe16(wav, pcm);
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, wav.data(), static_cast<DWORD>(wav.size()), &written, nullptr) &&
                    written == static_cast<DWORD>(wav.size());
    CloseHandle(file);
    return ok != FALSE;
}

void SendMci(const std::wstring& command)
{
    mciSendStringW(command.c_str(), nullptr, 0, nullptr);
}

void CloseAlias()
{
    if (!g_open) return;
    SendMci(std::wstring(L"stop ") + kAliasName);
    SendMci(std::wstring(L"close ") + kAliasName);
    g_open = false;
    g_playing = false;
    (void)kAlias;
}

void ApplyVolume()
{
    if (!g_open) return;
    const int clamped = g_volume < 0 ? 0 : (g_volume > 100 ? 100 : g_volume);
    SendMci(std::wstring(L"setaudio ") + kAliasName + L" volume to " + std::to_wstring(clamped * 10));
}

bool OpenAlias()
{
    if (g_open) return true;
    if (!EnsureAmbienceFile()) return false;
    const std::wstring path = AmbiencePath();
    const std::wstring openCmd = std::wstring(L"open \"") + path + L"\" type waveaudio alias " + kAliasName;
    wchar_t error[128]{};
    const MCIERROR rc = mciSendStringW(openCmd.c_str(), error, 128, nullptr);
    if (rc != 0) return false;
    g_open = true;
    ApplyVolume();
    return true;
}
} // namespace

void Refresh(bool enabled, int volume, bool muteWhenUnfocused, bool windowFocused)
{
    if (g_hasApplied && enabled == g_lastEnabled && volume == g_lastVolume &&
        muteWhenUnfocused == g_lastMute && windowFocused == g_lastFocused)
        return;
    g_enabled = enabled;
    g_volume = volume;
    g_muteWhenUnfocused = muteWhenUnfocused;
    g_foreground = windowFocused;

    if (!enabled)
    {
        CloseAlias();
        g_hasApplied = true;
        g_lastEnabled = enabled;
        g_lastVolume = volume;
        g_lastMute = muteWhenUnfocused;
        g_lastFocused = windowFocused;
        return;
    }
    const bool shouldPlay = !muteWhenUnfocused || windowFocused;
    if (!shouldPlay)
    {
        if (g_playing)
        {
            SendMci(std::wstring(L"pause ") + kAliasName);
            g_playing = false;
        }
        return;
    }
    if (!OpenAlias())
        return;
    ApplyVolume();
    if (!g_playing)
    {
        const MCIERROR rc = mciSendStringW((std::wstring(L"play ") + kAliasName + L" from 0 repeat").c_str(), nullptr, 0, nullptr);
        if (rc == 0) g_playing = true;
    }
    g_hasApplied = true;
    g_lastEnabled = enabled;
    g_lastVolume = volume;
    g_lastMute = muteWhenUnfocused;
    g_lastFocused = windowFocused;
}

void Shutdown()
{
    CloseAlias();
    g_enabled = false;
    g_hasApplied = false;
}
} // namespace AurionMusic
