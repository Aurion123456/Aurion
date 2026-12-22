#include "install_layout.hpp"

#include <Windows.h>

#include <algorithm>
#include <filesystem>

namespace AurionInstall
{
namespace
{
constexpr wchar_t kExampleScript[] =
    L"-- Example script installed by Aurion V1\n"
    L"print(\"Hello from Aurion V1!\")\n";
constexpr wchar_t kExampleAutoExecute[] =
    L"-- Put scripts here that should run when Roblox starts.\n";
constexpr wchar_t kDefaultCss[] =
    L"/* Aurion V1 custom stylesheet. Enable it under Settings > Custom CSS. */\n";

std::wstring EnvironmentPath(const wchar_t* name)
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(name, buffer, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};
    return std::wstring(buffer, len);
}

bool WriteFileIfMissing(const std::filesystem::path& path, const wchar_t* contents, std::wstring* error)
{
    std::error_code ec;
    if (std::filesystem::exists(path, ec))
        return true;
    std::filesystem::path parent = path.parent_path();
    if (!parent.empty())
    {
        std::filesystem::create_directories(parent, ec);
        if (ec)
        {
            if (error) *error = L"Create directory failed: " + parent.wstring() + L" (" + std::to_wstring(ec.value()) + L")";
            return false;
        }
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        if (error) *error = L"Write file failed: " + path.wstring() + L" (" + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    const wchar_t* p = contents;
    size_t remaining = wcslen(contents) * sizeof(wchar_t);
    // Emit UTF-8 so the module and notepad both read the sample as plain text.
    std::string utf8;
    while (*p)
    {
        wchar_t ch = *p++;
        if (ch < 0x80) utf8.push_back(static_cast<char>(ch));
        else
        {
            utf8.push_back(static_cast<char>(0xC0 | ((ch >> 6) & 0x1F)));
            utf8.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        }
    }
    DWORD written = 0;
    BOOL ok = utf8.empty() || WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    CloseHandle(file);
    (void)remaining;
    if (!ok)
    {
        if (error) *error = L"Write file failed: " + path.wstring();
        return false;
    }
    return true;
}

bool EnsureDirectory(const std::filesystem::path& path, std::wstring* error)
{
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (ec)
    {
        if (error) *error = L"Create directory failed: " + path.wstring() + L" (" + std::to_wstring(ec.value()) + L")";
        return false;
    }
    return true;
}

void CopyIfMissing(const std::filesystem::path& from, const std::filesystem::path& to)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(from, ec))
        return;
    if (std::filesystem::exists(to, ec))
        return;
    std::filesystem::create_directories(to.parent_path(), ec);
    std::filesystem::copy_file(from, to, std::filesystem::copy_options::skip_existing, ec);
}
} // namespace

std::wstring RootDirectory()
{
    const std::wstring overrideDir = EnvironmentPath(L"AURION_INSTALL_DIR");
    if (!overrideDir.empty())
        return overrideDir;
    const std::wstring local = EnvironmentPath(L"LOCALAPPDATA");
    if (!local.empty())
        return (std::filesystem::path(local) / L"Aurion").wstring();
    wchar_t exePath[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path dir = len > 0 ? std::filesystem::path(exePath).parent_path() : std::filesystem::path(L".");
    return (dir / L"Aurion").wstring();
}

std::wstring LoaderExePath() { return (std::filesystem::path(RootDirectory()) / L"AurionLoader.exe").wstring(); }
std::wstring ModulePath() { return (std::filesystem::path(RootDirectory()) / L"Module.dll").wstring(); }
std::wstring DecompilerPath() { return (std::filesystem::path(RootDirectory()) / L"decompiler.exe").wstring(); }
std::wstring WorkspaceDirectory() { return (std::filesystem::path(RootDirectory()) / L"workspace").wstring(); }
std::wstring AutoExecuteDirectory() { return (std::filesystem::path(RootDirectory()) / L"autoexecute").wstring(); }
std::wstring ScriptDirectory() { return (std::filesystem::path(RootDirectory()) / L"script").wstring(); }
std::wstring LibraryDirectory() { return (std::filesystem::path(RootDirectory()) / L"library").wstring(); }
std::wstring ThemesDirectory() { return (std::filesystem::path(RootDirectory()) / L"themes").wstring(); }
std::wstring LogsDirectory() { return (std::filesystem::path(RootDirectory()) / L"logs").wstring(); }
std::wstring PayloadsDirectory() { return (std::filesystem::path(RootDirectory()) / L"payloads").wstring(); }
std::wstring CustomCssPath() { return (std::filesystem::path(RootDirectory()) / L"custom.css").wstring(); }

bool EnsureLayout(std::wstring* error)
{
    const std::filesystem::path root(RootDirectory());
    if (!EnsureDirectory(root, error)) return false;
    for (const wchar_t* name : { L"workspace", L"autoexecute", L"script", L"library", L"themes", L"logs", L"payloads" })
    {
        if (!EnsureDirectory(root / name, error)) return false;
    }
    if (!WriteFileIfMissing(root / L"script" / L"example.lua", kExampleScript, error)) return false;
    if (!WriteFileIfMissing(root / L"autoexecute" / L"welcome.lua", kExampleAutoExecute, error)) return false;
    if (!WriteFileIfMissing(root / L"custom.css", kDefaultCss, error)) return false;
    return true;
}

void MigrateLegacy(const std::wstring& legacyExeDir)
{
    if (legacyExeDir.empty()) return;
    const std::filesystem::path legacy(legacyExeDir);
    const std::filesystem::path root(RootDirectory());
    std::error_code ec;
    if (std::filesystem::equivalent(legacy, root, ec)) return;
    CopyIfMissing(legacy / L"workspace" / L"tabs.json", root / L"workspace" / L"tabs.json");
    CopyIfMissing(legacy / L"custom.css", root / L"custom.css");
    if (std::filesystem::is_directory(legacy / L"themes", ec))
    {
        for (const auto& entry : std::filesystem::directory_iterator(legacy / L"themes", ec))
        {
            if (ec) break;
            if (!entry.is_regular_file()) continue;
            CopyIfMissing(entry.path(), root / L"themes" / entry.path().filename());
        }
    }
}

std::vector<std::wstring> ListLuaFiles(const std::wstring& directory, size_t limit)
{
    std::vector<std::wstring> files;
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) return files;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec))
    {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        std::wstring ext = entry.path().extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
        if (ext == L".lua" || ext == L".txt") files.push_back(entry.path().wstring());
    }
    std::sort(files.begin(), files.end(), [](const std::wstring& a, const std::wstring& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });
    if (files.size() > limit) files.resize(limit);
    return files;
}
} // namespace AurionInstall
