#include "instance_manager.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "health.hpp"
#include "log.hpp"
#include "secure_file.hpp"
#include "execution_types.hpp"
#include "module_info.hpp"
#include "scheduler.hpp"

#include <WinSock2.h>

#include <Windows.h>

#include <WS2tcpip.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>

namespace
{
constexpr size_t kTokenLength = 32;
constexpr uint32_t kRequestMagic = 0x50445831u;
constexpr uint32_t kResponseMagic = 0x50445832u;
constexpr uint32_t kCommandExecute = 1u;
constexpr uint32_t kCommandPing = 2u;
constexpr uint32_t kMaxPayloadBytes = 64u * 1024u * 1024u;
constexpr uint32_t kMaxMessageBytes = 16u * 1024u;
constexpr uint32_t kMaxResponseMessageBytes = 64u * 1024u;
constexpr DWORD kServerRequestTimeoutMs = 5000;
constexpr DWORD kServerWaitTimeoutMs = 10000;
constexpr DWORD kRegistryHeartbeatMs = 1000;
constexpr size_t kMaxRecentRequests = 256;
constexpr int kMaxConcurrentConnections = 64;
constexpr wchar_t kRegistrationFileName[] = L"instance.json";

enum ResponseStatus : uint32_t
{
    kStatusSuccess = 0,
    kStatusFailed = 1,
    kStatusQueued = 2,
    kStatusRejected = 3,
};

constexpr uint32_t kStatusInFlight = 0xFFFFFFFFu;

std::atomic<int> g_activeConnections{0};

struct CachedResponse
{
    uint32_t status = kStatusFailed;
    std::string message;
};

struct ManagerState
{
    std::mutex mutex;
    Instances::InstanceInfo self;
    SOCKET listenSocket = INVALID_SOCKET;
    std::filesystem::path registryDir;
    std::filesystem::path selfPath;

    std::mutex recentMutex;
    std::unordered_map<uint64_t, CachedResponse> recent;
    std::deque<uint64_t> recentOrder;
};

std::atomic<bool> g_initialized{false};

ManagerState* State()
{
    static ManagerState* state = new ManagerState();
    return state;
}

uint64_t NowUnixMs()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

std::string HexU64(uint64_t value)
{
    char buffer[32]{};
    snprintf(buffer, sizeof(buffer), "%016llX", static_cast<unsigned long long>(value));
    return buffer;
}

uint64_t GetProcessStartStamp(HANDLE process)
{
    FILETIME creation{}, exitTime{}, kernel{}, user{};
    if (!process || !GetProcessTimes(process, &creation, &exitTime, &kernel, &user))
        return 0;
    ULARGE_INTEGER value{};
    value.LowPart = creation.dwLowDateTime;
    value.HighPart = creation.dwHighDateTime;
    return value.QuadPart;
}

std::string GenerateToken()
{
    static const char* const hex = "0123456789abcdef";
    std::random_device device;
    const uint64_t seed = (static_cast<uint64_t>(device()) << 32) ^ static_cast<uint64_t>(device()) ^
                          (static_cast<uint64_t>(GetCurrentProcessId()) << 16) ^ NowUnixMs();
    std::mt19937_64 rng(seed);
    std::string token;
    token.reserve(kTokenLength);
    for (size_t i = 0; i < kTokenLength; ++i)
        token.push_back(hex[rng() & 0xF]);
    return token;
}

std::string GenerateInstanceId(uint32_t pid, uint64_t createdMs, const std::string& token)
{
    char buffer[128]{};
    snprintf(buffer, sizeof(buffer), "pid_%lu_%llx_%.8s", static_cast<unsigned long>(pid),
             static_cast<unsigned long long>(createdMs), token.c_str());
    return buffer;
}

bool TokenMatches(const std::string& expected, const char* received)
{
    if (expected.size() != kTokenLength)
        return false;
    unsigned char difference = 0;
    for (size_t i = 0; i < kTokenLength; ++i)
        difference |= static_cast<unsigned char>(received[i]) ^ static_cast<unsigned char>(expected[i]);
    return difference == 0;
}

bool RecvExact(SOCKET socket, void* buffer, size_t size)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    size_t total = 0;
    char* out = static_cast<char*>(buffer);
    while (total < size)
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        const int received = recv(socket, out + total, static_cast<int>(size - total), 0);
        if (received <= 0)
            return false;
        total += static_cast<size_t>(received);
    }
    return true;
}

