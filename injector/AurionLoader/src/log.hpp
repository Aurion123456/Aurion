#pragma once

#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

enum class LogLevel
{
    Info,
    Success,
    Warn,
    Error,
};

struct LogEntry
{
    LogLevel level = LogLevel::Info;
    std::string time;
    std::string text;
};

// Thread-safe append-only ring for the output panel. Workers write through
// add(); the render thread polls revision() and takes a shared snapshot
// (rebuilt only when the revision moved, so polling never re-copies the
// whole ring per log line).
class LogSink
{
  public:
    void add(LogLevel level, const std::string& text);
    void clear();
    std::shared_ptr<const std::vector<LogEntry>> snapshot() const;
    size_t revision() const;

  private:
    static constexpr size_t kMaxEntries = 500;
    mutable std::mutex mutex_;
    std::deque<LogEntry> entries_;
    size_t revision_ = 1;
    mutable std::shared_ptr<const std::vector<LogEntry>> cached_;
    mutable size_t cachedRevision_ = 0;
};
