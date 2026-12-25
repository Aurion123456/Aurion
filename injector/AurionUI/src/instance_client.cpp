#include <WinSock2.h>
#include <WS2tcpip.h>

#include "instance_client.hpp"

#include "text_util.hpp"

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <unordered_set>

namespace
{
constexpr size_t kTokenLength = 32;
constexpr uint32_t kRequestMagic = 0x50445831u;  // "PDX1"
constexpr uint32_t kResponseMagic = 0x50445832u; // "PDR1"
constexpr uint32_t kCommandExecute = 1u;
constexpr uint32_t kCommandPing = 2u;
constexpr size_t kMaxPayloadBytes = 64u * 1024u * 1024u; // matches module cap + 64 MB script file-read cap
constexpr size_t kMaxResponseMessageBytes = 64u * 1024u;
constexpr size_t kMaxRegistryFileBytes = 64u * 1024u;
constexpr size_t kMaxRegistryFiles = 1024;
constexpr DWORD kConnectTimeoutMs = 2500;
constexpr DWORD kIoTimeoutMs = 14000;
constexpr DWORD kSendTimeoutMs = 5000;
constexpr uint16_t kLegacyPort = 7799;

std::string WsaErrorText(int code)
{
    switch (code)
    {
    case WSAETIMEDOUT:
        return "timed out";
    case WSAECONNREFUSED:
        return "connection refused";
    case WSAECONNRESET:
        return "connection reset";
    case WSAENETUNREACH:
        return "network unreachable";
    case WSAEHOSTUNREACH:
        return "host unreachable";
    case WSAEWOULDBLOCK:
        return "would block";
    case WSAENOTSOCK:
        return "not a socket";
    case WSAEADDRINUSE:
        return "address in use";
    case WSAEACCES:
        return "access denied";
    default:
        break;
    }
    return Win32ErrorText(static_cast<DWORD>(code));
}

std::wstring LocalAppDataAurion()
{
    wchar_t local_app_data[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data, MAX_PATH);
    if (length > 0 && length < MAX_PATH)
        return (std::filesystem::path(local_app_data) / L"Aurion").wstring();
    return L"Aurion";
}

// The Orion-fork Module.dll registers under %LOCALAPPDATA%\Orion instead;
// enumerateInstances scans both registries so either module is targetable.
std::wstring LocalAppDataOrion()
{
    wchar_t local_app_data[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data, MAX_PATH);
    if (length > 0 && length < MAX_PATH)
        return (std::filesystem::path(local_app_data) / L"Orion").wstring();
    return L"Orion";
}

bool ReadSmallFile(const std::wstring& path, size_t max_bytes, std::string& out)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || static_cast<uint64_t>(size.QuadPart) > max_bytes)
    {
        CloseHandle(file);
        return false;
    }
    out.resize(static_cast<size_t>(size.QuadPart));
    size_t total = 0;
    bool ok = true;
    while (total < out.size())
    {
        DWORD read = 0;
        if (!ReadFile(file, out.data() + total, static_cast<DWORD>(out.size() - total), &read, nullptr) || read == 0)
        {
            ok = false;
            break;
        }
        total += read;
    }
    CloseHandle(file);
    return ok;
}

uint64_t ParseDecimalU64(const std::string& text)
{
    uint64_t value = 0;
    for (const char c : text)
    {
        if (c < '0' || c > '9')
            return 0;
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (value > (UINT64_MAX - digit) / 10)
            return 0;
        value = value * 10 + digit;
    }
    return value;
}

uint64_t ParseHexU64(const std::string& text)
{
    size_t index = 0;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        index = 2;
    if (index >= text.size() || text.size() - index > 16)
        return 0;
    uint64_t value = 0;
    for (; index < text.size(); ++index)
    {
        const char c = text[index];
        uint64_t digit = 0;
        if (c >= '0' && c <= '9')
            digit = static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = static_cast<uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = static_cast<uint64_t>(c - 'A' + 10);
        else
            return 0;
        value = (value << 4) | digit;
    }
    return value;
}

std::string JsonText(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end())
        return {};
    if (it->is_string())
        return it->get<std::string>();
    if (it->is_number_unsigned())
        return std::to_string(it->get<uint64_t>());
    if (it->is_number_integer())
        return std::to_string(it->get<int64_t>());
    return {};
}