bool SendExact(SOCKET socket, const void* buffer, size_t size)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    size_t total = 0;
    const char* in = static_cast<const char*>(buffer);
    while (total < size)
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        const int sent = send(socket, in + total, static_cast<int>(size - total), 0);
        if (sent <= 0)
            return false;
        total += static_cast<size_t>(sent);
    }
    return true;
}

void AppendBE32(std::string& out, uint32_t value)
{
    out.push_back(static_cast<char>((value >> 24) & 0xFF));
    out.push_back(static_cast<char>((value >> 16) & 0xFF));
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
    out.push_back(static_cast<char>(value & 0xFF));
}

void AppendBE64(std::string& out, uint64_t value)
{
    for (int shift = 56; shift >= 0; shift -= 8)
        out.push_back(static_cast<char>((value >> shift) & 0xFF));
}

bool ReadBE32(SOCKET socket, uint32_t& out)
{
    unsigned char bytes[4]{};
    if (!RecvExact(socket, bytes, sizeof(bytes)))
        return false;
    out = (static_cast<uint32_t>(bytes[0]) << 24) | (static_cast<uint32_t>(bytes[1]) << 16) |
          (static_cast<uint32_t>(bytes[2]) << 8) | static_cast<uint32_t>(bytes[3]);
    return true;
}

bool ReadBE64(SOCKET socket, uint64_t& out)
{
    unsigned char bytes[8]{};
    if (!RecvExact(socket, bytes, sizeof(bytes)))
        return false;
    uint64_t value = 0;
    for (unsigned char byte : bytes)
        value = (value << 8) | byte;
    out = value;
    return true;
}

void SetSocketTimeouts(SOCKET socket, DWORD recvTimeoutMs, DWORD sendTimeoutMs)
{
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recvTimeoutMs), sizeof(recvTimeoutMs));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeoutMs), sizeof(sendTimeoutMs));
}

std::filesystem::path GetRegistryDirectory()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    if (len > 0 && len < MAX_PATH)
        return std::filesystem::path(buffer) / L"Runtime" / L"instances";

    wchar_t temp[MAX_PATH]{};
    const DWORD tempLen = GetTempPathW(MAX_PATH, temp);
    if (tempLen > 0 && tempLen < MAX_PATH)
        return std::filesystem::path(temp) / L"Runtime" / L"instances";
    return std::filesystem::path(L"Runtime") / L"instances";
}

bool WriteRegistration(ManagerState& state)
{
    Instances::InstanceInfo self;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        self = state.self;
    }
    if (self.port == 0 || state.selfPath.empty())
        return false;

    nlohmann::json json;
    json["id"] = self.id;
    json["pid"] = self.pid;
    json["port"] = self.port;
    json["token"] = self.token;
    json["created_ms"] = std::to_string(self.createdMs);
    json["process_start"] = HexU64(self.processStart);
    json["username"] = self.username;
    json["place_id"] = std::to_string(self.placeId);
    json["job_id"] = self.jobId;
    json["version"] = ModuleInfo::Version;
    return SecureFile::WritePrivateFileAtomic(state.selfPath, json.dump());
}

void RemoveStaleRegistrationFiles(const std::filesystem::path& registryDir, const std::filesystem::path& keep)
{
    std::error_code ec;
    std::filesystem::directory_iterator it(registryDir, ec);
    const std::filesystem::directory_iterator end;
    if (ec)
        return;
    while (it != end)
    {
        std::error_code entryError;
        if (it->is_regular_file(entryError) && it->path().extension() == L".json" && it->path() != keep)
            DeleteFileW(it->path().c_str());
        it.increment(ec);
        if (ec)
            break;
    }
}

void RegistrationHeartbeatLoop(ManagerState* state)
{
    while (true)
    {
        Health::Heartbeat("Instances");
        try
        {
            if (!state->selfPath.empty() && state->listenSocket != INVALID_SOCKET)
            {
                const DWORD attributes = GetFileAttributesW(state->selfPath.c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES)
                    WriteRegistration(*state);
            }
        }
        catch (...)
        {
        }
        Sleep(kRegistryHeartbeatMs);
    }
}

