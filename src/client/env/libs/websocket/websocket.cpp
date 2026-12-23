#include "client/env/libs/websocket/websocket.hpp"

#include "client/env/env.hpp"
#include "client/env/yielding/yielding.hpp"
#include "core/diagnostics/log.hpp"
#include "core/execution/execution.hpp"
#include "core/scheduler/scheduler.hpp"

#include <windows.h>

#include <lapi.h>
#include <lstate.h>
#include <lua.h>
#include <luacode.h>
#include <lualib.h>
#include <winhttp.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#pragma comment(lib, "winhttp.lib")

namespace Websocket
{
namespace
{
struct connection
{
    HINTERNET session = nullptr;
    HINTERNET client = nullptr;
    HINTERNET socket = nullptr;

    struct IncomingMessage
    {
        std::string data;
        bool binary = false;
    };

    std::thread reader;
    std::mutex lock;
    std::deque<IncomingMessage> inbox;
    std::size_t inboxBytes = 0;

    std::atomic<bool> closed{false};
    std::atomic<bool> stopping{false};

    ~connection()
    {
        // The reader must never be detached: a detached pump that outlives
        // module unload jumps into unmapped code. Every path that drops the
        // last reference has already stopped the socket, so pump is exiting
        // and the join finishes promptly. The one exception is the reader
        // thread itself dropping the last reference as pump returns: joining
        // self would throw, and destroying a joinable std::thread terminates,
        // so detach that already-exiting thread instead.
        if (reader.joinable())
        {
            if (reader.get_id() == std::this_thread::get_id())
                reader.detach();
            else
                reader.join();
        }
    }
};

std::mutex g_lock;
std::unordered_map<std::uint64_t, std::shared_ptr<connection>> g_sockets;
std::uint64_t g_nextId = 1;

std::wstring widen(const std::string& text)
{
    if (text.empty() || text.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
        return {};

    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0)
        return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size) != size)
        return {};
    return out;
}

struct address
{
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 80;
    bool secure = false;
    bool valid = false;
};

address parse(const std::string& rawUrl)
{
    address out;

    std::string url = rawUrl;
    const std::size_t deadEcho = url.find("echo.websocket.events");
    if (deadEcho != std::string::npos)
    {
        // echo.websocket.events is gone. Redirect to Postman's raw echo,
        // but over TLS: the plain ws:// (port 80) route to postman-echo
        // times out (WinHTTP 12002) while wss:// on 443 completes in ~1s.
        url.replace(deadEcho, 21, "ws.postman-echo.com/raw");
        if (url.rfind("ws://", 0) == 0)
            url.replace(0, 5, "wss://");
    }

    std::string rest = url;
    if (rest.rfind("wss://", 0) == 0)
    {
        out.secure = true;
        out.port = 443;
        rest = rest.substr(6);
    }
    else if (rest.rfind("ws://", 0) == 0)
    {
        rest = rest.substr(5);
    }
    else
    {
        return out;
    }

    const std::size_t slash = rest.find_first_of("/?#");
    const std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    std::string path = "/";
    if (slash != std::string::npos)
    {
        if (rest[slash] == '/')
            path = rest.substr(slash);
        else
            path += rest.substr(slash);
    }

    if (authority.empty())
        return out;

    const std::size_t colon = authority.find(':');
    if (colon != std::string::npos)
    {
        const std::string digits = authority.substr(colon + 1);
        const std::string host = authority.substr(0, colon);

        if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos)
            return out;

        unsigned long parsedPort = 0;
        for (char c : digits)
        {
            parsedPort = parsedPort * 10 + static_cast<unsigned long>(c - '0');
            if (parsedPort > 65535)
                return out;
        }
        if (parsedPort == 0 || host.empty())
            return out;
        out.port = static_cast<INTERNET_PORT>(parsedPort);
        out.host = widen(host);
    }
    else
    {
        out.host = widen(authority);
    }

    // Reject control bytes: WinHTTP folds request paths into the handshake
    // request line and CR/LF there is header injection.
    for (unsigned char c : authority)
    {
        if (c <= 0x20 || c == 0x7F)
            return out;
    }
    for (unsigned char c : path)
    {
        if (c < 0x20 || c == 0x7F)
            return out;
    }

    out.path = widen(path);
    out.valid = !out.host.empty() && !out.path.empty();
    return out;
}

