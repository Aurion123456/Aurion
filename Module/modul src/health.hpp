#pragma once

#include <cstdint>
#include <string>
#include <vector>






namespace Health
{
enum class State : int
{
    Starting = 0,
    Initializing,
    Ready,
    Resetting,
    Degraded,
    Failed,
    Unsupported,
};

const char* StateToString(State state);

struct ComponentStatus
{
    std::string name;
    bool ok = false;
    bool heartbeat = false;
    bool watchdogStale = false;
    uint64_t staleAfterMs = 0;
    uint64_t lastBeatMs = 0;
    std::string detail;
};

struct Snapshot
{
    State state = State::Starting;
    std::string phase;
    std::string detail;
    std::string lastResetReason;
    std::string clientVersion;
    uint64_t generation = 0;
    uint64_t readyAtMs = 0;
    uint64_t lastResetAtMs = 0;
    std::vector<ComponentStatus> components;
};


void Initialize();

void SetState(State state, const std::string& detail = {});
void SetPhase(const char* phase);
void MarkReady(const std::string& clientVersion);
void MarkUnsupported(const std::string& actualVersion);
void RecordReset(const std::string& reason, const std::string& detail = {});

void RegisterComponent(const std::string& name, bool heartbeatEnabled, uint64_t staleAfterMs);
void SetComponent(const std::string& name, bool ok, const std::string& detail = {});
void Heartbeat(const std::string& name);

Snapshot Get();
}
