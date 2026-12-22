#include "core/mcp/mcp_server.hpp"

#include <Windows.h>

#include <bcrypt.h>
#include <lstate.h>
#include <lualib.h>

#define CPPHTTPLIB_MBEDTLS_SUPPORT
#define CPPHTTPLIB_USE_NON_BLOCKING_GETADDRINFO
#include "core/diagnostics/health.hpp"
#include "core/diagnostics/log.hpp"
#include "core/diagnostics/secure_file.hpp"
#include "core/features/feature_gates.hpp"
#include "core/globals.hpp"
#include "core/instances/instance_manager.hpp"
#include "core/module_info.hpp"
#include "renderer/ui/ui.hpp"

#include <cpp-httplib/httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace Mcp
{
namespace
{
using json = nlohmann::json;

bool JsonBool(const json& obj, const char* key, bool fallback = false)
{
    if (!obj.is_object())
        return fallback;
    const auto it = obj.find(key);
    return it != obj.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

std::string JsonString(const json& obj, const char* key, const char* fallback = "")
{
    if (!obj.is_object())
        return fallback;
    const auto it = obj.find(key);
    return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string(fallback);
}

constexpr uint16_t kFirstPort = 38210;
constexpr uint16_t kLastPort = 38229;
constexpr size_t kMaxResultChars = 200000;
constexpr size_t kMaxRequestsPerSecond = 120;
constexpr size_t kAuditCapacity = 256;

struct AuditEntry
{
    uint64_t timestampMs = 0;
    std::string method;
    std::string tool;
    std::string outcome;
    int httpStatus = 200;
    long long durationMs = 0;
};

std::atomic<bool> g_running{false};
std::atomic<bool> g_listenAlive{false};
std::atomic<uint16_t> g_port{0};
std::mutex g_stateMutex;
std::string g_token;
std::unique_ptr<httplib::Server> g_server;
std::thread g_listenThread;
std::thread g_watcherThread;
std::mutex g_lifecycleMutex;
std::atomic<bool> g_watcherStarted{false};
std::atomic<bool> g_watcherStop{false};
std::atomic<long long> g_jobCounter{0};
std::mutex g_auditMutex;
std::deque<AuditEntry> g_audit;
std::mutex g_rateMutex;
std::deque<uint64_t> g_requestTimes;

// ---------------------------------------------------------------------------
// Token and info file. A fresh token is written to
// %LOCALAPPDATA%\Aurion\mcp.token once per module process, with a DACL that
// only grants the current Windows user access. The token stays stable while
// this process runs so toggling the server off/on does not invalidate config.
// ---------------------------------------------------------------------------
std::filesystem::path DataFolder()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};
    return std::filesystem::path(std::wstring(buffer, len)) / L"Aurion";
}

std::string RandomHex(size_t bytes)
{
    std::vector<unsigned char> raw(bytes);
    if (BCryptGenRandom(nullptr, raw.data(), static_cast<ULONG>(raw.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return {};
    static const char* const hex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes * 2);
    for (const unsigned char b : raw)
    {
        out += hex[b >> 4];
        out += hex[b & 0xF];
    }
    return out;
}

std::string CreateProcessToken()
{
    const std::string fresh = RandomHex(32);
    if (fresh.empty())
        return {};
    const auto folder = DataFolder();
    if (!folder.empty() && !SecureFile::WritePrivateFile(folder / L"mcp.token", fresh))
        LOG_WARN("Mcp", "Could not write mcp.token with current-user ACL");
    return fresh;
}

std::string ProcessToken()
{
    static std::mutex tokenMutex;
    static std::string token;
    std::lock_guard<std::mutex> lock(tokenMutex);
    // Do not cache an empty token: an RNG failure is transient and the
    // watcher retries StartServer(), so the next call must try again.
    if (token.empty())
        token = CreateProcessToken();
    return token;
}

bool ConstantTimeEquals(const std::string& a, const std::string& b)
{
    if (a.size() != b.size() || a.empty())
        return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    return diff == 0;
}

uint64_t CurrentUnixMs()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
}

bool AllowRequest()
{
    const uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_rateMutex);
    while (!g_requestTimes.empty() && now >= g_requestTimes.front() && now - g_requestTimes.front() >= 1000)
        g_requestTimes.pop_front();
    if (g_requestTimes.size() >= kMaxRequestsPerSecond)
        return false;
    g_requestTimes.push_back(now);
    return true;
}

void RecordAudit(const std::string& method, const std::string& tool, const std::string& outcome, int httpStatus,
                 long long durationMs)
{
    AuditEntry entry;
    entry.timestampMs = CurrentUnixMs();
    entry.method = method;
    entry.tool = tool;
    entry.outcome = outcome;
    entry.httpStatus = httpStatus;
    entry.durationMs = durationMs;
    {
        std::lock_guard<std::mutex> lock(g_auditMutex);
        g_audit.push_back(entry);
        while (g_audit.size() > kAuditCapacity)
            g_audit.pop_front();
    }

    char line[512]{};
    snprintf(line, sizeof(line), "%s tool=%s outcome=%s status=%d duration=%lldms", method.c_str(), tool.c_str(),
             outcome.c_str(), httpStatus, durationMs);
    if (outcome == "ok" || outcome == "notification")
        LOG_INFO("Mcp", "%s", line);
    else
        LOG_WARN("Mcp", "%s", line);
}

long long ElapsedMs(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

// ---------------------------------------------------------------------------
// Running Luau on the game thread. Every tool is a Luau function body that
// runs inside task.spawn (so it may yield, e.g. decompile) as a "job"; the
// HTTP worker thread starts the job and then polls it.
// ---------------------------------------------------------------------------
struct LuaCall
{
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;
    std::string out;
};

// Runs `driver` (a chunk taking `args...`) on the game thread. Strings and
// integers are the only argument types needed.
struct LuaArg
{
    bool isInteger = false;
    long long integer = 0;
    std::string text;
    static LuaArg Int(long long v)
    {
        LuaArg a;
        a.isInteger = true;
        a.integer = v;
        return a;
    }
    static LuaArg Str(std::string v)
    {
        LuaArg a;
        a.text = std::move(v);
        return a;
    }
};

bool CallLua(const std::string& driver, const std::vector<LuaArg>& args, std::string& out, int timeoutMs)
{
    auto call = std::make_shared<LuaCall>();
    module::core::graphics::ui::c_ui::queue_callback(
        [call, driver, args](lua_State* L)
        {
            std::string result;
            bool ok = false;
            const int top = lua_gettop(L);
            lua_getglobal(L, "loadstring");
            if (!lua_isfunction(L, -1))
            {
                result = "loadstring is unavailable on this Lua state";
            }
            else
            {
                lua_pushlstring(L, driver.data(), driver.size());
                lua_pushstring(L, "=mcp");
                if (lua_pcall(L, 2, 2, 0) != LUA_OK)
                {
                    const char* e = lua_tostring(L, -1);
                    result = e ? e : "loadstring failed";
                }
                else if (!lua_isfunction(L, -2))
                {
                    const char* e = lua_tostring(L, -1);
                    result = std::string("driver compile error: ") + (e ? e : "unknown");
                }
                else
                {
                    lua_pop(L, 1); // error slot; the function is now on top
                    for (const auto& a : args)
                    {
                        if (a.isInteger)
                            lua_pushinteger(L, static_cast<int>(a.integer));
                        else
                            lua_pushlstring(L, a.text.data(), a.text.size());
                    }
                    if (lua_pcall(L, static_cast<int>(args.size()), 1, 0) != LUA_OK)
                    {
                        const char* e = lua_tostring(L, -1);
                        result = e ? e : "driver error";
                    }
                    else
                    {
                        size_t len = 0;
                        const char* s = lua_tolstring(L, -1, &len);
                        if (s)
                            result.assign(s, len);
                        ok = true;
                    }
                }
            }
            lua_settop(L, top);
            {
                std::lock_guard<std::mutex> lock(call->mutex);
                call->ok = ok;
                call->out = std::move(result);
                call->done = true;
            }
            call->cv.notify_all();
        });

    std::unique_lock<std::mutex> lock(call->mutex);
    if (!call->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return call->done; }))
    {
        out = "The game thread did not respond (is a game loaded and the module injected?)";
        return false;
    }
    out = call->out;
    return call->ok;
}