bool JsonU32(const nlohmann::json& object, const char* key, uint32_t& out)
{
    const auto it = object.find(key);
    if (it == object.end())
        return false;
    if (it->is_number_unsigned())
    {
        const uint64_t value = it->get<uint64_t>();
        if (value > UINT32_MAX)
            return false;
        out = static_cast<uint32_t>(value);
        return true;
    }
    if (it->is_number_integer())
    {
        const int64_t value = it->get<int64_t>();
        if (value < 0 || value > UINT32_MAX)
            return false;
        out = static_cast<uint32_t>(value);
        return true;
    }
    if (it->is_string())
    {
        const std::string text = it->get<std::string>();
        const uint64_t value = ParseDecimalU64(text);
        if (value == 0 || value > UINT32_MAX)
            return false;
        out = static_cast<uint32_t>(value);
        return true;
    }
    return false;
}

bool IsInstanceProcessAlive(uint32_t pid, uint64_t expected_start)
{
    if (pid == 0)
        return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
    {
        // Access denied means the process exists but belongs to a higher
        // integrity level; the module treats that as alive too.
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    DWORD exit_code = 0;
    bool alive = GetExitCodeProcess(process, &exit_code) && exit_code == STILL_ACTIVE;
    if (alive && expected_start != 0)
    {
        FILETIME creation{}, exit_time{}, kernel{}, user{};
        if (GetProcessTimes(process, &creation, &exit_time, &kernel, &user))
        {
            ULARGE_INTEGER value{};
            value.LowPart = creation.dwLowDateTime;
            value.HighPart = creation.dwHighDateTime;
            if (value.QuadPart != 0 && value.QuadPart != expected_start)
                alive = false; // PID was recycled by another process
        }
    }
    CloseHandle(process);
    return alive;
}

bool ParseRegistration(const std::string& content, InstanceRecord& out)
{
    const nlohmann::json json = nlohmann::json::parse(content, nullptr, false);
    if (json.is_discarded() || !json.is_object())
        return false;

    InstanceRecord info;
    info.id = JsonText(json, "id");
    uint32_t pid = 0;
    uint32_t port = 0;
    if (!JsonU32(json, "pid", pid) || !JsonU32(json, "port", port))
        return false;
    info.pid = pid;
    if (port == 0 || port > 65535)
        return false;
    info.port = static_cast<uint16_t>(port);
    info.token = JsonText(json, "token");
    info.createdMs = ParseDecimalU64(JsonText(json, "created_ms"));
    if (json.contains("process_start"))
    {
        const auto& psJson = json["process_start"];
        if (psJson.is_number_unsigned())
            info.processStart = psJson.get<uint64_t>();
        else if (psJson.is_number_integer())
            info.processStart = static_cast<uint64_t>(psJson.get<int64_t>());
        else
            info.processStart = ParseHexU64(JsonText(json, "process_start"));
    }
    info.username = JsonText(json, "username");
    info.placeId = JsonText(json, "place_id");
    info.jobId = JsonText(json, "job_id");
    info.version = JsonText(json, "version");

    // createdMs/processStart may legitimately be 0 ("unknown"): the alive
    // check already skips the PID-reuse comparison for a 0 stamp, so don't
    // silently drop otherwise-valid registrations over them.
    if (info.id.empty() || info.id.size() > 128 || info.pid == 0 || info.token.size() != kTokenLength)
        return false;
    out = std::move(info);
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

uint64_t NextRequestId()
{
    static std::atomic<uint64_t> sequence{1};
    static const uint64_t seed = []
    {
        std::random_device device;
        const uint64_t ticks = static_cast<uint64_t>(GetTickCount64());
        return (static_cast<uint64_t>(device()) << 32) ^ static_cast<uint64_t>(device()) ^ ticks;
    }();
    uint64_t id = seed ^ (sequence.fetch_add(1, std::memory_order_relaxed) * 0x9E3779B97F4A7C15ull);
    id ^= static_cast<uint64_t>(GetCurrentProcessId()) << 48;
    if (id == 0)
        id = 1;
    return id;
}

bool SendExact(SOCKET socket, const char* data, size_t size, std::string& error)
{
    size_t sent = 0;
    while (sent < size)
    {
        const int chunk = static_cast<int>(std::min<size_t>(size - sent, 1u << 20));
        const int rc = send(socket, data + sent, chunk, 0);
        if (rc <= 0)
        {
            error = "send failed: " + WsaErrorText(WSAGetLastError());
            return false;
        }
        sent += static_cast<size_t>(rc);
    }
    return true;
}

bool RecvExact(SOCKET socket, char* data, size_t size, std::string& error)
{
    size_t received = 0;
    while (received < size)
    {
        const int chunk = static_cast<int>(std::min<size_t>(size - received, 1u << 20));
        const int rc = recv(socket, data + received, chunk, 0);
        if (rc == 0)
        {
            error = "instance closed the connection before replying";
            return false;
        }
        if (rc < 0)
        {
            error = "receive failed: " + WsaErrorText(WSAGetLastError());
            return false;
        }
        received += static_cast<size_t>(rc);
    }
    return true;
}

bool ReadBE32(SOCKET socket, uint32_t& value, std::string& error)
{
    unsigned char bytes[4]{};
    if (!RecvExact(socket, reinterpret_cast<char*>(bytes), sizeof(bytes), error))
        return false;
    value = (static_cast<uint32_t>(bytes[0]) << 24) | (static_cast<uint32_t>(bytes[1]) << 16) |
            (static_cast<uint32_t>(bytes[2]) << 8) | static_cast<uint32_t>(bytes[3]);
    return true;
}

bool ReadBE64(SOCKET socket, uint64_t& value, std::string& error)
{
    unsigned char bytes[8]{};
    if (!RecvExact(socket, reinterpret_cast<char*>(bytes), sizeof(bytes), error))
        return false;
    value = 0;
    for (const unsigned char byte : bytes)
        value = (value << 8) | static_cast<uint64_t>(byte);
    return true;
}

bool ConnectLoopback(uint16_t port, DWORD connect_timeout_ms, DWORD io_timeout_ms, SOCKET& out_socket,
                     std::string& error)
{
    out_socket = INVALID_SOCKET;
    SOCKET socket_handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_handle == INVALID_SOCKET)
    {
        error = "socket() failed: " + WsaErrorText(WSAGetLastError());
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    // Small header + payload exchanges: no Nagle/delayed-ACK stall.
    BOOL no_delay = TRUE;
    setsockopt(socket_handle, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&no_delay), sizeof(no_delay));

    u_long non_blocking = 1;
    ioctlsocket(socket_handle, FIONBIO, &non_blocking);
    const int rc = connect(socket_handle, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    if (rc == SOCKET_ERROR)
    {
        const int connect_error = WSAGetLastError();
        if (connect_error != WSAEWOULDBLOCK)
        {
            error = "connect failed: " + WsaErrorText(connect_error);
            closesocket(socket_handle);
            return false;
        }
        fd_set write_set;
        fd_set except_set;
        FD_ZERO(&write_set);
        FD_ZERO(&except_set);
        FD_SET(socket_handle, &write_set);
        FD_SET(socket_handle, &except_set);
        timeval timeout{};
        timeout.tv_sec = static_cast<long>(connect_timeout_ms / 1000);
        timeout.tv_usec = static_cast<long>((connect_timeout_ms % 1000) * 1000);
        const int selected = select(0, nullptr, &write_set, &except_set, &timeout);
        if (selected == 0)
        {
            error = "connection timed out";
            closesocket(socket_handle);
            return false;
        }
        if (selected == SOCKET_ERROR)
        {
            error = "connect select failed: " + WsaErrorText(WSAGetLastError());
            closesocket(socket_handle);
            return false;
        }
        int so_error = 0;
        int so_error_size = sizeof(so_error);
        getsockopt(socket_handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_error), &so_error_size);
        if (so_error != 0 || !FD_ISSET(socket_handle, &write_set))
        {
            error = "connect failed: " + WsaErrorText(so_error != 0 ? so_error : WSAECONNREFUSED);
            closesocket(socket_handle);
            return false;
        }
    }

    non_blocking = 0;
    ioctlsocket(socket_handle, FIONBIO, &non_blocking);
    const DWORD recv_timeout = io_timeout_ms;
    const DWORD send_timeout = kSendTimeoutMs;
    setsockopt(socket_handle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recv_timeout),
               sizeof(recv_timeout));
    setsockopt(socket_handle, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&send_timeout),
               sizeof(send_timeout));
    out_socket = socket_handle;
    return true;
}

