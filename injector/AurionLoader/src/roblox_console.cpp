#include "roblox_console.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
// A CreatorError record is only closed by the next timestamped log line. The
// idle window flushes a record whose stack block (if any) has finished
// arriving without waiting for unrelated engine traffic.
constexpr uint64_t kPendingFlushMs = 350;
constexpr size_t kMaxPartialBytes = 64u * 1024u;
constexpr size_t kMaxPendingChars = 8u * 1024u;
constexpr size_t kMaxReadBytesPerPoll = 512u * 1024u;
constexpr size_t kMaxTrackedFiles = 32;

std::wstring DefaultLogsDirectory()
{
    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (length > 0 && length < MAX_PATH)
        return (std::filesystem::path(std::wstring(localAppData, length)) / L"Roblox" / L"logs").wstring();
    return {};
}

bool IsPlayerLogName(const std::wstring& name)
{
    if (name.find(L"_Player_") == std::wstring::npos)
        return false;
    if (name.find(L"CrashHandler") != std::wstring::npos)
        return false;
    constexpr wchar_t kSuffix[] = L"_last.log";
    constexpr size_t kSuffixLength = 9;
    return name.size() >= kSuffixLength &&
           name.compare(name.size() - kSuffixLength, kSuffixLength, kSuffix) == 0;
}

bool IsAsciiDigit(char c)
{
    return std::isdigit(static_cast<unsigned char>(c)) != 0;
}

// Log records start with "YYYY-MM-DDTHH:MM:SS"; continuation lines (stack
// frames) start with whitespace.
bool IsRecordStart(const std::string& line)
{
    if (line.size() < 20)
        return false;
    return IsAsciiDigit(line[0]) && IsAsciiDigit(line[1]) && IsAsciiDigit(line[2]) && IsAsciiDigit(line[3]) &&
           line[4] == '-' && IsAsciiDigit(line[5]) && IsAsciiDigit(line[6]) && line[7] == '-' &&
           IsAsciiDigit(line[8]) && IsAsciiDigit(line[9]) && (line[10] == 'T' || line[10] == ' ') &&
           IsAsciiDigit(line[11]) && IsAsciiDigit(line[12]) && line[13] == ':';
}

bool MatchCreatorRecord(const std::string& line, LogLevel& level, std::string& text)
{
    struct Marker
    {
        const char* tag;
        LogLevel level;
    };
    static constexpr Marker kMarkers[] = {
        {"[FLog::CreatorOutput]", LogLevel::Info},
        {"[FLog::CreatorWarning]", LogLevel::Warn},
        {"[FLog::CreatorError]", LogLevel::Error},
    };
    for (const Marker& marker : kMarkers)
    {
        const size_t position = line.find(marker.tag);
        if (position == std::string::npos)
            continue;
        size_t start = position + std::char_traits<char>::length(marker.tag);
        if (start < line.size() && line[start] == ' ')
            ++start;
        level = marker.level;
        text = line.substr(start);
        // Roblox prefixes LogService levels inside the payload ("Warning: ",
        // "Error: ", "Info: "). The terminal already shows the level tag.
        if (level == LogLevel::Warn && text.rfind("Warning: ", 0) == 0)
            text.erase(0, 9);
        else if (level == LogLevel::Error && text.rfind("Error: ", 0) == 0)
            text.erase(0, 7);
        else if (level == LogLevel::Info && text.rfind("Info: ", 0) == 0)
            text.erase(0, 6);
        return true;
    }
    return false;
}

void StripCarriageReturn(std::string& line)
{
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
}

void StripUtf8Bom(std::string& line)
{
    if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
        static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF)
        line.erase(0, 3);
}
} // namespace

RobloxConsoleTailer::RobloxConsoleTailer() : RobloxConsoleTailer(DefaultLogsDirectory()) {}

RobloxConsoleTailer::RobloxConsoleTailer(std::wstring logs_directory) : directory_(std::move(logs_directory)) {}

void RobloxConsoleTailer::Reset()
{
    files_.clear();
    primed_ = false;
}

bool RobloxConsoleTailer::FlushPending(FileState& file, LogSink& sink)
{
    if (!file.pending.active)
        return false;
    const LogLevel level = file.pending.level;
    std::string text = std::move(file.pending.text);
    file.pending = PendingEntry{};
    // Trailing continuation whitespace/blank lines carry no information.
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '\t'))
        text.pop_back();
    if (text.empty())
        return false;
    sink.add(level, text);
    return true;
}