std::pair<uint32_t, std::string> ExecuteOnLocalInstanceImpl(const std::string& script)
{
    struct WaitState
    {
        std::mutex mutex;
        std::condition_variable condition;
        bool done = false;
        Execution::Result result;
    };

    auto wait = std::make_shared<WaitState>();
    try
    {
        task_scheduler::RequestExecutionTracked(script,
                                                [wait](const Execution::Result& result)
                                                {
                                                    {
                                                        std::lock_guard<std::mutex> lock(wait->mutex);
                                                        wait->result = result;
                                                        wait->done = true;
                                                    }
                                                    wait->condition.notify_all();
                                                });
    }
    catch (...)
    {
        return {kStatusFailed, "Could not queue execution"};
    }

    Execution::Result result;
    {
        std::unique_lock<std::mutex> lock(wait->mutex);
        if (!wait->condition.wait_for(lock, std::chrono::milliseconds(kServerWaitTimeoutMs),
                                      [&wait] { return wait->done; }))
            return {kStatusQueued, "Queued (waiting for game thread)"};
        result = wait->result;
    }

    switch (result.code)
    {
    case Execution::ResultCode::Success:
        return {kStatusSuccess, "Compiled and scheduled"};
    case Execution::ResultCode::CompileFailed:
        return {kStatusFailed, "Compile error: " + (result.error.empty() ? "compilation failed" : result.error)};
    case Execution::ResultCode::LoadFailed:
        return {kStatusFailed, "Load error: " + (result.error.empty() ? "bytecode load failed" : result.error)};
    case Execution::ResultCode::RuntimeFailed:
        return {kStatusFailed, "Execution error: " + (result.error.empty() ? "execution failed" : result.error)};
    case Execution::ResultCode::Cancelled:
        return {kStatusFailed, "Cancelled: " + (result.error.empty() ? "execution cancelled" : result.error)};
    case Execution::ResultCode::InvalidState:
        return {kStatusFailed,
                "Execution unavailable: " + (result.error.empty() ? "Lua state unavailable" : result.error)};
    }
    return {kStatusFailed, "Unknown execution result"};
}

std::pair<uint32_t, std::string> ExecuteOnLocalInstance(const std::string& script)
{
    try
    {
        return ExecuteOnLocalInstanceImpl(script);
    }
    catch (const std::exception& error)
    {
        return {kStatusFailed, std::string("Execution request failed: ") + error.what()};
    }
    catch (...)
    {
        return {kStatusFailed, "Execution request failed"};
    }
}

bool SendControlResponse(SOCKET socket, uint64_t requestId, uint32_t status, std::string message)
{
    if (message.size() > kMaxMessageBytes)
        message.resize(kMaxMessageBytes);

    std::string response;
    response.reserve(4 + 8 + 4 + 4 + message.size());
    AppendBE32(response, kResponseMagic);
    AppendBE64(response, requestId);
    AppendBE32(response, status);
    AppendBE32(response, static_cast<uint32_t>(message.size()));
    response.append(message);
    return SendExact(socket, response.data(), response.size());
}