// clang-format off
const char* const kJobStart = R"LUA(
local id, preamble, body, argsJson = ...
local genv = (getgenv and getgenv()) or _G
genv.__mcp_jobs = genv.__mcp_jobs or {}
local job = { done = false }
genv.__mcp_jobs[id] = job
local HttpService = game:GetService("HttpService")
local fn, err = loadstring(preamble .. "\n" .. body, "=mcp_tool")
if not fn then
    job.done = true
    job.ok = false
    job.err = "compile: " .. tostring(err)
    return "started"
end
task.spawn(function()
    local ok, res = xpcall(function()
        return fn(HttpService:JSONDecode(argsJson), id, job)
    end, function(e) return debug.traceback(tostring(e), 2) end)
    if ok then
        local eok, enc = pcall(HttpService.JSONEncode, HttpService, res)
        job.ok = eok
        if eok then job.result = enc else job.err = "encode: " .. tostring(enc) end
    else
        job.ok = false
        job.err = tostring(res)
    end
    job.done = true
end)
return "started"
)LUA";

const char* const kJobPoll = R"LUA(
local id, final = ...
local genv = (getgenv and getgenv()) or _G
local HttpService = game:GetService("HttpService")
local jobs = genv.__mcp_jobs
local job = jobs and jobs[id]
if not job then return HttpService:JSONEncode({ missing = true }) end
local out = { done = job.done, ok = job.ok, result = job.result, err = job.err }
if (not job.done) and final == 1 and job.partial then out.partial = job.partial end
if job.done or final == 1 then jobs[id] = nil end
local ok, enc = pcall(HttpService.JSONEncode, HttpService, out)
if ok then return enc end
return HttpService:JSONEncode({ done = job.done, ok = false, err = "poll encode: " .. tostring(enc) })
)LUA";

// Shared helpers prepended to every tool body.
const char* const kPreamble = R"LUA(
local genv = (getgenv and getgenv()) or _G
local HttpService = game:GetService("HttpService")

