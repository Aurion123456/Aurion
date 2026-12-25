#pragma once

#include <cstddef>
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
// add(); the render thread polls revision() and copies with snapshot().
class LogSink
{
  public:
    void add(LogLevel level, const std::string& text);
    void clear();
    std::vector<LogEntry> snapshot() const;
    size_t revision() const;

  private:
    static constexpr size_t kMaxEntries = 500;
    mutable std::mutex mutex_;
    std::vector<LogEntry> entries_;
    size_t revision_ = 1;
};
