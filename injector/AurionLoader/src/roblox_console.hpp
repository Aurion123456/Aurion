#pragma once

#include "log.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

// Mirrors the Roblox developer console (F9) into the Loader terminal.
//
// Every print/warn/error the Roblox client shows in its console is appended to
// %LOCALAPPDATA%\Roblox\logs\<version>_<timestamp>_Player_<id>_last.log as an
// [FLog::CreatorOutput], [FLog::CreatorWarning] or [FLog::CreatorError]
// record. Stack traces follow an error record as untimestamped continuation
// lines. The tailer follows each live player log from its current end (or
// from byte 0 when the session starts after the loader), keeps a per-file byte
// offset and reassembles multi-line records before handing them to LogSink.
class RobloxConsoleTailer
{
  public:
    RobloxConsoleTailer();
    explicit RobloxConsoleTailer(std::wstring logs_directory);

    // Reads bytes appended since the previous call and emits complete console
    // records into sink. Returns true when at least one entry was added. The
    // first call only snapshots the end of logs that already exist, so history
    // from previous sessions is not replayed.
    bool Poll(LogSink& sink);
    void Reset();

    const std::wstring& Directory() const { return directory_; }

  private:
    struct PendingEntry
    {
        bool active = false;
        LogLevel level = LogLevel::Info;
        std::string text;
        uint64_t lastAppendTick = 0;
    };

    struct FileState
    {
        uint64_t offset = 0;
        std::string partial;
        PendingEntry pending;
    };

    std::wstring directory_;
    std::unordered_map<std::wstring, FileState> files_;
    bool primed_ = false;

    bool FlushPending(FileState& file, LogSink& sink);
    void FeedLine(FileState& file, std::string line, LogSink& sink, uint64_t now, bool& emitted);
};