local function ensureConsole()
    if genv.__mcp_console then return genv.__mcp_console end
    local c = { seq = 0, items = {} }
    genv.__mcp_console = c
    local function add(msg, ty)
        c.seq += 1
        local name = string.gsub(tostring(ty), "Enum%.MessageType%.", "")
        c.items[#c.items + 1] = { seq = c.seq, type = name, text = tostring(msg) }
        if #c.items > 1000 then table.remove(c.items, 1) end
    end
    pcall(function()
        local LogService = game:GetService("LogService")
        for _, e in ipairs(LogService:GetLogHistory()) do add(e.message, e.messageType) end
        LogService.MessageOut:Connect(function(msg, ty) add(msg, ty) end)
    end)
    return c
end
ensureConsole()

local function resolve(p)
    if p == nil then return game end
    local parts
    if type(p) == "table" then
        parts = {}
        for i, v in ipairs(p) do parts[i] = tostring(v) end
    else
        parts = {}
        for seg in string.gmatch(tostring(p), "[^%.]+") do parts[#parts + 1] = seg end
    end
    if parts[1] == "game" then table.remove(parts, 1) end
    local cur = game
    for i, name in ipairs(parts) do
        local nxt = cur:FindFirstChild(name)
        if not nxt and cur == game then
            local ok, svc = pcall(game.GetService, game, name)
            if ok then nxt = svc end
        end
        if not nxt then return nil, "not found: " .. table.concat(parts, ".", 1, i) end
        cur = nxt
    end
    return cur
end

local function ser(v)
    local t = typeof(v)
    if t == "string" or t == "boolean" then return v end
    if t == "number" then
        if v ~= v or v == math.huge or v == -math.huge then return tostring(v) end
        return v
    end
    if t == "nil" then return "nil" end
    if t == "Instance" then return { type = "Instance", value = v:GetFullName(), class = v.ClassName } end
    return { type = t, value = tostring(v) }
end

local function pathOf(inst)
    local p, c = {}, inst
    while c and c ~= game do
        table.insert(p, 1, c.Name)
        c = c.Parent
    end
    return p
end

local function decodeValue(v)
    if type(v) ~= "table" then return v end
    local kind = v.__type or v.type
    if kind == "Vector3" then
        local x, y, z = v.x, v.y, v.z
        if type(v.value) == "table" then x, y, z = v.value[1], v.value[2], v.value[3] end
        return Vector3.new(tonumber(x) or 0, tonumber(y) or 0, tonumber(z) or 0)
    elseif kind == "Vector2" then
        local x, y = v.x, v.y
        if type(v.value) == "table" then x, y = v.value[1], v.value[2] end
        return Vector2.new(tonumber(x) or 0, tonumber(y) or 0)
    elseif kind == "CFrame" then
        local p = v.position or v.value or { 0, 0, 0 }
        local c = CFrame.new(tonumber(p[1]) or 0, tonumber(p[2]) or 0, tonumber(p[3]) or 0)
        local o = v.orientation or v.rotation
        if type(o) == "table" then
            c = c * CFrame.Angles(math.rad(tonumber(o[1]) or 0), math.rad(tonumber(o[2]) or 0),
                                  math.rad(tonumber(o[3]) or 0))
        end
        return c
    elseif kind == "Color3" then
        if type(v.rgb) == "table" then
            return Color3.fromRGB(tonumber(v.rgb[1]) or 0, tonumber(v.rgb[2]) or 0, tonumber(v.rgb[3]) or 0)
        end
        local c = v.value or { 0, 0, 0 }
        local r, g, b = v.r, v.g, v.b
        if type(c) == "table" then r, g, b = c[1], c[2], c[3] end
        return Color3.new(tonumber(r) or 0, tonumber(g) or 0, tonumber(b) or 0)
    elseif kind == "BrickColor" then
        return BrickColor.new(v.name or v.value or "Medium stone grey")
    elseif kind == "UDim" then
        local s, o = v.scale, v.offset
        if type(v.value) == "table" then s, o = v.value[1], v.value[2] end
        return UDim.new(tonumber(s) or 0, tonumber(o) or 0)
    elseif kind == "UDim2" then
        local x, y = v.x, v.y
        if type(v.value) == "table" then x, y = v.value[1], v.value[2] end
        local function pair(t)
            if type(t) == "table" then return tonumber(t[1] or t.scale) or 0, tonumber(t[2] or t.offset) or 0 end
            return 0, 0
        end
        local x1, x2 = pair(x)
        local y1, y2 = pair(y)
        return UDim2.new(x1, x2, y1, y2)
    elseif kind == "NumberRange" then
        local lo, hi = v.min, v.max
        if type(v.value) == "table" then lo, hi = v.value[1], v.value[2] end
        return NumberRange.new(tonumber(lo) or 0, tonumber(hi) or lo or 0)
    elseif kind == "Enum" then
        local e = Enum[v.enum or v.enum_name or ""]
        if not e then error("unknown Enum: " .. tostring(v.enum or v.enum_name)) end
        local item = e[v.item or v.name or v.value or ""]
        if not item then error("unknown Enum item: " .. tostring(v.item or v.name or v.value)) end
        return item
    end
    return v
end
)LUA";

const char* const kBodyExecute = R"LUA(
local args, id, job = ...
if type(args.code) ~= "string" or args.code == "" then return { ok = false, error = "code is required" } end
local buf = {}
job.partial = buf
local function push(kind, ...)
    local n = select("#", ...)
    local t = {}
    for i = 1, n do t[i] = tostring((select(i, ...))) end
    buf[#buf + 1] = { kind = kind, text = table.concat(t, "\t") }
    if #buf > 500 then table.remove(buf, 1) end
end
genv.__mcp_io = genv.__mcp_io or {}
-- Capture the output for the caller AND pass it through to the real print/warn
-- so it still shows up in the game's console and any console UI.
local realPrint, realWarn = print, warn
genv.__mcp_io[id] = {
    print = function(...) push("print", ...) return realPrint(...) end,
    warn = function(...) push("warn", ...) return realWarn(...) end,
}
genv.__mcp_io[id - 20] = nil
local prefix = "local print, warn = __mcp_io[" .. tostring(id) .. "].print, __mcp_io[" .. tostring(id) .. "].warn; "
local fn, err = loadstring(prefix .. args.code, "=mcp")
if not fn then return { ok = false, error = tostring(err), output = buf } end
local res = table.pack(xpcall(fn, function(e) return debug.traceback(tostring(e), 2) end))
local out = { ok = res[1], output = buf }
if res[1] then
    out.returns = {}
    for i = 2, res.n do out.returns[#out.returns + 1] = ser(res[i]) end
else
    out.error = tostring(res[2])
end
return out
)LUA";

const char* const kBodyConsole = R"LUA(
local args = ...
local c = ensureConsole()
local since = tonumber(args.since) or 0
local limit = math.clamp(tonumber(args.limit) or 100, 1, 500)
local needle = args.contains and string.lower(tostring(args.contains)) or nil
local sel = {}
for _, e in ipairs(c.items) do
    if e.seq > since and (not needle or string.find(string.lower(e.text), needle, 1, true)) then
        sel[#sel + 1] = e
    end
end
local start = math.max(1, #sel - limit + 1)
local out = {}
for i = start, #sel do out[#out + 1] = sel[i] end
return { entries = out, latest_seq = c.seq, dropped = start - 1 }
)LUA";

const char* const kBodyChildren = R"LUA(
local args = ...
local root, err = resolve(args.path)
if not root then return { error = err } end
local maxDepth = math.clamp(tonumber(args.depth) or 1, 1, 6)
local perNode = math.clamp(tonumber(args.max_children) or 100, 1, 500)
local budget = 2000
local function walk(inst, depth)
    local kids = inst:GetChildren()
    local node = { name = inst.Name, class = inst.ClassName, child_count = #kids }
    if depth < maxDepth and #kids > 0 then
        node.children = {}
        for i, k in ipairs(kids) do
            if i > perNode or budget <= 0 then
                node.truncated = true
                break
            end
            budget -= 1
            node.children[#node.children + 1] = walk(k, depth + 1)
        end
    end
    return node
end
return { path = pathOf(root), tree = walk(root, 0), budget_exhausted = budget <= 0 }
)LUA";

const char* const kBodyFind = R"LUA(
local args = ...
if args.query == nil and args.class_name == nil then
    return { error = "give query and/or class_name" }
end
local root, err = resolve(args.root)
if not root then return { error = err } end
local q = args.query and string.lower(tostring(args.query)) or nil
local cls = args.class_name and tostring(args.class_name) or nil
local limit = math.clamp(tonumber(args.limit) or 50, 1, 200)
local maxScan = 300000
local out, scanned = {}, 0
for _, d in ipairs(root:GetDescendants()) do
    scanned += 1
    if scanned > maxScan then break end
    if (not q or string.find(string.lower(d.Name), q, 1, true)) and (not cls or d:IsA(cls)) then
        out[#out + 1] = { name = d.Name, class = d.ClassName, full_name = d:GetFullName(), path = pathOf(d) }
        if #out >= limit then break end
    end
end
return { matches = out, scanned = scanned, truncated = (#out >= limit) or (scanned > maxScan) }
)LUA";

const char* const kBodyProps = R"LUA(
local args = ...
local inst, err = resolve(args.path)
if not inst then return { error = err } end
local names = args.properties
if type(names) ~= "table" or #names == 0 then names = { "Name", "ClassName", "Parent" } end
local props, errs = {}, {}
for _, n in ipairs(names) do
    local ok, v = pcall(function() return inst[tostring(n)] end)
    if ok then props[tostring(n)] = ser(v) else errs[tostring(n)] = tostring(v) end
end
local attrs = {}
pcall(function() for k, v in pairs(inst:GetAttributes()) do attrs[k] = ser(v) end end)
local tags = {}
pcall(function() tags = inst:GetTags() end)
return { full_name = inst:GetFullName(), class = inst.ClassName, properties = props,
         property_errors = errs, attributes = attrs, tags = tags }
)LUA";

const char* const kBodyDecompile = R"LUA(
local args = ...
local inst, err = resolve(args.path)
if not inst then return { error = err } end
if not inst:IsA("LuaSourceContainer") then return { error = "not a script: " .. inst.ClassName } end
if type(decompile) ~= "function" then return { error = "decompile is unavailable in this environment" } end
local ok, src = pcall(decompile, inst)
if not ok then return { error = tostring(src) } end
src = tostring(src)
local limit = math.clamp(tonumber(args.max_chars) or 200000, 1000, 1000000)
local truncated = #src > limit
if truncated then src = string.sub(src, 1, limit) end
return { full_name = inst:GetFullName(), class = inst.ClassName, source = src, truncated = truncated }
)LUA";

const char* const kBodyGameInfo = R"LUA(
local lp = game:GetService("Players").LocalPlayer
return {
    place_id = game.PlaceId, game_id = game.GameId, job_id = game.JobId,
    place_version = game.PlaceVersion,
    local_player = lp and { name = lp.Name, user_id = lp.UserId } or nil,
}
)LUA";

const char* const kBodyApiManifest = R"LUA(
local args = ...
local genv = (getgenv and getgenv()) or _G
local filter = args.filter and string.lower(tostring(args.filter)) or nil
local includeTables = args.include_tables ~= false
local includeMembers = args.include_members ~= false
local function matches(path)
    return not filter or string.find(string.lower(path), filter, 1, true) ~= nil
end
local functions = {}
local tables = {}
local meta = {}
if type(__aurion_api_meta) == "function" then
    local ok, value = pcall(__aurion_api_meta)
    if ok and type(value) == "table" then meta = value end
end
for name, value in pairs(genv) do
    if type(name) == "string" and string.sub(name, 1, 2) ~= "__" then
        local tv = typeof(value)
        if tv == "function" then
            if matches(name) then functions[#functions + 1] = name end
        elseif tv == "table" and includeTables then
            local members = {}
            if includeMembers then
                pcall(function()
                    for key, member in pairs(value) do
                        if type(key) == "string" and string.sub(key, 1, 2) ~= "__" and typeof(member) == "function" then
                            members[#members + 1] = key
                        end
                    end
                end)
                table.sort(members)
            end
            if matches(name) then tables[name] = members end
        end
    end
end
table.sort(functions)
local names = {}
for name in pairs(tables) do names[#names + 1] = name end
table.sort(names)
local ordered = {}
for _, name in ipairs(names) do ordered[name] = tables[name] end
local function describe(key)
    local info = meta[key]
    if type(info) == "table" then
        return { signature = info.signature or "", description = info.description or "" }
    end
    return nil
end
local function_details = {}
for _, name in ipairs(functions) do
    local detail = describe(name) or { signature = name .. "(...)", description = "" }
    detail.name = name
    function_details[#function_details + 1] = detail
end
local table_details = {}
for _, tableName in ipairs(names) do
    local members = {}
    for _, member in ipairs(tables[tableName]) do
        local detail = describe(tableName .. "." .. member) or { signature = tableName .. "." .. member .. "(...)", description = "" }
        detail.name = member
        members[#members + 1] = detail
    end
    table_details[tableName] = members
end
local documented = 0
for _, detail in ipairs(function_details) do
    if detail.description ~= "" then documented = documented + 1 end
end
return {
    functions = functions,
    tables = ordered,
    function_details = function_details,
    table_details = table_details,
    function_count = #functions,
    table_count = #names,
    documented_count = documented,
}
)LUA";

const char* const kBodySetProperty = R"LUA(
local args = ...
if type(args.path) == "nil" then return { error = "path is required" } end
if type(args.name) ~= "string" or args.name == "" then return { error = "name is required" } end
if args.value == nil then return { error = "value is required" } end
local inst, err = resolve(args.path)
if not inst then return { error = err } end
local prop = args.name
local safe = {
    Name = true, Value = true, Text = true, Visible = true, Transparency = true, Reflectance = true,
    Color3 = true, Size = true, Position = true, CFrame = true, Orientation = true, Anchored = true,
    CanCollide = true, CanTouch = true, CanQuery = true, Massless = true, WalkSpeed = true,
    JumpPower = true, JumpHeight = true, Health = true, MaxHealth = true, Enabled = true,
    Image = true, ImageColor3 = true, BackgroundColor3 = true, TextColor3 = true, TextSize = true,
    ZIndex = true, LayoutOrder = true, LocalTransparencyModifier = true, Volume = true,
    PlaybackSpeed = true, TimePosition = true, Looped = true, Brightness = true, Range = true,
    Angle = true, Face = true, CanAutoRotate = true, RotVelocity = true, Velocity = true,
}
local sensitive = {
    Parent = true, Archivable = true, Locked = true, Disabled = true, RunContext = true,
    Source = true, HttpEnabled = true, Team = true, RespawnLocation = true, Character = true,
}
if not safe[prop] and not sensitive[prop] then
    return { error = "property '" .. prop .. "' is not in the write whitelist" }
end
if sensitive[prop] and args.confirm ~= true then
    return { error = "property '" .. prop .. "' is sensitive; pass confirm=true",
             requires_confirmation = true, property = prop }
end
local okPrev, previous = pcall(function() return inst[prop] end)
local decoded, value = pcall(decodeValue, args.value)
if not decoded then return { error = tostring(value), property = prop } end
local okSet, setErr = pcall(function() inst[prop] = value end)
if not okSet then
    return { error = tostring(setErr), full_name = inst:GetFullName(), class = inst.ClassName, property = prop }
end
local okNow, current = pcall(function() return inst[prop] end)
return {
    ok = true,
    full_name = inst:GetFullName(),
    class = inst.ClassName,
    property = prop,
    sensitive = sensitive[prop] == true,
    previous = okPrev and ser(previous) or nil,
    value = okNow and ser(current) or ser(value),
}
)LUA";

const char* const kBodySetAttributes = R"LUA(
local args = ...
if type(args.path) == "nil" then return { error = "path is required" } end
if type(args.attributes) ~= "table" then return { error = "attributes object is required" } end
local inst, err = resolve(args.path)
if not inst then return { error = err } end
local existing = {}
pcall(function() existing = inst:GetAttributes() end)
local sensitive = false
local keys, count = {}, 0
local risky = { "admin", "owner", "permission", "role", "script", "internal" }
for k, raw in pairs(args.attributes) do
    if type(k) ~= "string" or k == "" or #k > 100 then
        return { error = "attribute names must be strings of 1-100 characters" }
    end
    if string.sub(k, 1, 2) == "__" then return { error = "attribute name is reserved: " .. k } end
    local lower = string.lower(k)
    for _, word in ipairs(risky) do
        if string.find(lower, word, 1, true) then sensitive = true end
    end
    if existing[k] ~= nil then sensitive = true end
    count += 1
    if count > 32 then return { error = "too many attributes (max 32)" } end
    keys[#keys + 1] = k
end
if count == 0 then return { error = "attributes object is empty" } end
if sensitive and args.confirm ~= true then
    return { error = "attribute write is sensitive (replaces existing or uses a reserved name); pass confirm=true",
             requires_confirmation = true }
end
local changed = {}
for _, k in ipairs(keys) do
    local decoded, value = pcall(decodeValue, args.attributes[k])
    if not decoded then
        return { error = tostring(value), failed_attribute = k, changed = changed }
    end
    local okSet, setErr = pcall(function() inst:SetAttribute(k, value) end)
    if not okSet then
        return { error = tostring(setErr), full_name = inst:GetFullName(), failed_attribute = k, changed = changed }
    end
    changed[#changed + 1] = k
end
local current = {}
pcall(function()
    for _, k in ipairs(changed) do current[k] = ser(inst:GetAttribute(k)) end
end)
return {
    ok = true,
    full_name = inst:GetFullName(),
    class = inst.ClassName,
    attributes = current,
    changed = changed,
    confirmed = sensitive,
}
)LUA";
// clang-format on

using NativeFn = bool (*)(const json&, std::string&);

std::string ModeToString(Instances::DispatchMode mode)
{
    switch (mode)
    {
    case Instances::DispatchMode::Current:
        return "current";
    case Instances::DispatchMode::Selected:
        return "selected";
    case Instances::DispatchMode::All:
        return "all";
    }
    return "unknown";
}

json HealthSnapshotJson()
{
    const Health::Snapshot snapshot = Health::Get();
    const uint64_t now = GetTickCount64();
    json components = json::array();
    for (const auto& component : snapshot.components)
    {
        const uint64_t age =
            (component.lastBeatMs != 0 && now >= component.lastBeatMs) ? now - component.lastBeatMs : 0;
        components.push_back({{"name", component.name},
                              {"ok", component.ok},
                              {"heartbeat", component.heartbeat},
                              {"stale_after_ms", component.staleAfterMs},
                              {"last_beat_age_ms", age},
                              {"detail", component.detail}});
    }
    return {{"state", Health::StateToString(snapshot.state)},
            {"phase", snapshot.phase},
            {"detail", snapshot.detail},
            {"last_reset_reason", snapshot.lastResetReason},
            {"client_version", snapshot.clientVersion},
            {"generation", snapshot.generation},
            {"ready_at_ms", snapshot.readyAtMs},
            {"last_reset_at_ms", snapshot.lastResetAtMs},
            {"components", components},
            {"module", {{"name", ModuleInfo::ExecutorName}, {"version", ModuleInfo::Version}}},
            {"pid", GetCurrentProcessId()}};
}

bool NativeGetHealth(const json&, std::string& text)
{
    text = HealthSnapshotJson().dump(2);
    return true;
}

bool NativeGetMcpAudit(const json& args, std::string& text)
{
    int limit = 50;
    if (args.contains("limit") && args["limit"].is_number_integer())
        limit = (std::max)(1, (std::min)(args["limit"].get<int>(), 256));

    std::deque<AuditEntry> copy;
    {
        std::lock_guard<std::mutex> lock(g_auditMutex);
        const size_t start = g_audit.size() > static_cast<size_t>(limit) ? g_audit.size() - limit : 0;
        for (size_t i = start; i < g_audit.size(); ++i)
            copy.push_back(g_audit[i]);
    }

    json entries = json::array();
    for (const auto& entry : copy)
    {
        entries.push_back({{"time_ms", entry.timestampMs},
                           {"method", entry.method},
                           {"tool", entry.tool},
                           {"outcome", entry.outcome},
                           {"status", entry.httpStatus},
                           {"duration_ms", entry.durationMs}});
    }
    text = json({{"count", copy.size()}, {"capacity", kAuditCapacity}, {"entries", entries}}).dump(2);
    return true;
}

json InstanceInfoJson(const Instances::InstanceInfo& info)
{
    return {{"id", info.id},
            {"pid", info.pid},
            {"port", info.port},
            {"ordinal", info.ordinal},
            {"is_self", info.isSelf},
            {"username", info.username},
            {"place_id", info.placeId},
            {"job_id", info.jobId},
            {"created_ms", info.createdMs}};
}

bool NativeListInstances(const json&, std::string& text)
{
    const Instances::InstanceInfo self = Instances::GetSelf();
    const auto instances = Instances::GetInstances();
    json list = json::array();
    for (const auto& info : instances)
        list.push_back(InstanceInfoJson(info));
    text = json({{"self", InstanceInfoJson(self)}, {"connected", instances.size()}, {"instances", list}}).dump(2);
    return true;
}

json BatchJson(const Instances::DispatchBatch& batch)
{
    json runs = json::array();
    for (const auto& run : batch.instances)
    {
        json logs = json::array();
        const size_t start = run.logs.size() > 50 ? run.logs.size() - 50 : 0;
        for (size_t i = start; i < run.logs.size(); ++i)
        {
            const auto& entry = run.logs[i];
            logs.push_back({{"timestamp", entry.timestamp}, {"message", entry.message}, {"error", entry.error}});
        }
        runs.push_back({{"instance_id", run.instanceId},
                        {"ordinal", run.ordinal},
                        {"pid", run.pid},
                        {"is_self", run.isSelf},
                        {"username", run.username},
                        {"status", Instances::RunStatusLabel(run.status)},
                        {"message", run.message},
                        {"logs", logs},
                        {"logs_truncated", start > 0},
                        {"started_ms", run.startedMs},
                        {"finished_ms", run.finishedMs}});
    }
    return {{"batch_id", batch.batchId},         {"mode", ModeToString(batch.mode)},
            {"target_count", batch.targetCount}, {"payload_bytes", batch.payloadBytes},
            {"started_ms", batch.startedMs},     {"finished_ms", batch.finishedMs},
            {"finished", batch.finished()},      {"instances", runs}};
}

bool FindBatch(uint64_t batchId, Instances::DispatchBatch& out)
{
    const auto batches = Instances::GetBatches();
    for (auto it = batches.rbegin(); it != batches.rend(); ++it)
    {
        if (it->batchId == batchId)
        {
            out = *it;
            return true;
        }
    }
    return false;
}

bool NativeExecuteOnInstances(const json& args, std::string& text)
{
    if (!args.contains("code") || !args["code"].is_string() || args["code"].get<std::string>().empty())
    {
        text = "code is required";
        return false;
    }
    const std::string code = args["code"].get<std::string>();
    std::string mode = JsonString(args, "mode", "current");
    std::transform(mode.begin(), mode.end(), mode.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    uint64_t batchId = 0;
    if (mode == "selected")
    {
        std::vector<std::string> ids;
        if (args.contains("instance_ids") && args["instance_ids"].is_array())
        {
            for (const auto& entry : args["instance_ids"])
                if (entry.is_string())
                    ids.push_back(entry.get<std::string>());
        }
        if (ids.empty())
        {
            text = "instance_ids is required when mode is 'selected'";
            return false;
        }
        batchId = Instances::DispatchScriptToTargets(code, ids);
    }
    else if (mode == "all")
    {
        batchId = Instances::DispatchScript(code, Instances::DispatchMode::All);
    }
    else if (mode == "current")
    {
        batchId = Instances::DispatchScript(code, Instances::DispatchMode::Current);
    }
    else
    {
        text = "mode must be current, all or selected";
        return false;
    }

    if (batchId == 0)
    {
        text = "dispatch failed: no target instances";
        return false;
    }

    int waitMs = 2000;
    if (args.contains("wait_ms") && args["wait_ms"].is_number_integer())
        waitMs = std::clamp(args["wait_ms"].get<int>(), 100, 60000);

    Instances::DispatchBatch batch;
    bool found = false;
    bool timedOut = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    for (;;)
    {
        if (FindBatch(batchId, batch))
        {
            found = true;
            if (batch.finished())
                break;
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            timedOut = !batch.finished();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!found)
    {
        text = "dispatch batch " + std::to_string(batchId) + " was not found";
        return false;
    }

    json out = BatchJson(batch);
    out["timed_out"] = timedOut;
    text = out.dump(2);
    return true;
}

bool NativeGetDispatchStatus(const json& args, std::string& text)
{
    if (args.contains("batch_id") && (args["batch_id"].is_number_integer() || args["batch_id"].is_number_unsigned()))
    {
        Instances::DispatchBatch batch;
        if (!FindBatch(args["batch_id"].get<uint64_t>(), batch))
        {
            text = "batch not found";
            return false;
        }
        text = BatchJson(batch).dump(2);
        return true;
    }

    int limit = 5;
    if (args.contains("limit") && args["limit"].is_number_integer())
        limit = std::clamp(args["limit"].get<int>(), 1, 50);
    const auto batches = Instances::GetBatches();
    json list = json::array();
    const int total = static_cast<int>(batches.size());
    const int start = total > limit ? total - limit : 0;
    for (int i = start; i < total; ++i)
        list.push_back(BatchJson(batches[static_cast<size_t>(i)]));
    text = json({{"count", list.size()}, {"batches", list}}).dump(2);
    return true;
}

struct ToolDef
{
    const char* name;
    const char* description;
    const char* schema; // JSON schema text
    const char* body;
    bool readOnly;
    int defaultWaitMs;
    NativeFn native = nullptr;
};

const ToolDef kTools[] =
    {
        {"execute_luau",
         "Run Luau code in the current Roblox game with the executor environment. print/warn output of this code is "
         "captured and returned together with the returned values. The call returns when the code finishes or "
         "wait_ms elapses; code still running after that continues in the game but its later output is not captured "
         "(use get_console for global output).",
         R"J({"type":"object","properties":{"code":{"type":"string","description":"Luau source to run"},"wait_ms":{"type":"integer","description":"Max time to wait for completion, 100-60000, default 5000"}},"required":["code"]})J",
         kBodyExecute, false, 5000},
        {"get_console",
         "Read the game's console output (LogService: print, warn, error from all scripts). Capture starts at the "
         "first "
         "MCP call after joining a game and is backfilled from the log history. Use since=latest_seq from a previous "
         "call to read only new lines.",
         R"J({"type":"object","properties":{"since":{"type":"integer","description":"Only entries with seq greater than this"},"limit":{"type":"integer","description":"Max entries, 1-500, default 100 (newest kept)"},"contains":{"type":"string","description":"Case-insensitive substring filter"}}})J",
         kBodyConsole, true, 15000},
        {"explorer_get_children",
         "List the DataModel tree under an instance. path is a dotted string like \"Workspace.Map\" or an array of "
         "names (use the array when a name contains a dot). Omit path for the DataModel root.",
         R"J({"type":"object","properties":{"path":{"description":"Dotted string or array of names","anyOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"depth":{"type":"integer","description":"1-6, default 1"},"max_children":{"type":"integer","description":"Per node, 1-500, default 100"}}})J",
         kBodyChildren, true, 15000},
        {"explorer_find",
         "Search descendants by name substring and/or class (IsA). Returns full names and path arrays usable as path "
         "in the other explorer tools.",
         R"J({"type":"object","properties":{"query":{"type":"string","description":"Case-insensitive name substring"},"class_name":{"type":"string","description":"Class or base class, e.g. RemoteEvent, BasePart"},"root":{"description":"Search root, same format as path","anyOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"limit":{"type":"integer","description":"1-200, default 50"}}})J",
         kBodyFind, true, 30000},
        {"explorer_get_properties",
         "Read named properties of one instance (plus its attributes and tags). Pass the property names you want; "
         "default is Name, ClassName, Parent.",
         R"J({"type":"object","properties":{"path":{"description":"Dotted string or array of names","anyOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"properties":{"type":"array","items":{"type":"string"}}},"required":["path"]})J",
         kBodyProps, true, 15000},
        {"decompile_script", "Decompile a LocalScript, ModuleScript or Script by path using the module's decompiler.",
         R"J({"type":"object","properties":{"path":{"description":"Dotted string or array of names","anyOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"max_chars":{"type":"integer","description":"Truncate source, default 200000"}},"required":["path"]})J",
         kBodyDecompile, true, 60000},
        {"get_game_info", "PlaceId, GameId, JobId and the local player of the current game.",
         R"J({"type":"object","properties":{}})J", kBodyGameInfo, true, 15000},
        {"get_api_manifest",
         "List the executor Lua API available to scripts in this process: global functions and library tables with "
         "their "
         "function members. Use filter to search by substring. Does not require a loaded game beyond module init.",
         R"J({"type":"object","properties":{"filter":{"type":"string","description":"Case-insensitive substring filter on API or table name"},"include_tables":{"type":"boolean","description":"Include library tables and their members, default true"},"include_members":{"type":"boolean","description":"Include table function member names, default true"}}})J",
         kBodyApiManifest, true, 15000},
        {"set_property",
         "Set one whitelisted writable property on an instance. Sensitive properties (Parent, Archivable, Disabled, "
         "RunContext, Source, HttpEnabled, Team, etc.) require confirm=true. Roblox value types can be passed as "
         "{__type='Vector3', x=..,y=..,z=..}, {__type='CFrame', position={x,y,z}, orientation={x,y,z}} (degrees), "
         "{__type='Color3', rgb={r,g,b}} or {__type='Enum', enum='EasingStyle', item='Quad'}.",
         R"J({"type":"object","properties":{"path":{"description":"Dotted string or array of names","anyOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"name":{"type":"string","description":"Property name to write"},"value":{"description":"New value (primitive or typed descriptor table)"},"confirm":{"type":"boolean","description":"Required for sensitive properties"}},"required":["path","name","value"]})J",
         kBodySetProperty, false, 15000},
        {"set_attributes",
         "Set one or more attributes on an instance. Up to 32 attributes per call. Replacing an existing attribute or "
         "using risky names (admin, owner, permission, role, script, internal) requires confirm=true.",
         R"J({"type":"object","properties":{"path":{"description":"Dotted string or array of names","anyOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]},"attributes":{"type":"object","description":"Map of attribute name to value"},"confirm":{"type":"boolean","description":"Required when replacing existing attributes or using risky names"}},"required":["path","attributes"]})J",
         kBodySetAttributes, false, 15000},
        {"get_health",
         "Read the module health state machine: lifecycle state (Starting/Initializing/Ready/Resetting/Degraded/Failed/"
         "Unsupported), current phase, client version, reset generation/reason and per-component heartbeat status. "
         "Works "
         "even before a game is loaded.",
         R"J({"type":"object","properties":{}})J", nullptr, true, 0, &NativeGetHealth},
        {"list_instances",
         "List Aurion-injected Roblox instances known from the shared instance registry, including this instance "
         "(is_self), "
         "pids, loopback control ports, usernames and place/job ids.",
         R"J({"type":"object","properties":{}})J", nullptr, true, 0, &NativeListInstances},
        {"get_dispatch_status",
         "Read recent cross-instance script dispatch batches (or one batch by batch_id) with per-instance status, "
         "messages and run logs.",
         R"J({"type":"object","properties":{"batch_id":{"type":"integer","description":"Specific batch to read"},"limit":{"type":"integer","description":"Number of newest batches, 1-50, default 5"}}})J",
         nullptr, true, 0, &NativeGetDispatchStatus},
        {"get_mcp_audit",
         "Read the in-memory MCP audit ring buffer: recent HTTP/RPC requests with method, tool name, outcome, HTTP "
         "status and duration. Does not expose tokens or arguments.",
         R"J({"type":"object","properties":{"limit":{"type":"integer","description":"Number of newest entries, 1-256, default 50"}}})J",
         nullptr, true, 0, &NativeGetMcpAudit},
        {"execute_on_instances",
         "Dispatch a Luau script through the instance manager to the current instance, all connected instances, or "
         "selected instance ids. Returns the dispatch batch with per-instance status after waiting up to wait_ms.",
         R"J({"type":"object","properties":{"code":{"type":"string","description":"Luau source to run"},"mode":{"type":"string","enum":["current","all","selected"],"description":"Execution target, default current"},"instance_ids":{"type":"array","items":{"type":"string"},"description":"Target ids for mode=selected (from list_instances)"},"wait_ms":{"type":"integer","description":"Max wait for batch completion, 100-60000, default 2000"}},"required":["code"]})J",
         nullptr, false, 0, &NativeExecuteOnInstances},
};