struct ControlResponse
{
    uint32_t status = 0;
    std::string message;
};

bool PerformControl(const InstanceRecord& instance, uint32_t command, const std::string& payload,
                    ControlResponse& out, std::string& transport_error, DWORD io_timeout_ms = kIoTimeoutMs)
{
    SOCKET socket_handle = INVALID_SOCKET;
    if (!ConnectLoopback(instance.port, kConnectTimeoutMs, io_timeout_ms, socket_handle, transport_error))
        return false;
    struct SocketGuard
    {
        SOCKET socket;
        ~SocketGuard() { closesocket(socket); }
    } guard{socket_handle};

    const uint64_t request_id = NextRequestId();
    std::string request;
    request.reserve(kTokenLength + 4 + 4 + 8 + 4 + payload.size());
    request.append(instance.token);
    AppendBE32(request, kRequestMagic);
    AppendBE32(request, command);
    AppendBE64(request, request_id);
    AppendBE32(request, static_cast<uint32_t>(payload.size()));

    if (!SendExact(socket_handle, request.data(), request.size(), transport_error))
        return false;
    if (!payload.empty() && !SendExact(socket_handle, payload.data(), payload.size(), transport_error))
        return false;

    uint32_t magic = 0;
    uint64_t response_id = 0;
    uint32_t status = 0;
    uint32_t message_length = 0;
    if (!ReadBE32(socket_handle, magic, transport_error) || !ReadBE64(socket_handle, response_id, transport_error) ||
        !ReadBE32(socket_handle, status, transport_error) || !ReadBE32(socket_handle, message_length, transport_error))
        return false;

    if (magic != kResponseMagic)
    {
        transport_error = "unexpected response magic from instance";
        return false;
    }
    if (response_id != request_id)
    {
        transport_error = "mismatched response id from instance";
        return false;
    }
    if (message_length > kMaxResponseMessageBytes)
    {
        transport_error = "response message exceeds 64 KB";
        return false;
    }
    out.message.assign(message_length, '\0');
    if (message_length > 0 && !RecvExact(socket_handle, out.message.data(), message_length, transport_error))
        return false;
    out.status = status;
    return true;
}

