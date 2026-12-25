#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>








namespace Instances
{
struct InstanceInfo
{
    std::string id;
    uint32_t pid = 0;
    uint16_t port = 0;
    std::string token;
    uint64_t createdMs = 0;
    uint64_t processStart = 0;
    int ordinal = 0;
    bool isSelf = false;
    std::string username;
    uint64_t placeId = 0;
    std::string jobId;
};

enum class DispatchMode
{
    Current,
    Selected,
    All
};

enum class RunStatus
{
    Pending,
    Sending,
    Running,
    Success,
    Failed,
    Queued
};

struct RunLogEntry
{
    std::string timestamp;
    std::string message;
    bool error = false;
};

struct InstanceRunState
{
    std::string instanceId;
    int ordinal = 0;
    uint32_t pid = 0;
    bool isSelf = false;
    std::string username;
    RunStatus status = RunStatus::Pending;
    std::string message;
    std::vector<RunLogEntry> logs;
    uint64_t startedMs = 0;
    uint64_t finishedMs = 0;
};

struct DispatchBatch
{
    uint64_t batchId = 0;
    DispatchMode mode = DispatchMode::Current;
    uint32_t targetCount = 0;
    size_t payloadBytes = 0;
    uint64_t startedMs = 0;
    uint64_t finishedMs = 0;
    std::vector<InstanceRunState> instances;

    bool finished() const
    {
        return finishedMs != 0;
    }
};

const char* RunStatusLabel(RunStatus status);



void Initialize();
bool IsInitialized();

InstanceInfo GetSelf();
std::vector<InstanceInfo> GetInstances();
size_t ConnectedCount();



void UpdateSelfSession(const std::string& username, uint64_t placeId, const std::string& jobId);



uint64_t DispatchScript(const std::string& script, DispatchMode mode);
uint64_t DispatchScriptToTargets(const std::string& script, const std::vector<std::string>& targetIds);


std::vector<DispatchBatch> GetBatches();
bool GetLatestBatch(DispatchBatch& Out);
bool GetBatchById(uint64_t BatchId, DispatchBatch& Out);
size_t BatchCount();

bool GetBatchFromLatest(size_t OffsetFromLatest, DispatchBatch& Out);
}