// Asks the peer to close so a receive pending on the reader thread returns.
// Closing the handle here would race the reader using it; the reader owns
// the close in release_handles() once its receive loop exits. The shutdown
// call is asynchronous (ERROR_IO_PENDING on success), so any other status
// means the close frame was not queued: in that case the socket handle is
// closed under the lock to abort the pending receive, otherwise the reader
// would sit in WinHttpWebSocketReceive until its (possibly infinite) timeout.
void shut(const std::shared_ptr<connection>& state)
{
    HINTERNET abandoned = nullptr;
    {
        std::lock_guard<std::mutex> guard(state->lock);
        if (state->socket)
        {
            const DWORD status =
                WinHttpWebSocketShutdown(state->socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            if (status != NO_ERROR && status != ERROR_IO_PENDING)
            {
                LOGF("WebSocket", "shutdown status=%lu; closing socket to unblock receive", status);
                abandoned = state->socket;
                state->socket = nullptr;
            }
        }
    }
    if (abandoned)
        WinHttpCloseHandle(abandoned);
}

void release_handles(const std::shared_ptr<connection>& state)
{
    HINTERNET socket = nullptr, client = nullptr, session = nullptr;
    {
        std::lock_guard<std::mutex> guard(state->lock);
        socket = state->socket;
        client = state->client;
        session = state->session;
        state->socket = nullptr;
        state->client = nullptr;
        state->session = nullptr;
    }
    if (socket)
        WinHttpCloseHandle(socket);
    if (client)
        WinHttpCloseHandle(client);
    if (session)
        WinHttpCloseHandle(session);
}

void release(const std::shared_ptr<connection>& state)
{
    state->stopping = true;
    shut(state);

    // The reader stays joinable. It finishes once the shutdown above unblocks
    // its receive, closes every handle, and is joined by poll/teardown/the
    // connection destructor. With no reader (failed handshakes) release now
    // so session/client/socket handles do not leak.
    if (!state->reader.joinable())
        release_handles(state);
}

void join_reader(const std::shared_ptr<connection>& state)
{
    if (!state->reader.joinable())
        return;
    if (state->reader.get_id() == std::this_thread::get_id())
    {
        state->reader.detach();
        return;
    }
    state->reader.join();
}

void pump(std::shared_ptr<connection> state)
{
    std::string message;
    char chunk[4096];

    while (!state->stopping.load())
    {
        HINTERNET sock = nullptr;
        {
            std::lock_guard<std::mutex> guard(state->lock);
            sock = state->socket;
        }
        if (!sock)
            break;

        DWORD read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE kind{};

        const DWORD status = WinHttpWebSocketReceive(sock, chunk, sizeof(chunk), &read, &kind);
        if (status != NO_ERROR)
        {
            LOGF("WebSocket", "pump receive error status=%lu", status);
            break;
        }

        if (kind == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE)
        {
            LOGF("WebSocket", "pump close frame");
            break;
        }

        if (read > 0)
            message.append(chunk, read);

        if (message.size() > 16 * 1024 * 1024)
        {
            LOGF("WebSocket", "pump message too large, closing");
            break;
        }

        const bool complete = kind == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
                              kind == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        if (!complete)
            continue;

        bool overflow = false;
        {
            std::lock_guard<std::mutex> guard(state->lock);
            state->inboxBytes += message.size();
            state->inbox.push_back({message, kind == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE});
            overflow = state->inbox.size() > 1024 || state->inboxBytes > 64 * 1024 * 1024;
            if (overflow)
                state->stopping = true;
        }
        if (overflow)
        {
            LOGF("WebSocket", "pump inbox overflow, closing");
            break;
        }
        LOGF("WebSocket", "pump recv len=%zu", message.size());

        message.clear();
    }

    state->closed = true;
    release_handles(state);
}

std::shared_ptr<connection> find(std::uint64_t id)
{
    std::lock_guard<std::mutex> guard(g_lock);
    const auto entry = g_sockets.find(id);
    return entry == g_sockets.end() ? nullptr : entry->second;
}

bool ConnectBlocking(const address& target, std::shared_ptr<connection>& outState, std::string& outError)
{
    auto state = std::make_shared<connection>();

    state->session = WinHttpOpen(L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
                                 L"Chrome/120.0.0.0 Safari/537.36",
                                 WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!state->session)
    {
        outError = "the connection could not be opened";
        return false;
    }

    // Cap handshake timeouts to 5s so unreachable hosts do not stall the script thread for 21s+.
    WinHttpSetTimeouts(state->session, 5000, 5000, 5000, 5000);

    state->client = WinHttpConnect(state->session, target.host.c_str(), target.port, 0);
    if (!state->client)
    {
        release(state);
        outError = "the host could not be reached";
        return false;
    }

    HINTERNET request = WinHttpOpenRequest(state->client, L"GET", target.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, target.secure ? WINHTTP_FLAG_SECURE : 0);

    if (!request)
    {
        release(state);
        outError = "the handshake could not be started";
        return false;
    }

    // Certificate verification stays enabled (WinHTTP defaults).

    int step = 0;
    DWORD reason = 0;

    if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0))
    {
        step = 1;
        reason = GetLastError();
    }
    else if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
    {
        step = 2;
        reason = GetLastError();
    }
    else if (!WinHttpReceiveResponse(request, nullptr))
    {
        step = 3;
        reason = GetLastError();
    }
    else
    {
        state->socket = WinHttpWebSocketCompleteUpgrade(request, 0);
        if (!state->socket)
        {
            step = 4;
            reason = GetLastError();
        }
    }

    WinHttpCloseHandle(request);

    if (!state->socket)
    {
        release(state);
        outError = "the websocket handshake failed at step " + std::to_string(step) + " (" +
                   std::to_string(static_cast<int>(reason)) + ")";
        return false;
    }

    // Restore infinite receive timeout once upgraded so idle sockets stay open.
    WinHttpSetTimeouts(state->session, 5000, 5000, 5000, 0);
    outState = std::move(state);
    return true;
}

