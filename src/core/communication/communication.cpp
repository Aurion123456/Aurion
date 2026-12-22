#include "core/communication/communication.hpp"

#include "core/diagnostics/health.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/module_info.hpp"
#include "core/roblox/security/xorstr.hpp"
#include "core/scheduler/scheduler.hpp"

#pragma comment(lib, "advapi32.lib")

#include <sddl.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace
{
// 32 hex characters, written next to the crash logs so only this user's tools
// can find it. The console/libcurl path is deliberately not used.
constexpr size_t kTokenBytes = 32;
constexpr int kMaxActiveClients = 64;
constexpr size_t kMaxScriptBytes = 8 * 1024 * 1024;

std::string g_token;

std::string GenerateToken()
{
    static const char* const hex = "0123456789abcdef";
    std::random_device device;
    std::string token;
    token.reserve(kTokenBytes);
    for (size_t index = 0; index < kTokenBytes; ++index)
        token += hex[device() & 0xF];
    return token;
}

void WriteTokenFile(const std::string& token)
{
    if (token.size() != kTokenBytes)
        return;

    char appdata[MAX_PATH]{};
    if (!GetEnvironmentVariableA("LOCALAPPDATA", appdata, MAX_PATH) || appdata[0] == '\0')
        return;

    const std::string folder = std::string(appdata) + XORSTR("\\Aurion");
    if (!CreateDirectoryA(folder.c_str(), nullptr))
    {
        const DWORD dirError = GetLastError();
        if (dirError != ERROR_ALREADY_EXISTS)
        {
            LOGF("Communication", "Could not create token directory: %d", dirError);
            return;
        }
    }

    const std::string path = folder + XORSTR("\\port.token");
    // Replace the file so the protected DACL below also applies to upgrades
    // from older builds that created it with inherited permissions.
    DeleteFileA(path.c_str());

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    SECURITY_ATTRIBUTES* attributesPtr = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorA("D:P(A;;FA;;;OW)(A;;FA;;;SY)", SDDL_REVISION_1,
                                                             &descriptor, nullptr))
    {
        attributes.lpSecurityDescriptor = descriptor;
        attributesPtr = &attributes;
    }

    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, attributesPtr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (descriptor)
        LocalFree(descriptor);
    if (file == INVALID_HANDLE_VALUE)
    {
        LOGF("Communication", "Could not write token file: %d", GetLastError());
        return;
    }

    DWORD written = 0;
    const bool wroteAll = WriteFile(file, token.data(), static_cast<DWORD>(token.size()), &written, nullptr) != 0 &&
                          written == token.size();
    const bool flushed = wroteAll && FlushFileBuffers(file) != 0;
    const bool closed = CloseHandle(file) != 0;
    if (!wroteAll || !flushed || !closed)
    {
        LOGF("Communication", "Could not write token file completely: %d", GetLastError());
        DeleteFileA(path.c_str());
    }
}

bool TokenMatches(const char* received, const std::string& expected)
{
    if (expected.size() != kTokenBytes)
        return false;

    unsigned char difference = 0;
    for (size_t index = 0; index < kTokenBytes; ++index)
        difference |= static_cast<unsigned char>(received[index]) ^ static_cast<unsigned char>(expected[index]);
    return difference == 0;
}

SOCKET CreateListenerSocket(std::string& outError)
{
    addrinfo hints{};
    addrinfo* result = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;

    if (getaddrinfo(ModuleInfo::CommHost, ModuleInfo::CommPort, &hints, &result) != 0)
    {
        outError = "getaddrinfo failed";
        return INVALID_SOCKET;
    }

    SOCKET listenSocket = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (listenSocket == INVALID_SOCKET)
    {
        outError = "socket creation failed";
        freeaddrinfo(result);
        return INVALID_SOCKET;
    }

    // No SO_REUSEADDR: it would let another local process take the port first
    // and speak for the module.
    if (bind(listenSocket, result->ai_addr, static_cast<int>(result->ai_addrlen)) == SOCKET_ERROR)
    {
        char detail[96]{};
        snprintf(detail, sizeof(detail), "bind failed (WSA %d)", WSAGetLastError());
        outError = detail;
        closesocket(listenSocket);
        freeaddrinfo(result);
        return INVALID_SOCKET;
    }

    freeaddrinfo(result);
    if (listen(listenSocket, SOMAXCONN) == SOCKET_ERROR)
    {
        char detail[96]{};
        snprintf(detail, sizeof(detail), "listen failed (WSA %d)", WSAGetLastError());
        outError = detail;
        closesocket(listenSocket);
        return INVALID_SOCKET;
    }

    // Non-blocking accept: a client that resets between select() and accept()
    // must not leave the server thread stuck in accept() past shutdown.
    u_long nonBlocking = 1;
    ioctlsocket(listenSocket, FIONBIO, &nonBlocking);
    return listenSocket;
}
} // namespace