void HandleControlConnectionImpl(ManagerState* state, SOCKET client)
{
    struct ConnectionGuard
    {
        SOCKET socket;
        ~ConnectionGuard()
        {
            if (socket != INVALID_SOCKET)
                closesocket(socket);
            g_activeConnections.fetch_sub(1, std::memory_order_relaxed);
        }
    } guard{client};

    SetSocketTimeouts(client, kServerRequestTimeoutMs, kServerRequestTimeoutMs);

    Instances::InstanceInfo self;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        self = state->self;
    }

    char receivedToken[kTokenLength]{};
    if (!RecvExact(client, receivedToken, sizeof(receivedToken)))
        return;
    if (!TokenMatches(self.token, receivedToken))
    {
        LOGF("Instances", "Rejected control connection with a bad token");
        return;
    }

    uint32_t magic = 0;
    uint32_t command = 0;
    uint64_t requestId = 0;
    uint32_t payloadLength = 0;
    if (!ReadBE32(client, magic) || magic != kRequestMagic)
        return;
    if (!ReadBE32(client, command) || !ReadBE64(client, requestId) || !ReadBE32(client, payloadLength))
        return;

    if (command == kCommandPing)
    {
        if (payloadLength != 0)
        {
            SendControlResponse(client, requestId, kStatusRejected, "Ping takes no payload");
            return;
        }
        nlohmann::json info;
        info["ok"] = true;
        info["instanceId"] = self.id;
        info["pid"] = self.pid;
        info["port"] = self.port;
        info["version"] = ModuleInfo::Version;
        SendControlResponse(client, requestId, kStatusSuccess, info.dump());
        return;
    }
    if (command != kCommandExecute)
    {
        SendControlResponse(client, requestId, kStatusRejected, "Unsupported command");
        return;
    }
    if (payloadLength == 0)
    {
        SendControlResponse(client, requestId, kStatusFailed, "Empty script");
        return;
    }
    if (payloadLength > kMaxPayloadBytes)
    {
        SendControlResponse(client, requestId, kStatusFailed, "Script exceeds 64 MB limit");
        return;
    }

    std::string payload(payloadLength, '\0');
    if (!RecvExact(client, payload.data(), payload.size()))
        return;

    uint32_t status = kStatusFailed;
    std::string message;
    bool duplicate = false;
    {
        std::lock_guard<std::mutex> lock(state->recentMutex);
        const auto existing = state->recent.find(requestId);
        if (existing != state->recent.end())
        {
            duplicate = true;
            status = existing->second.status;
            message = existing->second.message;
            if (status == kStatusInFlight)
            {
                status = kStatusRejected;
                message = "Duplicate request ignored (already in progress)";
            }
        }
        else
        {
            state->recent.emplace(requestId, CachedResponse{kStatusInFlight, {}});
            state->recentOrder.push_back(requestId);
            while (state->recentOrder.size() > kMaxRecentRequests)
            {
                state->recent.erase(state->recentOrder.front());
                state->recentOrder.pop_front();
            }
        }
    }

    if (!duplicate)
    {
        const auto result = ExecuteOnLocalInstance(payload);
        status = result.first;
        message = result.second;
        std::lock_guard<std::mutex> lock(state->recentMutex);
        const auto entry = state->recent.find(requestId);
        if (entry != state->recent.end())
        {
            entry->second.status = status;
            entry->second.message = message;
        }
    }

    SendControlResponse(client, requestId, status, message);
}

void HandleControlConnection(ManagerState* state, SOCKET client)
{
    try
    {
        HandleControlConnectionImpl(state, client);
    }
    catch (const std::exception& error)
    {
        LOGF("Instances", "Control request failed: %s", error.what());
    }
    catch (...)
    {
        LOGF("Instances", "Control request failed with an unknown exception");
    }
}