// Lowercase product name used as the MCP server name ("aurion", ...).
std::string ServerName()
{
    std::string name = ModuleInfo::ExecutorName;
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name;
}

const ToolDef* FindTool(const std::string& name)
{
    for (const auto& t : kTools)
        if (name == t.name)
            return &t;
    return nullptr;
}

// Returns true and fills `text` on success; false with an error message on failure.
bool RunTool(const ToolDef& tool, const json& arguments, std::string& text)
{
    json argsObj = arguments.is_object() ? arguments : json::object();
    if (tool.native)
        return tool.native(argsObj, text);

    const long long id = ++g_jobCounter;

    int waitMs = tool.defaultWaitMs;
    if (std::string(tool.name) == "execute_luau" && argsObj.contains("wait_ms") &&
        argsObj["wait_ms"].is_number_integer())
        waitMs = std::clamp(argsObj["wait_ms"].get<int>(), 100, 60000);

    std::string out;
    if (!CallLua(kJobStart,
                 {LuaArg::Int(id), LuaArg::Str(kPreamble), LuaArg::Str(tool.body), LuaArg::Str(argsObj.dump())}, out,
                 10000))
    {
        text = out;
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
    json state;
    bool finished = false;
    while (true)
    {
        const bool last = std::chrono::steady_clock::now() >= deadline;
        std::string pollOut;
        if (!CallLua(kJobPoll, {LuaArg::Int(id), LuaArg::Int(last ? 1 : 0)}, pollOut, 10000))
        {
            text = pollOut;
            return false;
        }
        state = json::parse(pollOut, nullptr, false);
        if (state.is_discarded() || !state.is_object())
        {
            text = "Malformed poll response";
            return false;
        }
        if (JsonBool(state, "missing"))
        {
            text = "Job vanished (the game state was reset, e.g. by a teleport)";
            return false;
        }
        if (JsonBool(state, "done"))
        {
            finished = true;
            break;
        }
        if (last)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    json result;
    if (finished)
    {
        if (!JsonBool(state, "ok"))
        {
            text = JsonString(state, "err", "tool failed");
            return false;
        }
        result = json::parse(JsonString(state, "result", "null"), nullptr, false);
        if (result.is_discarded())
            result = json::object();
        // Tool-level errors come back as {error = "..."}; surface them as errors.
        if (result.is_object() && result.contains("error") && result["error"].is_string() &&
            std::string(tool.name) != "execute_luau")
        {
            text = result["error"].get<std::string>();
            return false;
        }
    }
    else
    {
        result = json::object();
        result["ok"] = false;
        result["timed_out"] = true;
        result["note"] = "Still running after wait_ms; later output is not captured here. Use get_console.";
        if (state.contains("partial"))
            result["output"] = state["partial"];
    }

    text = result.dump(-1, ' ', false, json::error_handler_t::replace);
    if (text.size() > kMaxResultChars)
    {
        size_t cut = kMaxResultChars;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
            --cut; // do not split a UTF-8 sequence
        text.resize(cut);
        text += "\n[truncated by MCP server]";
    }
    return true;
}

// ---------------------------------------------------------------------------
// JSON-RPC / MCP
// ---------------------------------------------------------------------------
json RpcError(const json& id, int code, const std::string& message)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

json RpcResult(const json& id, json result)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

json ToolsList()
{
    json tools = json::array();
    for (const auto& t : kTools)
    {
        tools.push_back({{"name", t.name},
                         {"description", t.description},
                         {"inputSchema", json::parse(t.schema)},
                         {"annotations", {{"readOnlyHint", t.readOnly}, {"openWorldHint", false}}}});
    }
    return tools;
}

// Returns a response, or null json for a notification (no reply body).
json HandleMessage(const json& msg)
{
    if (!msg.is_object())
        return RpcError(nullptr, -32600, "Invalid Request");
    const json requestId = msg.contains("id") ? msg["id"] : json(nullptr);
    const auto jsonrpcIt = msg.find("jsonrpc");
    const auto methodIt = msg.find("method");
    if (jsonrpcIt == msg.end() || !jsonrpcIt->is_string() || jsonrpcIt->get<std::string>() != "2.0" ||
        methodIt == msg.end() || !methodIt->is_string())
        return RpcError(requestId, -32600, "Invalid Request");

    const std::string method = methodIt->get<std::string>();
    const bool hasId = msg.contains("id");
    if (!hasId)
        return nullptr; // notification, e.g. notifications/initialized
    const json id = msg["id"];
    const json params = msg.contains("params") ? msg["params"] : json::object();

    if (method == "initialize")
    {
        static const char* const supported[] = {"2025-06-18", "2025-03-26", "2024-11-05"};
        std::string version = supported[0];
        if (params.is_object() && params.contains("protocolVersion") && params["protocolVersion"].is_string())
        {
            const std::string requested = params["protocolVersion"].get<std::string>();
            for (const char* s : supported)
                if (requested == s)
                    version = requested;
        }
        return RpcResult(
            id, {{"protocolVersion", version},
                 {"capabilities", {{"tools", {{"listChanged", false}}}}},
                 {"serverInfo", {{"name", ServerName()}, {"version", ModuleInfo::Version}}},
                 {"instructions",
                  "Tools run inside the live Roblox client this module is injected into. Game tools need a loaded "
                  "game; get_health, list_instances and get_dispatch_status work without one."}});
    }
    if (method == "ping")
        return RpcResult(id, json::object());
    if (method == "tools/list")
        return RpcResult(id, {{"tools", ToolsList()}});
    if (method == "tools/call")
    {
        if (!params.is_object() || !params.contains("name") || !params["name"].is_string())
            return RpcError(id, -32602, "Missing tool name");
        const ToolDef* tool = FindTool(params["name"].get<std::string>());
        if (!tool)
            return RpcError(id, -32602, "Unknown tool: " + params["name"].get<std::string>());
        std::string text;
        const bool ok = RunTool(*tool, params.contains("arguments") ? params["arguments"] : json::object(), text);
        return RpcResult(id, {{"content", json::array({{{"type", "text"}, {"text", text}}})}, {"isError", !ok}});
    }
    return RpcError(id, -32601, "Method not found: " + method);
}

bool IsLoopbackHost(std::string value)
{
    // Strip scheme (Origin header) and port.
    const auto scheme = value.find("://");
    if (scheme != std::string::npos)
        value = value.substr(scheme + 3);
    if (!value.empty() && value.front() == '[')
    {
        const auto close = value.find(']');
        value = close == std::string::npos ? value : value.substr(0, close + 1);
    }
    else
    {
        const auto colon = value.find(':');
        if (colon != std::string::npos)
            value = value.substr(0, colon);
    }
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value == "127.0.0.1" || value == "localhost" || value == "[::1]";
}

void AuditMessage(const json& msg, const json& reply, std::chrono::steady_clock::time_point started)
{
    std::string method = "invalid";
    std::string tool = "-";
    if (msg.is_object())
    {
        if (msg.contains("method") && msg["method"].is_string())
            method = msg["method"].get<std::string>();
        if (method == "tools/call" && msg.contains("params") && msg["params"].is_object() &&
            msg["params"].contains("name") && msg["params"]["name"].is_string())
            tool = msg["params"]["name"].get<std::string>();
    }

    std::string outcome = "notification";
    int status = 202;
    if (!reply.is_null())
    {
        status = 200;
        if (reply.contains("error"))
            outcome = "rpc_error";
        else if (reply.contains("result") && reply["result"].is_object() && JsonBool(reply["result"], "isError"))
            outcome = "tool_error";
        else
            outcome = "ok";
    }
    RecordAudit(method, tool, outcome, status, ElapsedMs(started));
}

std::string DumpJson(const json& value)
{
    try
    {
        return value.dump(-1, ' ', false, json::error_handler_t::replace);
    }
    catch (...)
    {
        return "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32603,\"message\":\"Internal error\"}}";
    }
}

json SafeHandleMessage(const json& msg)
{
    try
    {
        return HandleMessage(msg);
    }
    catch (const std::exception& e)
    {
        LOG_WARN("Mcp", "Request handler threw: %s", e.what());
    }
    catch (...)
    {
        LOG_WARN("Mcp", "Request handler threw an unknown exception");
    }
    json id = nullptr;
    if (msg.is_object() && msg.contains("id"))
        id = msg["id"];
    return RpcError(id, -32603, "Internal error");
}

void HandlePost(const httplib::Request& req, httplib::Response& res)
{
    const auto started = std::chrono::steady_clock::now();
    try
    {
        std::string token;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            token = g_token;
        }

        if (!IsLoopbackHost(req.get_header_value("Host")) ||
            (req.has_header("Origin") && !IsLoopbackHost(req.get_header_value("Origin"))))
        {
            res.status = 403;
            res.set_content("{\"error\":\"forbidden host\"}", "application/json");
            RecordAudit("http", "-", "forbidden_host", 403, ElapsedMs(started));
            return;
        }

        const std::string auth = req.get_header_value("Authorization");
        static const std::string prefix = "Bearer ";
        if (auth.size() <= prefix.size() || auth.compare(0, prefix.size(), prefix) != 0 ||
            !ConstantTimeEquals(auth.substr(prefix.size()), token))
        {
            res.status = 401;
            res.set_header("WWW-Authenticate", "Bearer");
            res.set_content("{\"error\":\"unauthorized\"}", "application/json");
            RecordAudit("http", "-", "unauthorized", 401, ElapsedMs(started));
            return;
        }

        if (!AllowRequest())
        {
            res.status = 429;
            res.set_header("Retry-After", "1");
            res.set_content("{\"error\":\"rate limit exceeded\"}", "application/json");
            RecordAudit("http", "-", "rate_limited", 429, ElapsedMs(started));
            return;
        }

        json body = json::parse(req.body, nullptr, false);
        if (body.is_discarded())
        {
            res.status = 400;
            res.set_content(RpcError(nullptr, -32700, "Parse error").dump(), "application/json");
            RecordAudit("http", "-", "parse_error", 400, ElapsedMs(started));
            return;
        }

        if (body.is_array())
        {
            json replies = json::array();
            for (const auto& m : body)
            {
                const auto msgStarted = std::chrono::steady_clock::now();
                json r = SafeHandleMessage(m);
                AuditMessage(m, r, msgStarted);
                if (!r.is_null())
                    replies.push_back(std::move(r));
            }
            if (replies.empty())
            {
                res.status = 202;
                return;
            }
            res.set_content(DumpJson(replies), "application/json");
            return;
        }

        const auto msgStarted = std::chrono::steady_clock::now();
        json reply = SafeHandleMessage(body);
        AuditMessage(body, reply, msgStarted);
        if (reply.is_null())
        {
            res.status = 202;
            return;
        }
        res.set_content(DumpJson(reply), "application/json");
    }
    catch (const std::exception& e)
    {
        LOG_WARN("Mcp", "HTTP handler threw: %s", e.what());
        res.status = 500;
        res.set_content("{\"error\":\"internal error\"}", "application/json");
    }
    catch (...)
    {
        LOG_WARN("Mcp", "HTTP handler threw an unknown exception");
        res.status = 500;
        res.set_content("{\"error\":\"internal error\"}", "application/json");
    }
}

void WriteInfoFile(uint16_t port)
{
    const auto folder = DataFolder();
    if (folder.empty())
        return;
    json info = {
        {"url", "http://127.0.0.1:" + std::to_string(port) + "/mcp"}, {"port", port}, {"pid", GetCurrentProcessId()}};
    SecureFile::WritePrivateFile(folder / L"mcp.json", info.dump(2));
}

void DeleteInfoFile()
{
    const auto folder = DataFolder();
    if (folder.empty())
        return;
    std::error_code ec;
    std::filesystem::remove(folder / L"mcp.json", ec);
}

void StartServer()
{
    const std::string token = ProcessToken();
    if (token.empty())
    {
        LOGF("Mcp", "Could not create an auth token; MCP server not started");
        return;
    }

    auto server = std::make_unique<httplib::Server>();
    server->new_task_queue = [] { return new httplib::ThreadPool(4); };
    server->set_payload_max_length(8 * 1024 * 1024);
    server->set_read_timeout(10, 0);
    server->set_write_timeout(10, 0);
    server->Post("/mcp", HandlePost);
    auto notAllowed = [](const httplib::Request&, httplib::Response& res)
    {
        res.status = 405;
        res.set_header("Allow", "POST");
    };
    server->Get("/mcp", notAllowed);
    server->Delete("/mcp", notAllowed);

    uint16_t bound = 0;
    for (uint16_t port = kFirstPort; port <= kLastPort; ++port)
    {
        if (server->bind_to_port("127.0.0.1", port))
        {
            bound = port;
            break;
        }
    }
    if (bound == 0)
    {
        LOGF("Mcp", "No free port in %u-%u; MCP server not started", kFirstPort, kLastPort);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_token = token;
        g_server = std::move(server);
    }
    g_port.store(bound);
    g_running.store(true);
    g_listenAlive.store(true);
    WriteInfoFile(bound);
    Health::SetComponent("MCP", true, "listening on 127.0.0.1");

    httplib::Server* raw = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        raw = g_server.get();
    }
    try
    {
        g_listenThread = std::thread(
            [raw]()
            {
                raw->listen_after_bind();
                g_listenAlive.store(false);
                LOGF("Mcp", "MCP listen loop returned");
            });
    }
    catch (const std::system_error& e)
    {
        // WatcherLoop runs in a detached thread; an uncaught exception here
        // would std::terminate the Roblox process. Roll back to a clean state
        // so the next watcher tick can retry.
        LOGF("Mcp", "Could not start MCP listen thread: %s", e.what());
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            g_server.reset();
        }
        g_listenAlive.store(false);
        g_running.store(false);
        g_port.store(0);
        DeleteInfoFile();
        Health::SetComponent("MCP", false, "listen thread start failed");
        return;
    }
    LOGF("Mcp", "MCP server listening on 127.0.0.1:%u", bound);
    EventLog::Emit("MCP start", "port=" + std::to_string(bound));
}

