#include "script_io.hpp"

#include "text_util.hpp"

#include <CommDlg.h>

#include <algorithm>
#include <array>

namespace
{
constexpr size_t kMaxScriptReadBytes = 64u * 1024u * 1024u;

const wchar_t* FilterFor(FileKind kind)
{
    if (kind == FileKind::Dll)
        return L"Module library (*.dll)\0*.dll\0All files (*.*)\0*.*\0\0";
    return L"Luau scripts (*.lua;*.luau)\0*.lua;*.luau\0Lua scripts (*.lua)\0*.lua\0All files (*.*)\0*.*\0\0";
}

const wchar_t* ExtensionFor(FileKind kind)
{
    return kind == FileKind::Dll ? L"dll" : L"lua";
}
} // namespace

bool PickOpenFile(HWND owner, FileKind kind, std::wstring& path)
{
    std::array<wchar_t, 4096> buffer{};
    if (!path.empty() && path.size() < buffer.size())
        std::copy(path.begin(), path.end(), buffer.begin());

    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = FilterFor(kind);
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.lpstrTitle = kind == FileKind::Dll ? L"Select Module.dll" : L"Open script";
    dialog.lpstrDefExt = ExtensionFor(kind);
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (GetOpenFileNameW(&dialog) != TRUE)
        return false;
    path = buffer.data();
    return true;
}

bool PickSaveFile(HWND owner, FileKind kind, std::wstring& path, const std::wstring& suggested_name)
{
    std::array<wchar_t, 4096> buffer{};
    const std::wstring& initial = path.empty() ? suggested_name : path;
    if (!initial.empty() && initial.size() < buffer.size())
        std::copy(initial.begin(), initial.end(), buffer.begin());

    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = FilterFor(kind);
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.lpstrTitle = L"Save script as";
    dialog.lpstrDefExt = ExtensionFor(kind);
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_OVERWRITEPROMPT;
    if (GetSaveFileNameW(&dialog) != TRUE)
        return false;
    path = buffer.data();
    return true;
}

bool ReadTextFileUtf8(const std::wstring& path, std::string& out, std::string& error)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        error = "cannot open file: " + Win32ErrorText(GetLastError());
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size))
    {
        error = "cannot size file: " + Win32ErrorText(GetLastError());
        CloseHandle(file);
        return false;
    }
    if (size.QuadPart < 0 || static_cast<uint64_t>(size.QuadPart) > kMaxScriptReadBytes)
    {
        error = "file is larger than 64 MB";
        CloseHandle(file);
        return false;
    }
    std::string content(static_cast<size_t>(size.QuadPart), '\0');
    size_t total = 0;
    while (total < content.size())
    {
        DWORD read = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(content.size() - total, 1u << 20));
        if (!ReadFile(file, content.data() + total, chunk, &read, nullptr) || read == 0)
        {
            error = "cannot read file: " + Win32ErrorText(GetLastError());
            CloseHandle(file);
            return false;
        }
        total += read;
    }
    CloseHandle(file);

    if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB && static_cast<unsigned char>(content[2]) == 0xBF)
        content.erase(0, 3);
    out = std::move(content);
    return true;
}

bool WriteTextFileUtf8(const std::wstring& path, const std::string& text, std::string& error)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        error = "cannot create file: " + Win32ErrorText(GetLastError());
        return false;
    }
    size_t written_total = 0;
    while (written_total < text.size())
    {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(text.size() - written_total, 1u << 20));
        if (!WriteFile(file, text.data() + written_total, chunk, &written, nullptr) || written == 0)
        {
            error = "cannot write file: " + Win32ErrorText(GetLastError());
            CloseHandle(file);
            return false;
        }
        written_total += written;
    }
    CloseHandle(file);
    return true;
}