void RobloxConsoleTailer::FeedLine(FileState& file, std::string line, LogSink& sink, uint64_t now, bool& emitted)
{
    StripCarriageReturn(line);
    StripUtf8Bom(line);
    if (IsRecordStart(line))
    {
        // Any timestamped record closes the previous Creator record, whether
        // or not it is itself a Creator category.
        emitted |= FlushPending(file, sink);
        LogLevel level = LogLevel::Info;
        std::string text;
        if (!MatchCreatorRecord(line, level, text))
            return;
        file.pending.active = true;
        file.pending.level = level;
        file.pending.text = std::move(text);
        file.pending.lastAppendTick = now;
        return;
    }

    // Untimestamped line: stack frame / continuation of the open record.
    if (!file.pending.active || line.empty())
        return;
    if (file.pending.text.size() + 1 + line.size() > kMaxPendingChars)
        return;
    file.pending.text += '\n';
    file.pending.text += line;
    file.pending.lastAppendTick = now;
}

bool RobloxConsoleTailer::Poll(LogSink& sink)
{
    if (directory_.empty())
        return false;

    const uint64_t now = GetTickCount64();
    std::error_code ec;
    std::filesystem::directory_iterator iterator(std::filesystem::path(directory_), ec);
    if (ec)
        return false;
    const std::filesystem::directory_iterator end;

    std::vector<std::pair<std::wstring, std::wstring>> found;
    while (iterator != end && found.size() < kMaxTrackedFiles)
    {
        std::error_code entryError;
        if (iterator->is_regular_file(entryError))
        {
            const std::wstring name = iterator->path().filename().wstring();
            if (IsPlayerLogName(name))
                found.emplace_back(name, iterator->path().wstring());
        }
        iterator.increment(ec);
        if (ec)
            break;
    }
    // An incomplete directory scan must not prune live offsets.
    if (ec)
        return false;

    if (!primed_)
    {
        for (const auto& entry : found)
        {
            WIN32_FILE_ATTRIBUTE_DATA attributes{};
            if (!GetFileAttributesExW(entry.second.c_str(), GetFileExInfoStandard, &attributes))
                continue;
            FileState state;
            state.offset = (static_cast<uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
            files_[entry.first] = std::move(state);
        }
        primed_ = true;
        return false;
    }

    bool emitted = false;
    std::unordered_set<std::wstring> present;
    present.reserve(found.size());
    for (const auto& entry : found)
    {
        present.insert(entry.first);
        FileState& state = files_[entry.first]; // new session after priming: offset 0

        HANDLE handle = CreateFileW(entry.second.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            continue;

        LARGE_INTEGER size{};
        if (!GetFileSizeEx(handle, &size) || size.QuadPart < 0)
        {
            CloseHandle(handle);
            continue;
        }
        const uint64_t fileSize = static_cast<uint64_t>(size.QuadPart);
        if (fileSize < state.offset)
        {
            // The file was truncated or replaced under the same name.
            emitted |= FlushPending(state, sink);
            state.offset = 0;
            state.partial.clear();
        }

        if (fileSize > state.offset)
        {
            const uint64_t toRead = std::min<uint64_t>(fileSize - state.offset, kMaxReadBytesPerPoll);
            LARGE_INTEGER position{};
            position.QuadPart = static_cast<LONGLONG>(state.offset);
            std::string chunk(static_cast<size_t>(toRead), '\0');
            DWORD read = 0;
            const bool ok = SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) &&
                            ReadFile(handle, chunk.data(), static_cast<DWORD>(toRead), &read, nullptr) && read > 0;
            if (ok)
            {
                chunk.resize(read);
                state.offset += read;
                state.partial.append(chunk);
                size_t start = 0;
                while (true)
                {
                    const size_t newline = state.partial.find('\n', start);
                    if (newline == std::string::npos)
                        break;
                    std::string line = state.partial.substr(start, newline - start);
                    start = newline + 1;
                    FeedLine(state, std::move(line), sink, now, emitted);
                }
                state.partial.erase(0, start);
                if (state.partial.size() > kMaxPartialBytes)
                    state.partial.clear();
            }
        }
        CloseHandle(handle);
    }

    for (auto& entry : files_)
    {
        FileState& state = entry.second;
        if (state.pending.active && now - state.pending.lastAppendTick >= kPendingFlushMs)
            emitted |= FlushPending(state, sink);
    }

    for (auto it = files_.begin(); it != files_.end();)
    {
        if (present.count(it->first) == 0)
        {
            emitted |= FlushPending(it->second, sink);
            it = files_.erase(it);
        }
        else
        {
            ++it;
        }
    }
    return emitted;
}