ControlResult MapResponse(const ControlResponse& response)
{
    ControlResult result;
    result.message = response.message;
    switch (response.status)
    {
    case 0:
        result.outcome = ControlOutcome::Success;
        break;
    case 1:
        result.outcome = ControlOutcome::Failed;
        break;
    case 2:
        result.outcome = ControlOutcome::Queued;
        break;
    case 3:
        result.outcome = ControlOutcome::Rejected;
        break;
    default:
        result.outcome = ControlOutcome::Failed;
        result.message = "Unexpected status " + std::to_string(response.status) + ": " + response.message;
        break;
    }
    return result;
}
} // namespace

std::wstring InstanceRegistryDirectory()
{
    return (std::filesystem::path(LocalAppDataAurion()) / L"instances").wstring();
}

std::vector<InstanceRecord> EnumerateInstances()
{
    std::vector<InstanceRecord> records;
    const std::filesystem::path directories[] = {
        std::filesystem::path(LocalAppDataAurion()) / L"instances",
        std::filesystem::path(LocalAppDataOrion()) / L"instances",
    };
    size_t scanned = 0;
    for (const std::filesystem::path& directory : directories)
    {
        std::error_code ec;
        std::filesystem::directory_iterator iterator(directory, ec);
        if (ec)
            continue;
        const std::filesystem::directory_iterator end;
        while (iterator != end && scanned < kMaxRegistryFiles)
        {
            std::error_code entry_error;
            if (iterator->is_regular_file(entry_error) && iterator->path().extension() == L".json")
            {
                ++scanned;
                std::string content;
                if (ReadSmallFile(iterator->path().wstring(), kMaxRegistryFileBytes, content))
                {
                    InstanceRecord record;
                    if (ParseRegistration(content, record) && IsInstanceProcessAlive(record.pid, record.processStart))
                        records.push_back(std::move(record));
                }
            }
            iterator.increment(ec);
            if (ec)
                break;
        }
    }

    std::sort(records.begin(), records.end(),
              [](const InstanceRecord& lhs, const InstanceRecord& rhs)
              {
                  if (lhs.createdMs != rhs.createdMs)
                      return lhs.createdMs < rhs.createdMs;
                  return lhs.id < rhs.id;
              });
    std::vector<InstanceRecord> unique;
    unique.reserve(records.size());
    std::unordered_set<uint32_t> seen_pids;
    for (InstanceRecord& record : records)
    {
        if (!seen_pids.insert(record.pid).second)
            continue; // one execution target per process, mirroring the module
        unique.push_back(std::move(record));
    }
    return unique;
}