void ControlServerLoop(ManagerState* state)
{
    SOCKET listenSocket = state->listenSocket;
    while (true)
    {
        Health::Heartbeat("Instances");
        SOCKET client = accept(listenSocket, nullptr, nullptr);
        if (client != INVALID_SOCKET)
        {
            BOOL noDelay = TRUE;
            setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
        }
        if (client == INVALID_SOCKET)
        {
            const int errorCode = WSAGetLastError();
            if (errorCode == WSAENOTSOCK || errorCode == WSAEINVAL || errorCode == WSAEBADF)
            {
                closesocket(listenSocket);
                listenSocket = INVALID_SOCKET;
                while (listenSocket == INVALID_SOCKET)
                {
                    Sleep(1000);
                    Health::Heartbeat("Instances");
                    sockaddr_in address{};
                    address.sin_family = AF_INET;
                    address.sin_port = 0;
                    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                    SOCKET fresh = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                    if (fresh == INVALID_SOCKET)
                        continue;
                    BOOL exclusive = TRUE;
                    setsockopt(fresh, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                               sizeof(exclusive));
                    if (bind(fresh, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
                        listen(fresh, SOMAXCONN) == SOCKET_ERROR)
                    {
                        closesocket(fresh);
                        continue;
                    }
                    sockaddr_in bound{};
                    int boundLength = sizeof(bound);
                    if (getsockname(fresh, reinterpret_cast<sockaddr*>(&bound), &boundLength) == SOCKET_ERROR)
                    {
                        closesocket(fresh);
                        continue;
                    }
                    listenSocket = fresh;
                    {
                        std::lock_guard<std::mutex> lock(state->mutex);
                        state->listenSocket = listenSocket;
                        state->self.port = ntohs(bound.sin_port);
                    }
                    WriteRegistration(*state);
                    LOGF("Instances", "Control listener recreated on %s:%u", ModuleInfo::CommHost,
                         static_cast<unsigned>(state->self.port));
                    Health::SetComponent("Instances", true, "control listener recreated");
                }
                continue;
            }
            Sleep(50);
            continue;
        }

        if (g_activeConnections.fetch_add(1, std::memory_order_relaxed) >= kMaxConcurrentConnections)
        {
            g_activeConnections.fetch_sub(1, std::memory_order_relaxed);
            closesocket(client);
            continue;
        }

        try
        {
            std::thread(HandleControlConnection, state, client).detach();
        }
        catch (...)
        {
            g_activeConnections.fetch_sub(1, std::memory_order_relaxed);
            closesocket(client);
        }
    }
}

void InitializeImpl()
{
    ManagerState& state = *State();

    WSADATA wsa{};
    const bool winsockReady = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    if (!winsockReady)
        LOGF("Instances", "WSAStartup failed; control server disabled");

    state.registryDir = GetRegistryDirectory();
    {
        std::error_code ec;
        std::filesystem::create_directories(state.registryDir, ec);
        if (ec)
            LOGF("Instances", "Could not create registration directory: %s", ec.message().c_str());
    }
    state.selfPath = state.registryDir / kRegistrationFileName;

    Instances::InstanceInfo self;
    self.pid = GetCurrentProcessId();
    self.createdMs = NowUnixMs();
    self.processStart = GetProcessStartStamp(GetCurrentProcess());
    self.token = GenerateToken();
    self.id = GenerateInstanceId(self.pid, self.createdMs, self.token);
    self.isSelf = true;

    SOCKET listenSocket = INVALID_SOCKET;
    if (winsockReady)
    {
        listenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listenSocket != INVALID_SOCKET)
        {
            BOOL exclusive = TRUE;
            setsockopt(listenSocket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                       sizeof(exclusive));
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_port = 0;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

            if (bind(listenSocket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
                listen(listenSocket, SOMAXCONN) == SOCKET_ERROR)
            {
                LOGF("Instances", "Control socket bind/listen failed: %d", WSAGetLastError());
                closesocket(listenSocket);
                listenSocket = INVALID_SOCKET;
            }
            else
            {
                sockaddr_in bound{};
                int boundLength = sizeof(bound);
                if (getsockname(listenSocket, reinterpret_cast<sockaddr*>(&bound), &boundLength) == SOCKET_ERROR)
                {
                    LOGF("Instances", "getsockname failed: %d", WSAGetLastError());
                    closesocket(listenSocket);
                    listenSocket = INVALID_SOCKET;
                }
                else
                {
                    self.port = ntohs(bound.sin_port);
                }
            }
        }
        else
        {
            LOGF("Instances", "Control socket creation failed: %d", WSAGetLastError());
        }
    }

    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.self = std::move(self);
        state.listenSocket = listenSocket;
    }

    if (state.self.port != 0)
    {
        RemoveStaleRegistrationFiles(state.registryDir, state.selfPath);
        if (WriteRegistration(state))
            LOGF("Instances", "Registered %s pid=%lu control=%s:%u", state.self.id.c_str(),
                 static_cast<unsigned long>(state.self.pid), ModuleInfo::CommHost,
                 static_cast<unsigned>(state.self.port));
        else
            LOGF("Instances", "Could not write registration file");
    }
    else
    {
        LOGF("Instances", "Running without a control listener; local execution remains available");
    }

    if (state.listenSocket != INVALID_SOCKET)
    {
        std::thread(ControlServerLoop, &state).detach();
        Health::SetComponent("Instances", true, "control listener ready");
    }
    else
    {
        Health::SetComponent("Instances", true, "registry only (no control listener)");
    }
    std::thread(RegistrationHeartbeatLoop, &state).detach();

    g_initialized.store(true, std::memory_order_release);
}
}

namespace Instances
{
void Initialize()
{
    static std::once_flag once;
    std::call_once(once, []() { InitializeImpl(); });
}

bool IsInitialized()
{
    return g_initialized.load(std::memory_order_acquire);
}

InstanceInfo GetSelf()
{
    ManagerState& state = *State();
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.self;
}

void UpdateSelfSession(const std::string& username, uint64_t placeId, const std::string& jobId)
{
    if (!IsInitialized())
        Initialize();
    ManagerState& state = *State();
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.self.username != username || state.self.placeId != placeId || state.self.jobId != jobId)
        {
            state.self.username = username;
            state.self.placeId = placeId;
            state.self.jobId = jobId;
            changed = true;
        }
    }
    if (changed)
        WriteRegistration(state);
}
}
