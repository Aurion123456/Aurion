// Aurion V1 Launcher / installer.
// Copies the loader payload files beside this executable into
// %LOCALAPPDATA%\Aurion (or AURION_INSTALL_DIR), seeds the full folder layout
// without overwriting user data, writes install.json, and starts the
// installed AurionLoader.exe. Pass --install-only to skip the launch.
#include "install_layout.hpp"

#include <Windows.h>
#include <shellapi.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
constexpr const wchar_t* kProductVersion = L"1.0.8";
constexpr const wchar_t* kRequiredFiles[] = { L"AurionLoader.exe" };
constexpr const wchar_t* kPayloadFiles[] = { L"AurionLoader.exe", L"AurionLauncher.exe", L"Module.dll", L"decompiler.exe", L"Tovek-LICENSE.txt" };

std::wstring ModuleDirectory()
{
    wchar_t buffer[32768]{};
    const DWORD len = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (len == 0 || len >= std::size(buffer))
        return {};
    return std::filesystem::path(std::wstring(buffer, len)).parent_path().wstring();
}

bool FilesAreSame(const std::filesystem::path& a, const std::filesystem::path& b)
{
    std::error_code ec;
    if (std::filesystem::equivalent(a, b, ec))
        return true;
    return _wcsicmp(a.lexically_normal().c_str(), b.lexically_normal().c_str()) == 0;
}

// Copy file over destination through a temp name so a partially written exe
// never replaces a good install if the source disappears mid-copy.
bool InstallFile(const std::filesystem::path& source, const std::filesystem::path& dest, std::wstring& error)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source, ec))
        return false;
    if (FilesAreSame(source, dest))
        return true;
    std::filesystem::create_directories(dest.parent_path(), ec);
    if (ec)
    {
        error = L"Could not create " + dest.parent_path().wstring() + L" (" + std::to_wstring(ec.value()) + L").";
        return false;
    }
    const std::filesystem::path temp = dest.wstring() + L".new";
    std::filesystem::remove(temp, ec);
    if (!CopyFileW(source.c_str(), temp.c_str(), FALSE))
    {
        error = L"Could not copy " + source.filename().wstring() + L" (" + std::to_wstring(GetLastError()) +
                L"). Close Aurion V1 if it is running and try again.";
        return false;
    }
    if (!MoveFileExW(temp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD moveError = GetLastError();
        std::filesystem::remove(temp, ec);
        error = L"Could not replace " + dest.filename().wstring() + L" (" + std::to_wstring(moveError) +
                L"). Close Aurion V1 if it is running and try again.";
        return false;
    }
    return true;
}

std::string Utf8(const std::wstring& value)
{
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::string JsonEscape(const std::wstring& value)
{
    const std::string input = Utf8(value);
    std::string out;
    out.reserve(input.size() + 8);
    for (char ch : input)
    {
        switch (ch)
        {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

std::wstring UtcTimestamp()
{
    SYSTEMTIME st{};
    GetSystemTime(&st);
    wchar_t buffer[32]{};
    swprintf_s(buffer, L"%04u-%02u-%02uT%02u:%02u:%02uZ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buffer;
}

bool WriteInstallMetadata(const std::filesystem::path& root, const std::filesystem::path& sourceDir, std::wstring& error)
{
    const std::filesystem::path metaPath = root / L"install.json";
    const std::wstring temp = metaPath.wstring() + L".new";
    std::ofstream out(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
    if (!out)
    {
        error = L"Could not write install metadata to " + metaPath.wstring() + L".";
        return false;
    }
    out << "{\n";
    out << "  \"product\": \"Aurion V1\",\n";
    out << "  \"version\": \"" << JsonEscape(kProductVersion) << "\",\n";
    out << "  \"launcher\": \"AurionLauncher.exe\",\n";
    out << "  \"loader\": \"AurionLoader.exe\",\n";
    out << "  \"installedAt\": \"" << JsonEscape(UtcTimestamp()) << "\",\n";
    out << "  \"source\": \"" << JsonEscape(sourceDir.wstring()) << "\"\n";
    out << "}\n";
    out.close();
    if (!out)
    {
        error = L"Could not finish writing " + metaPath.wstring() + L".";
        return false;
    }
    if (!MoveFileExW(std::filesystem::path(temp).c_str(), metaPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        error = L"Could not store " + metaPath.wstring() + L" (" + std::to_wstring(GetLastError()) + L").";
        return false;
    }
    return true;
}

void ShowError(const std::wstring& message)
{
    MessageBoxW(nullptr, message.c_str(), L"Aurion V1 Launcher", MB_OK | MB_ICONERROR);
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    bool launchAfterInstall = true;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i)
    {
        if (_wcsicmp(argv[i], L"--install-only") == 0 || _wcsicmp(argv[i], L"--no-launch") == 0)
            launchAfterInstall = false;
    }
    if (argv) LocalFree(argv);

    const std::wstring sourceDir = ModuleDirectory();
    if (sourceDir.empty())
    {
        ShowError(L"Could not determine the launcher folder.");
        return 1;
    }

    std::wstring error;
    // Seed legacy user files before defaults are written so a portable
    // custom.css / theme is kept; EnsureLayout only fills in what is missing.
    AurionInstall::MigrateLegacy(sourceDir);
    if (!AurionInstall::EnsureLayout(&error))
    {
        ShowError(L"Could not create the Aurion install folders.\n\n" + error);
        return 2;
    }

    const std::filesystem::path installRoot(AurionInstall::RootDirectory());
    const std::filesystem::path source(sourceDir);

    for (const wchar_t* fileName : kPayloadFiles)
    {
        const std::filesystem::path from = source / fileName;
        const std::filesystem::path to = installRoot / fileName;
        std::error_code ec;
        const bool sourceExists = std::filesystem::is_regular_file(from, ec);
        const bool isRequired = std::wstring(fileName) == kRequiredFiles[0];
        if (!sourceExists)
        {
            // Optional payloads can already live in the install directory.
            if (isRequired || !std::filesystem::is_regular_file(to, ec))
            {
                error = std::wstring(L"Missing ") + fileName + L" next to " + source.filename().wstring() +
                        L". Extract the full Aurion archive before running the launcher.";
                ShowError(error);
                return 3;
            }
            continue;
        }
        if (!InstallFile(from, to, error))
        {
            ShowError(error);
            return 4;
        }
    }

    if (!WriteInstallMetadata(installRoot, source, error))
    {
        ShowError(error);
        return 5;
    }

    if (!launchAfterInstall)
        return 0;

    const std::wstring loaderPath = AurionInstall::LoaderExePath();
    const HINSTANCE launched = ShellExecuteW(nullptr, L"open", loaderPath.c_str(), nullptr,
                                             installRoot.wstring().c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(launched) <= 32)
    {
        ShowError(L"AurionLoader.exe was installed to " + installRoot.wstring() +
                  L" but could not be started (error " +
                  std::to_wstring(reinterpret_cast<INT_PTR>(launched)) + L").");
        return 6;
    }
    return 0;
}