void WatcherLoop()
{
    uint64_t lastStartAttemptMs = 0;
    bool disabledReported = false;
    while (!g_watcherStop.load(std::memory_order_acquire) &&
           !Shared::ModuleUnloading.load(std::memory_order_acquire))
    {
        Health::Heartbeat("MCP");
        const bool want = FeatureGates::McpEnabled();
        const uint64_t now = GetTickCount64();
        if (want && (!g_running.load() || !g_listenAlive.load()))
        {
            disabledReported = false;
            if (g_running.load() && !g_listenAlive.load())
            {
                LOG_WARN("Mcp", "Listen loop died; restarting MCP server");
                StopServer();
            }
            if (now - lastStartAttemptMs >= 5000 || now < lastStartAttemptMs)
            {
                lastStartAttemptMs = now;
                StartServer();
            }
        }
        else if (!want && g_running.load())
        {
            disabledReported = false;
            StopServer();
        }
        else if (!want && !disabledReported)
        {
            disabledReported = true;
            Health::SetComponent("MCP", true, "disabled");
        }
        for (int i = 0; i < 10; ++i)
        {
            if (g_watcherStop.load(std::memory_order_acquire) ||
                Shared::ModuleUnloading.load(std::memory_order_acquire))
                break;
            Sleep(50);
        }
    }
    StopServer();
    if (!Shared::ModuleUnloading.load(std::memory_order_acquire))
        Health::SetComponent("MCP", true, "stopped");
}
} // namespace