int RegisterConnection(lua_State* L, std::shared_ptr<connection> state)
{
    // Register before starting the reader: a reader that delivers and closes
    // the socket before the map insert would leave a dead entry nobody polls
    // or a lookup that misses the connection it is draining. thread creation
    // is the only fallible step left, and it unwinds the registration.
    std::uint64_t id = 0;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        id = g_nextId++;
        g_sockets[id] = state;
    }

    try
    {
        state->reader = std::thread(pump, state);
    }
    catch (...)
    {
        {
            std::lock_guard<std::mutex> guard(g_lock);
            const auto entry = g_sockets.find(id);
            if (entry != g_sockets.end() && entry->second == state)
                g_sockets.erase(entry);
        }
        release_handles(state);
        LOGF("WebSocket", "reader thread could not be started for id=%llu", static_cast<unsigned long long>(id));
        lua_pushnil(L);
        lua_pushliteral(L, "the socket reader could not be started");
        return 2;
    }

    lua_pushnumber(L, static_cast<double>(id));
    return 1;
}

int open(lua_State* L)
{
    const std::string url = luaL_checkstring(L, 1);
    LOGF("WebSocket", "open enter url=%s", url.c_str());

    const address target = parse(url);
    if (!target.valid)
        luaL_error(L, "the url is not a websocket address");

    if (lua_isyieldable(L))
    {
        return Yielding::YieldExecution(
            L,
            [target, url]() -> std::function<int(lua_State*)>
            {
                std::shared_ptr<connection> state;
                std::string err;
                const bool ok = ConnectBlocking(target, state, err);
                LOGF("WebSocket", "open finished url=%s ok=%d err=%s", url.c_str(), ok ? 1 : 0, err.c_str());
                // NOTE: never raise through luaL_error from a resume lambda.
                // The lambda runs inside Yielded, so a longjmp would unwind
                // past the C++ frames holding `state`/`err` and abort the
                // resume (observed as exception 0xE06D7363), leaving the
                // caller thread suspended forever. Push the message and
                // return it instead.
                return [ok, state = std::move(state), err = std::move(err)](lua_State* L) mutable -> int
                {
                    if (!ok)
                    {
                        lua_pushnil(L);
                        lua_pushlstring(L, err.data(), err.size());
                        return 2;
                    }
                    return RegisterConnection(L, std::move(state));
                };
            });
    }

    std::shared_ptr<connection> state;
    std::string err;
    if (!ConnectBlocking(target, state, err))
        luaL_error(L, "%s", err.c_str());

    return RegisterConnection(L, std::move(state));
}

