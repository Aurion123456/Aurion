#pragma once

#include <cstdint>
#include <string>
#include <vector>

// One live registration written by Module.dll under
// %LOCALAPPDATA%\Aurion\instances\<id>.json.
struct InstanceRecord
{
    std::string id;
    uint32_t pid = 0;
    uint16_t port = 0;
    std::string token; // 32 hex chars
    uint64_t createdMs = 0;
    uint64_t processStart = 0;
    std::string username;
    std::string placeId;
    std::string jobId;
    std::string version;
};

enum class ControlOutcome
{
    Success,        // compiled and scheduled
    Failed,         // compile/runtime/state error reported by the module
    Queued,         // accepted, waiting for the game thread
    Rejected,       // duplicate or unsupported request
    TransportError, // no usable answer from the control port
};

struct ControlResult
{
    ControlOutcome outcome = ControlOutcome::TransportError;
    std::string message;
};

std::wstring InstanceRegistryDirectory();

// Scans the registry, keeps only entries whose PID is alive and whose process
// creation stamp matches, deduplicates by PID and sorts by registration time.
std::vector<InstanceRecord> EnumerateInstances();

// PDX1 control protocol (token + header + payload over the per-instance port).
ControlResult ExecuteOnInstance(const InstanceRecord& instance, const std::string& script);
ControlResult PingInstance(const InstanceRecord& instance);

// Legacy shared port 127.0.0.1:7799, token from %LOCALAPPDATA%\Aurion\port.token.
// Fire-and-forget: the module sends no reply on this channel.
bool SendLegacyScript(const std::string& script, std::string& error);
