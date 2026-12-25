#pragma once

#include <lua.h>
#include <lualib.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace RemoteSpy
{
struct RemoteInfo
{
    uint64_t id = 0;
    uintptr_t address = 0;
    std::string class_name;
    std::string name;
    std::string path;
    bool blocked = false;
    bool ignored = false;
    uint64_t calls = 0;
    uint64_t last_tick = 0;
};

struct CallInfo
{
    uint64_t id = 0;
    uint64_t remote_id = 0;
    uint64_t tick = 0;
    bool outgoing = true;
    bool blocked = false;
    std::string method;
    std::string args;
    std::string origin;
    std::string remote_class;
    std::string remote_name;
    std::string remote_path;
};

void RegisterLua(lua_State* L);
void Tick(lua_State* L);
bool HandleOutgoingCall(lua_State* L, int targetIdx, std::string_view method, int argStart, int argEnd);
void Snapshot(std::vector<RemoteInfo>& remotes, std::vector<CallInfo>& calls);
void Clear();
void SetRemoteBlocked(uint64_t id, bool blocked);
void SetRemoteIgnored(uint64_t id, bool ignored);
void SetPaused(bool paused);
bool IsPaused();
// Remote Spy is off by default; hooks are only installed and calls only
// recorded while the user explicitly enables it.
void SetEnabled(bool enabled);
bool IsEnabled();
std::string FormatCallForCopy(const CallInfo& call);
std::string GenerateCode(const CallInfo& call);
std::string BuildHtml();
void RequestExecute(const std::string& code);
} // namespace RemoteSpy