void StopServer()
{
    httplib::Server* raw = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        raw = g_server.get();
    }
    if (raw)
        raw->stop();
    if (g_listenThread.joinable())
        g_listenThread.join();
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_server.reset();
    }
    const uint16_t stoppedPort = g_port.load();
    g_listenAlive.store(false);
    g_running.store(false);
    g_port.store(0);
    DeleteInfoFile();
    LOGF("Mcp", "MCP server stopped");
    if (stoppedPort != 0)
        EventLog::Emit("MCP stop", "port=" + std::to_string(stoppedPort));
}

void Initialize()
{
    std::lock_guard<std::mutex> lock(g_lifecycleMutex);
    if (g_watcherStarted.load(std::memory_order_acquire))
        return;
    g_watcherStop.store(false, std::memory_order_release);
    try
    {
        g_watcherThread = std::thread(WatcherLoop);
        g_watcherStarted.store(true, std::memory_order_release);
    }
    catch (const std::system_error& e)
    {
        LOGF("Mcp", "Could not start MCP watcher thread: %s", e.what());
        Health::SetComponent("MCP", false, "watcher thread start failed");
    }
}

void Shutdown()
{
    g_watcherStop.store(true, std::memory_order_release);
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lock(g_lifecycleMutex);
        if (g_watcherThread.joinable() && g_watcherThread.get_id() != std::this_thread::get_id())
            toJoin = std::move(g_watcherThread);
        g_watcherStarted.store(false, std::memory_order_release);
    }
    if (toJoin.joinable())
        toJoin.join();
    StopServer();
}

bool IsRunning()
{
    return g_running.load();
}

uint16_t Port()
{
    return g_port.load();
}

std::string Url()
{
    const uint16_t port = g_port.load();
    return port ? "http://127.0.0.1:" + std::to_string(port) + "/mcp" : std::string();
}

std::string ClientCommand()
{
    const uint16_t port = g_port.load();
    if (!port)
        return {};
    std::string token;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        token = g_token;
    }
    return "claude mcp add --transport http " + ServerName() + " " + Url() + " --header \"Authorization: Bearer " +
           token + "\"";
}
} // namespace Mcp