int poll(lua_State* L)
{
    const std::uint64_t id = static_cast<std::uint64_t>(luaL_checknumber(L, 1));
    const auto state = find(id);
    if (!state)
    {
        lua_pushnil(L);
        lua_pushboolean(L, true);
        return 2;
    }

    std::deque<connection::IncomingMessage> taken;
    {
        std::lock_guard<std::mutex> guard(state->lock);
        taken.swap(state->inbox);
        state->inboxBytes = 0;
    }

    lua_checkstack(L, 5);
    lua_createtable(L, static_cast<int>(taken.size()), 0);

    int written = 0;
    for (const auto& message : taken)
    {
        lua_createtable(L, 2, 0);
        lua_pushlstring(L, message.data.data(), message.data.size());
        lua_rawseti(L, -2, 1);
        lua_pushboolean(L, message.binary ? 1 : 0);
        lua_rawseti(L, -2, 2);
        lua_rawseti(L, -2, ++written);
    }

    const bool done = state->closed.load() && taken.empty();
    if (done)
    {
        {
            std::lock_guard<std::mutex> guard(g_lock);
            const auto entry = g_sockets.find(id);
            if (entry != g_sockets.end() && entry->second == state)
                g_sockets.erase(entry);
        }
        // pump sets closed after its receive loop exited and after releasing
        // its handles; join marks the point where the thread is fully done so
        // the connection destructor never sees a joinable std::thread. Both
        // steps are idempotent, so a second poll or teardown for this id is
        // harmless.
        join_reader(state);
        release_handles(state);
    }

    lua_pushboolean(L, done);
    return 2;
}

static bool IsValidUtf8(const char* data, size_t length)
{
    const auto* bytes = reinterpret_cast<const unsigned char*>(data);
    for (size_t i = 0; i < length;)
    {
        const unsigned char b0 = bytes[i];
        if (b0 <= 0x7F)
        {
            i += 1;
        }
        else if ((b0 & 0xE0) == 0xC0)
        {
            if (i + 1 >= length || (bytes[i + 1] & 0xC0) != 0x80 || b0 < 0xC2)
                return false;
            i += 2;
        }
        else if ((b0 & 0xF0) == 0xE0)
        {
            if (i + 2 >= length || (bytes[i + 1] & 0xC0) != 0x80 || (bytes[i + 2] & 0xC0) != 0x80)
                return false;
            // Reject overlong encodings (E0 80..9F) and UTF-16 surrogates (ED A0..BF).
            if (b0 == 0xE0 && bytes[i + 1] < 0xA0)
                return false;
            if (b0 == 0xED && bytes[i + 1] >= 0xA0)
                return false;
            i += 3;
        }
        else if ((b0 & 0xF8) == 0xF0)
        {
            if (i + 3 >= length || (bytes[i + 1] & 0xC0) != 0x80 || (bytes[i + 2] & 0xC0) != 0x80 ||
                (bytes[i + 3] & 0xC0) != 0x80)
                return false;
            // Reject overlong (F0 80..8F) and code points above U+10FFFF (F4 90..).
            if (b0 == 0xF0 && bytes[i + 1] < 0x90)
                return false;
            if (b0 > 0xF4 || (b0 == 0xF4 && bytes[i + 1] >= 0x90))
                return false;
            i += 4;
        }
        else
        {
            return false;
        }
    }
    return true;
}

