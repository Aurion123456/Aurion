#include "log.hpp"

#include <Windows.h>

#include <cstdio>

namespace
{
std::string LocalTimestamp()
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buffer[32]{};
    snprintf(buffer, sizeof(buffer), "%02u:%02u:%02u.%03u", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buffer;
}

const char* LevelTag(LogLevel level)
{
    switch (level)
    {
        case LogLevel::Success:
            return "OK";
        case LogLevel::Warn:
            return "WARN";
        case LogLevel::Error:
            return "ERROR";
        case LogLevel::Info:
        default:
            return "INFO";
    }
}

// Persistent loader log so a remote user can send the exact OUTPUT lines
// (failed dependency, inject error, auto-download result) without screenshots.
void AppendFileLog(LogLevel level, const std::string& text)
{
    wchar_t localAppData[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return;
    const std::wstring directory = std::wstring(localAppData, len) + L"\\Aurion";
    CreateDirectoryW(directory.c_str(), nullptr);
    const std::wstring path = directory + L"\\loader.log";

    constexpr uint64_t kMaxLogBytes = 1024u * 1024u;
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes))
    {
        const uint64_t size = (static_cast<uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
        if (size > kMaxLogBytes)
            DeleteFileW(path.c_str());
    }

    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char prefix[64]{};
    snprintf(prefix, sizeof(prefix), "%04u-%02u-%02u %02u:%02u:%02u.%03u [%s] ", st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, LevelTag(level));
    std::string line = prefix;
    line += text;
    line += "\r\n";
    DWORD written = 0;
    WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(file);
}
} // namespace

void LogSink::add(LogLevel level, const std::string& text)
{
    AppendFileLog(level, text);
    LogEntry entry{level, LocalTimestamp(), text};
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.push_back(std::move(entry));
    if (entries_.size() > kMaxEntries)
        entries_.erase(entries_.begin(), entries_.begin() + static_cast<ptrdiff_t>(entries_.size() - kMaxEntries));
    ++revision_;
}

void LogSink::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    ++revision_;
}

std::vector<LogEntry> LogSink::snapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_;
}

size_t LogSink::revision() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}
