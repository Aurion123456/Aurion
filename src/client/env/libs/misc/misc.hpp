#pragma once

#include "core/module_info.hpp"

#include <lstate.h>
#include <lualib.h>

#include <string>
#include <unordered_map>

namespace Miscellaneous
{

static int funcnameinc = 0;

namespace Tovek
{
inline constexpr const char* kHost = "127.0.0.1";
inline constexpr int kPort = 3000;
inline constexpr const char* kRawUrl = ModuleInfo::DecompilerUrl;
inline constexpr const wchar_t* kExeName = ModuleInfo::DecompilerFileNameW;
// Roblox client bytecode: opcodes are stored multiplied by the inverse
// of this key, and the server decodes with it unless told otherwise.
inline constexpr unsigned kEncodeKey = 203;
// Bytecode versions the server parses (4..=14).
inline constexpr unsigned char kMinVersion = 4;
inline constexpr unsigned char kMaxVersion = 14;
// How long we keep (re)trying while the server is unreachable or
// shedding load with 503 before giving up on this call.
inline constexpr int kDeadlineSeconds = 45;
// Per-request ceiling on the decompile itself (server side has no
// CPU deadline; huge modules can legitimately take a while). Kept below
// kDeadlineSeconds so a single request cannot outlive the retry budget.
inline constexpr int kRequestTimeoutMs = 40000;
// How long a freshly spawned server gets to bind port 3000.
inline constexpr int kLaunchBindTimeoutMs = 5000;

// Full path of decompiler.exe beside this module ("" if not present).
std::wstring DecompilerPath();
// Spawn the server hidden, at most once per process. Refuses to touch a
// port-3000 listener that is not an Aurion decompiler image.
bool LaunchServer(std::wstring& error);
// Early warm-up hook: guards own leftovers, checks listener identity, and
// launches the server when port 3000 is free.
void ProbeServer();

// POST bytecode to the local server. Retries while the server is down
// (launching it on the first failure) and while it answers 503; if the
// server rejects the upload as unparseable, re-sends it under the other
// encode keys / header versions until one reads as Luau bytecode.
// status: 200 = source in the return value, >0 = HTTP status from the
// server, 0 = never reached it, -1 = decompiler.exe missing/failed.
// extraHeaders are forwarded to the local decompiler as HTTP headers
// (it understands x-decompile-flags and x-dont-reuse-var).
std::string Request(const std::string& bytecode, const std::string& scriptName, int& status,
                    const std::unordered_map<std::string, std::string>& extraHeaders = {});
} // namespace Tovek

int SetIdentity(lua_State* L);
int setthreadidentity(lua_State* L);
int getthreadidentity(lua_State* L);
int getgenv(lua_State* L);
int identifyexecutor(lua_State* L);
int getexecutorname(lua_State* L);
int GetObjects(lua_State* L);
int setfpscap(lua_State* L);
int getfpscap(lua_State* L);
int setfflag(lua_State* L);
int getfflag(lua_State* L);
int queueonteleport(lua_State* L);
int clearteleportqueue(lua_State* L);
int gethui(lua_State* L);
int decompile(lua_State* L);
int saveinstance(lua_State* L);
int getoriginalenv(lua_State* L);
int getobjectreferences(lua_State* L);
int getfunctionreferences(lua_State* L);
void register_lib(lua_State* L);
void ResetLibraryState();
} // namespace Miscellaneous
