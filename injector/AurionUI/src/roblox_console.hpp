#pragma once

#include "log.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>










class RobloxConsoleTailer
{
  public:
    RobloxConsoleTailer();
    explicit RobloxConsoleTailer(std::wstring logs_directory);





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
