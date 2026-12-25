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
// Persistent append handle: directory/env are resolved once at open and
// the 1MB rotation is driven by a bytes-written counter, instead of
// stat + open + close on every single line.
struct FileLogState
{
    std::mutex mutex;
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::wstring path;
    uint64_t bytesWritten = 0;
};

FileLogState& GetFileLogState()
{
    // Heap singleton: detached worker threads may still log during static
    // teardown, and a function-local static would be destroyed under them.
    static FileLogState* state = new FileLogState();
    return *state;
}

bool OpenFileLogLocked(FileLogState& state)
{
    wchar_t localAppData[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return false;

    const std::wstring directory = std::wstring(localAppData, len) + L"\\Aurion";
    CreateDirectoryW(directory.c_str(), nullptr);
    state.path = directory + L"\\loader.log";

    state.handle = CreateFileW(state.path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (state.handle == INVALID_HANDLE_VALUE)
        return false;

    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    state.bytesWritten = 0;
    if (GetFileAttributesExW(state.path.c_str(), GetFileExInfoStandard, &attributes))
        state.bytesWritten =
            (static_cast<uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
    return true;
}

void AppendFileLog(LogLevel level, const std::string& text)
{
    FileLogState& state = GetFileLogState();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.handle == INVALID_HANDLE_VALUE && !OpenFileLogLocked(state))
        return;

    constexpr uint64_t kMaxLogBytes = 1024u * 1024u;
    if (state.bytesWritten > kMaxLogBytes)
    {
        CloseHandle(state.handle);
        state.handle = INVALID_HANDLE_VALUE;
        DeleteFileW(state.path.c_str());
        state.bytesWritten = 0;
        if (!OpenFileLogLocked(state))
            return;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char prefix[64]{};
    snprintf(prefix, sizeof(prefix), "%04u-%02u-%02u %02u:%02u:%02u.%03u [%s] ", st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, LevelTag(level));
    std::string line = prefix;
    line += text;
    line += "\r\n";
    DWORD written = 0;
    if (WriteFile(state.handle, line.data(), static_cast<DWORD>(line.size()), &written, nullptr))
        state.bytesWritten += written;
}
} // namespace

void LogSink::add(LogLevel level, const std::string& text)
{
    AppendFileLog(level, text);
    LogEntry entry{level, LocalTimestamp(), text};
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.push_back(std::move(entry));
    while (entries_.size() > kMaxEntries)
        entries_.pop_front();
    ++revision_;
}

void LogSink::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    ++revision_;
}

std::shared_ptr<const std::vector<LogEntry>> LogSink::snapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!cached_ || cachedRevision_ != revision_)
    {
        auto copy = std::make_shared<std::vector<LogEntry>>();
        copy->reserve(entries_.size());
        for (const auto& entry : entries_)
            copy->push_back(entry);
        cached_ = std::move(copy);
        cachedRevision_ = revision_;
    }
    return cached_;
}

size_t LogSink::revision() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}
