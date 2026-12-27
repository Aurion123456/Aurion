#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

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
    bool isSelf = false;
    std::string username;
    uint64_t placeId = 0;
    std::string jobId;
};

void Initialize();
bool IsInitialized();

InstanceInfo GetSelf();

void UpdateSelfSession(const std::string& username, uint64_t placeId, const std::string& jobId);
}