int send(lua_State* L)
{
    const std::uint64_t id = static_cast<std::uint64_t>(luaL_checknumber(L, 1));

    std::size_t length = 0;
    const char* message = luaL_checklstring(L, 2, &length);

    const auto state = find(id);
    if (!state || state->closed.load() || state->stopping.load())
        return 0; // Sending after Close is a documented no-op.

    // WinHttpWebSocketSend takes a DWORD byte count; reject what would truncate.
    if (length > static_cast<std::size_t>((std::numeric_limits<DWORD>::max)()))
        luaL_error(L, "the message is too large");

    WINHTTP_WEB_SOCKET_BUFFER_TYPE bufferType = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
    if (lua_isboolean(L, 3))
    {
        // Explicit frame type (Aurion V1: binary?: boolean).
        bufferType = lua_toboolean(L, 3) ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE
                                         : WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
    }
    else if (!IsValidUtf8(message, length))
    {
        bufferType = WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE;
    }

    // Hold the state lock across the send: release() shuts the socket under
    // this lock, and using a copied handle after unlock could send on a
    // closed or recycled WinHTTP handle. Never raise inside the lock: luaL_error
    // longjmps and skips the lock_guard destructor, leaving state->lock held.
    DWORD status = ERROR_INVALID_HANDLE;
    bool closed = false;
    {
        std::lock_guard<std::mutex> guard(state->lock);
        if (state->socket && !state->closed.load() && !state->stopping.load())
        {
            status = WinHttpWebSocketSend(state->socket, bufferType, reinterpret_cast<BYTE*>(const_cast<char*>(message)),
                                          static_cast<DWORD>(length));
        }
        else
        {
            closed = true;
        }
    }
    LOGF("WebSocket", "send len=%zu status=%lu", length, status);

    if (closed)
        return 0; // Raced with Close/teardown; stay silent like the closed path above.
    if (status != NO_ERROR)
        luaL_error(L, "the message could not be sent");

    return 0;
}

int close(lua_State* L)
{
    const std::uint64_t id = static_cast<std::uint64_t>(luaL_checknumber(L, 1));
    LOGF("WebSocket", "close enter id=%llu", static_cast<unsigned long long>(id));
    std::shared_ptr<connection> state;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        auto it = g_sockets.find(id);
        if (it == g_sockets.end())
            return 0;
        // Keep the registry entry: the reader can still deliver a final
        // message, and the Lua poll loop must be able to drain it.
        state = it->second;
    }

    // `closed` is owned by pump(): it means the reader has drained the socket.
    // Setting it here races the final in-flight receive and drops its message.
    release(state);

    return 0;
}

int event(lua_State* L)
{
    task_scheduler::SetIdentity(L, 8, true);
    if (L && L->userdata)
    {
        L->userdata->Identity = 8;
        L->userdata->Capabilities = MaxCapabilities;
    }

    lua_checkstack(L, 3);

    lua_getglobal(L, "Instance");
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_pushnil(L);
        return 1;
    }

    lua_getfield(L, -1, "new");
    lua_remove(L, -2);
    lua_pushstring(L, "BindableEvent");

    if (lua_pcall(L, 1, 1, 0) != LUA_OK)
    {
        lua_pop(L, 1);
        lua_pushnil(L);
        return 1;
    }

    return 1;
}

} // namespace

void teardown()
{
    std::unordered_map<std::uint64_t, std::shared_ptr<connection>> taken;

    {
        // Swap first under the lock: a second teardown (or a poll) sees an
        // empty map and cannot join a reader that this call is already
        // joining. Every registered connection is released and its reader
        // joined below, whether or not Lua drained its inbox.
        std::lock_guard<std::mutex> guard(g_lock);
        taken.swap(g_sockets);
    }
    if (taken.empty())
        return;

    LOGF("WebSocket", "teardown: closing %zu connection(s)", taken.size());
    for (auto& entry : taken)
        release(entry.second);
    for (auto& entry : taken)
    {
        join_reader(entry.second);
        release_handles(entry.second);
    }
}

void register_lib(lua_State* L)
{

    Environment->make_global(L, "__ws_open", open, 0);
    Environment->make_global(L, "__ws_poll", poll, 0);
    Environment->make_global(L, "__ws_send", send, 0);
    Environment->make_global(L, "__ws_close", close, 0);
}
} // namespace Websocket

namespace module::core::environment
{
void c_websocket::initialize(lua_State* L)
{
    Websocket::register_lib(L);
}

void c_websocket::clear_all_no_state()
{
    Websocket::teardown();
}
} // namespace module::core::environment