bool ReadExactSocket(SOCKET Socket, void* Buffer, size_t Size, ULONGLONG deadlineTick)
{
    size_t Total = 0;
    char* Out = static_cast<char*>(Buffer);
    while (Total < Size)
    {
        if (GetTickCount64() >= deadlineTick)
            return false;
        int Received = recv(Socket, Out + Total, static_cast<int>(Size - Total), 0);
        if (Received <= 0)
            return false;

        Total += static_cast<size_t>(Received);
    }

    return true;
}

void TcpServer()
{
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        Health::SetComponent("Communication", false, "WSAStartup failed");
        return;
    }

    std::string error;
    SOCKET ListenSocket = CreateListenerSocket(error);
    if (ListenSocket == INVALID_SOCKET)
    {
        LOGF("Communication", "TCP listener unavailable: %s (legacy server disabled)", error.c_str());
        Health::SetComponent("Communication", false, error);
        WSACleanup();
        return;
    }

    // Only publish the legacy shared token after this instance owns the fixed
    // port. A second injected client fails the bind above and must never
    // overwrite the first client's token; it is reachable through its
    // per-instance control channel registered by Instances::Initialize().
    g_token = GenerateToken();
    WriteTokenFile(g_token);
    Health::SetComponent("Communication", true, "listening on 127.0.0.1:6969");

    LOGF("Communication", "Listening on %s:%s", ModuleInfo::CommHost, ModuleInfo::CommPort);

    struct WorkerEntry
    {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<WorkerEntry> workers;
    workers.reserve(kMaxActiveClients);
    auto reapWorkers = [&workers](bool joinAll)
    {
        for (auto it = workers.begin(); it != workers.end();)
        {
            if (joinAll || it->done->load(std::memory_order_acquire))
            {
                if (it->thread.joinable())
                    it->thread.join();
                it = workers.erase(it);
            }
            else
            {
                ++it;
            }
        }
    };

    auto activeClients = std::make_shared<std::atomic<int>>(0);
    while (!Shared::ModuleUnloading.load(std::memory_order_acquire))
    {
        Health::Heartbeat("Communication");
        reapWorkers(false);

        if (ListenSocket == INVALID_SOCKET)
        {
            Sleep(1000);
            if (Shared::ModuleUnloading.load(std::memory_order_acquire))
                break;
            Health::Heartbeat("Communication");
            ListenSocket = CreateListenerSocket(error);
            if (ListenSocket == INVALID_SOCKET)
            {
                Health::SetComponent("Communication", false, "listener recreate failed: " + error);
                continue;
            }
            Health::SetComponent("Communication", true, "listening on 127.0.0.1:6969");
            LOGF("Communication", "Listener recreated on %s:%s", ModuleInfo::CommHost, ModuleInfo::CommPort);
        }

        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(ListenSocket, &readSet);
        timeval waitTime{0, 250 * 1000};
        const int ready = select(0, &readSet, nullptr, nullptr, &waitTime);
        if (ready == SOCKET_ERROR)
        {
            const int errorCode = WSAGetLastError();
            if (errorCode == WSAEINTR)
                continue;
            LOGF("Communication", "select failed (WSA %d); recreating listener", errorCode);
            closesocket(ListenSocket);
            ListenSocket = INVALID_SOCKET;
            Health::SetComponent("Communication", false, "select failed; recreating listener");
            continue;
        }
        if (ready == 0)
            continue;

        SOCKET ClientSocket = accept(ListenSocket, nullptr, nullptr);
        if (ClientSocket == INVALID_SOCKET)
        {
            const int errorCode = WSAGetLastError();
            if (errorCode == WSAENOTSOCK || errorCode == WSAEINVAL || errorCode == WSAEBADF)
            {
                closesocket(ListenSocket);
                ListenSocket = INVALID_SOCKET;
                Health::SetComponent("Communication", false, "listener invalid; recreating");
            }
            else if (errorCode != WSAEWOULDBLOCK)
            {
                Sleep(50);
            }
            continue;
        }

        if (activeClients->load(std::memory_order_acquire) >= kMaxActiveClients)
        {
            closesocket(ClientSocket);
            continue;
        }
        std::shared_ptr<std::atomic<bool>> done;
        try
        {
            done = std::make_shared<std::atomic<bool>>(false);
        }
        catch (...)
        {
            closesocket(ClientSocket);
            continue;
        }
        activeClients->fetch_add(1, std::memory_order_acq_rel);
        try
        {
            // Default-construct the entry before starting the thread: if
            // emplace_back throws, no joinable temporary std::thread is destroyed.
            workers.emplace_back();
        }
        catch (...)
        {
            activeClients->fetch_sub(1, std::memory_order_acq_rel);
            closesocket(ClientSocket);
            continue;
        }
        workers.back().done = done;
        const std::string expectedToken = g_token;
        try
        {
            workers.back().thread = std::thread(
                [ClientSocket, activeClients, done, expectedToken]()
                {
                        struct FinishGuard
                        {
                            std::shared_ptr<std::atomic<int>> counter;
                            std::shared_ptr<std::atomic<bool>> finished;
                            ~FinishGuard()
                            {
                                counter->fetch_sub(1, std::memory_order_acq_rel);
                                finished->store(true, std::memory_order_release);
                            }
                        } finish{activeClients, done};
                        struct SocketGuard
                        {
                            SOCKET socket;
                            ~SocketGuard()
                            {
                                closesocket(socket);
                            }
                        } socketGuard{ClientSocket};

                        try
                        {
                            const DWORD rcvTimeoutMs = 3000;
                            setsockopt(socketGuard.socket, SOL_SOCKET, SO_RCVTIMEO,
                                       reinterpret_cast<const char*>(&rcvTimeoutMs), sizeof(rcvTimeoutMs));
                            const ULONGLONG deadline = GetTickCount64() + 10000;

                            char ReceivedToken[kTokenBytes]{};
                            if (!ReadExactSocket(socketGuard.socket, ReceivedToken, sizeof(ReceivedToken), deadline) ||
                                !TokenMatches(ReceivedToken, expectedToken))
                            {
                                return;
                            }

                            uint32_t NetLen = 0;
                            if (!ReadExactSocket(socketGuard.socket, &NetLen, sizeof(NetLen), deadline))
                                return;

                            const uint32_t ScriptLen = ntohl(NetLen);
                            if (ScriptLen == 0 || ScriptLen > kMaxScriptBytes)
                                return;

                            std::vector<char> Buffer(ScriptLen);
                            if (!ReadExactSocket(socketGuard.socket, Buffer.data(), ScriptLen, deadline))
                                return;

                            if (Shared::ModuleUnloading.load(std::memory_order_acquire))
                                return;

                            std::string Script(Buffer.data(), Buffer.size());
                            task_scheduler::RequestExecution(std::move(Script));
                        }
                        catch (...)
                        {
                            // Never let a worker exception escape into std::terminate.
                        }
                    });
        }
        catch (...)
        {
            workers.pop_back();
            activeClients->fetch_sub(1, std::memory_order_acq_rel);
            closesocket(ClientSocket);
        }
    }

    if (ListenSocket != INVALID_SOCKET)
        closesocket(ListenSocket);
    reapWorkers(true);
    WSACleanup();
}
void Communication::Initialize()
{
    try
    {
        std::thread(
            []()
            {
                try
                {
                    TcpServer();
                }
                catch (const std::exception& error)
                {
                    LOGF("Communication", "TCP server exited via exception: %s", error.what());
                }
                catch (...)
                {
                    LOGF("Communication", "TCP server exited via unknown exception");
                }
            })
            .detach();
    }
    catch (const std::exception& error)
    {
        LOGF("Communication", "Could not start TCP server thread: %s", error.what());
    }
    catch (...)
    {
        LOGF("Communication", "Could not start TCP server thread");
    }
}