ControlResult ExecuteOnInstance(const InstanceRecord& instance, const std::string& script)
{
    ControlResult result;
    if (instance.port == 0)
    {
        result.outcome = ControlOutcome::Failed;
        result.message = "Instance has no control port";
        return result;
    }
    if (instance.token.size() != kTokenLength)
    {
        result.outcome = ControlOutcome::Failed;
        result.message = "Invalid instance token";
        return result;
    }
    if (script.empty())
    {
        result.outcome = ControlOutcome::Failed;
        result.message = "Script is empty";
        return result;
    }
    if (script.size() > kMaxPayloadBytes)
    {
        result.outcome = ControlOutcome::Failed;
        result.message = "Script exceeds the 64 MB instance limit";
        return result;
    }

    ControlResponse response;
    std::string transport_error;
    if (!PerformControl(instance, kCommandExecute, script, response, transport_error))
    {
        result.outcome = ControlOutcome::TransportError;
        result.message = transport_error.empty() ? "no response" : transport_error;
        return result;
    }
    return MapResponse(response);
}

ControlResult PingInstance(const InstanceRecord& instance)
{
    ControlResult result;
    if (instance.port == 0 || instance.token.size() != kTokenLength)
    {
        result.outcome = ControlOutcome::Failed;
        result.message = "Invalid instance registration";
        return result;
    }

    ControlResponse response;
    std::string transport_error;
    if (!PerformControl(instance, kCommandPing, {}, response, transport_error, 1500))
    {
        result.outcome = ControlOutcome::TransportError;
        result.message = transport_error.empty() ? "no response" : transport_error;
        return result;
    }
    return MapResponse(response);
}

bool SendLegacyScript(const std::string& script, std::string& error)
{
    if (script.empty())
    {
        error = "Script is empty";
        return false;
    }
    if (script.size() > kMaxPayloadBytes)
    {
        error = "Script exceeds the 64 MB limit";
        return false;
    }

    std::wstring token_path = (std::filesystem::path(LocalAppDataAurion()) / L"port.token").wstring();
    std::string token;
    if (!ReadSmallFile(token_path, 256, token))
    {
        // Orion-fork module keeps its legacy token under %LOCALAPPDATA%\Orion.
        token_path = (std::filesystem::path(LocalAppDataOrion()) / L"port.token").wstring();
        if (!ReadSmallFile(token_path, 256, token))
        {
            error = "cannot read " + Utf8FromWide(token_path) + " (no module owns the legacy port yet)";
            return false;
        }
    }
    token = TrimCopy(token);
    if (token.size() != kTokenLength)
    {
        error = "port.token is " + std::to_string(token.size()) + " bytes, expected 32";
        return false;
    }

    SOCKET socket_handle = INVALID_SOCKET;
    if (!ConnectLoopback(kLegacyPort, kConnectTimeoutMs, 3000, socket_handle, error))
        return false;
    struct SocketGuard
    {
        SOCKET socket;
        ~SocketGuard() { closesocket(socket); }
    } guard{socket_handle};

    std::string header = token;
    AppendBE32(header, static_cast<uint32_t>(script.size()));
    if (!SendExact(socket_handle, header.data(), header.size(), error))
        return false;
    if (!SendExact(socket_handle, script.data(), script.size(), error))
        return false;

    // The legacy server never writes a reply: it reads the script, schedules it
    // and closes. A clean close (0 bytes) or a quiet timeout both mean "sent".
    shutdown(socket_handle, SD_SEND);
    char buffer[64]{};
    const int rc = recv(socket_handle, buffer, sizeof(buffer), 0);
    if (rc < 0 && WSAGetLastError() != WSAETIMEDOUT && WSAGetLastError() != WSAECONNRESET)
    {
        error = "receive after send failed: " + WsaErrorText(WSAGetLastError());
        return false;
    }
    error.clear();
    return true;
}
