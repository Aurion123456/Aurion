#pragma once

#include <cstdint>
#include <string>
#include <vector>



struct InstanceRecord
{
    std::string id;
    uint32_t pid = 0;
    uint16_t port = 0;
    std::string token;
    uint64_t createdMs = 0;
    uint64_t processStart = 0;
    std::string username;
    std::string placeId;
    std::string jobId;
    std::string version;
};

enum class ControlOutcome
{
    Success,
    Failed,
    Queued,
    Rejected,
    TransportError,
};

struct ControlResult
{
    ControlOutcome outcome = ControlOutcome::TransportError;
    std::string message;
};

std::wstring InstanceRegistryDirectory();



std::vector<InstanceRecord> EnumerateInstances();


ControlResult ExecuteOnInstance(const InstanceRecord& instance, const std::string& script);
ControlResult PingInstance(const InstanceRecord& instance);



bool SendLegacyScript(const std::string& script, std::string& error);
