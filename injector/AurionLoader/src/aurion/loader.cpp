// Loader backend wired into the native Aurion V1 App (processes, instances,
// Module.dll injection, PDX1 execution, output log, script file I/O).
#include <WinSock2.h>

#include "app.h"

#include "../install_layout.hpp"
#include "localization.hpp"
#include "music.hpp"
#include "payload.hpp"
#include "script_io.hpp"
#include "text_util.hpp"

#include <bcrypt.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr const wchar_t* kLoaderVersion = L"1.1.0";
constexpr DWORD kRefreshIntervalMs = 1500;
constexpr DWORD kConsolePollIntervalMs = 250;
constexpr size_t kMaxScriptBytes = 64u * 1024u * 1024u; // matches module instance cap and the 64 MB file-read cap
constexpr DWORD kDecompilerLaunchWaitMs = 3000;
constexpr DWORD kDecompilerPollMs = 50;
constexpr int kProcessOpenAttempts = 100;
constexpr DWORD kProcessOpenDelayMs = 100;

constexpr const char* kDefaultScript =
    "loadstring(game:HttpGet(\"https://github.com/alyssagithub/debUNC/raw/main/debUNC.luau\"))()\n";

// Roblox client archive (Download Roblox button). Pinned Discord CDN asset
// holding the prebuilt version-52ce6b53b208434f folder (RobloxPlayerBeta.exe,
// emulator DLL and emu.ini); the loader downloads it, checks the pinned size
// and SHA-256, extracts it with the in-box bsdtar into
// %LOCALAPPDATA%\Roblox\Versions and then detects RobloxPlayerBeta.exe.
// Re-upload the archive and update these three pins when the build changes.
constexpr wchar_t kRobloxArchiveUrl[] =
    L"https://cdn.discordapp.com/attachments/1529817601071513642/1585987030062604460/"
    L"version-52ce6b53b208434f.rar?ex=6b2fa906&is=6b2e5786&"
    L"hm=9163f0f4806d89f2a0e2086fd51dd51925e3932e30d988d629a791876540ac23";
constexpr uint64_t kRobloxArchiveSize = 253184206ull;
constexpr char kRobloxArchiveSha256[] = "68d1382dcdf1047bee52a0ea6adf1a832f45d317672816d657dafcd30185cd98";
constexpr uint64_t kMaxRobloxDownloadBytes = 256ull * 1024ull * 1024ull;
constexpr DWORD kRobloxExtractTimeoutMs = 10u * 60u * 1000u;

// Discord Rich Presence ("Playing Aurion V1" with the white A logo):
// create an app on the Discord Developer Portal, upload
// Loader/assets/aurion-logo-white.png there as a Rich Presence art asset
// named "logo", then set discord_client_id=<Application ID> in
// %LOCALAPPDATA%\Aurion\loader.ini. Empty = RPC disabled.
constexpr const char* kDiscordLargeImage = "logo";
// Built-in Application ID (Aurion V1's Discord app). loader.ini
// discord_client_id and the AURION_DISCORD_CLIENT_ID env var override it.
constexpr const char* kDiscordDefaultClientId = "1583934472087142432";

std::wstring JoinLinesW(const std::vector<std::wstring>& lines, const wchar_t* sep) {
    std::wstring out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i) out += sep;
        out += lines[i];
    }
    return out;
}

std::string JsonFieldText(const nlohmann::json& object, const char* key) {
    const auto it = object.find(key);
    if (it == object.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    if (it->is_boolean()) return it->get<bool>() ? "true" : "false";
    if (it->is_number_unsigned()) return std::to_string(it->get<uint64_t>());
    if (it->is_number_integer()) return std::to_string(it->get<int64_t>());
    return {};
}

std::string InstancePrefix(const InstanceRecord& instance) {
    std::string prefix = "PID " + std::to_string(instance.pid);
    if (!instance.username.empty()) prefix += " (" + instance.username + ")";
    prefix += ": ";
    return prefix;
}

std::wstring Widen(const std::string& text) { return WideFromUtf8(text); }
std::string Narrow(const std::wstring& text) { return Utf8FromWide(text); }

void LogRemovals(App::LoaderShared& state, const std::vector<AurionPayload::Removal>& removals) {
    for (const AurionPayload::Removal& removal : removals) {
        const std::string path = Narrow(removal.path);
        switch (removal.state) {
        case AurionPayload::Removal::State::Deleted:
            state.log.add(LogLevel::Success, "Removed staged payload: " + path);
            break;
        case AurionPayload::Removal::State::Absent:
            break;
        case AurionPayload::Removal::State::ScheduledForReboot:
            state.log.add(LogLevel::Warn,
                          "Payload is in use by the injected session; queued for process-exit/reboot cleanup: " + path);
            break;
        case AurionPayload::Removal::State::Failed:
            if (removal.error == ERROR_SHARING_VIOLATION || removal.error == ERROR_ACCESS_DENIED ||
                removal.error == ERROR_LOCK_VIOLATION)
                state.log.add(LogLevel::Warn,
                              "Payload in use by the injected session; will be removed when the game exits: " + path);
            else
            state.log.add(LogLevel::Warn, "Could not remove staged payload " + path + ": " +
                                             Win32ErrorText(removal.error));
            break;
        }
    }
}

void FinishInjectThread(App::LoaderShared& state) {
    state.busyKind.store(0);
    state.busy.store(false);
}

// ---- Discord Rich Presence IPC helpers ------------------------------------

bool WriteAllBytes(HANDLE handle, const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    size_t done = 0;
    while (done < size) {
        DWORD written = 0;
        if (!WriteFile(handle, bytes + done, static_cast<DWORD>(size - done), &written, nullptr) || written == 0)
            return false;
        done += written;
    }
    return true;
}

bool ReadAllBytes(HANDLE handle, void* data, size_t size) {
    auto* bytes = static_cast<uint8_t*>(data);
    size_t done = 0;
    while (done < size) {
        DWORD read = 0;
        if (!ReadFile(handle, bytes + done, static_cast<DWORD>(size - done), &read, nullptr) || read == 0)
            return false;
        done += read;
    }
    return true;
}

bool SendDiscordFrame(HANDLE pipe, uint32_t opcode, const std::string& payload) {
    const uint32_t header[2] = { opcode, static_cast<uint32_t>(payload.size()) };
    return WriteAllBytes(pipe, header, sizeof(header)) &&
           (payload.empty() || WriteAllBytes(pipe, payload.data(), payload.size()));
}

bool ReadDiscordFrame(HANDLE pipe, uint32_t& opcode, std::string& payload) {
    uint32_t header[2] = { 0, 0 };
    if (!ReadAllBytes(pipe, header, sizeof(header)))
        return false;
    opcode = header[0];
    const uint32_t length = header[1];
    if (length > 1024u * 1024u)
        return false;
    payload.assign(length, '\0');
    return length == 0 || ReadAllBytes(pipe, payload.data(), length);
}

HANDLE ConnectDiscordPipe() {
    for (int i = 0; i < 10; ++i) {
        wchar_t name[64]{};
        swprintf_s(name, L"\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(name, 3000);
            pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (pipe != INVALID_HANDLE_VALUE)
            return pipe;
    }
    return INVALID_HANDLE_VALUE;
}

// ---- Roblox download / install / launch helpers ---------------------------

std::wstring LocalAppDataDirectory() {
    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, static_cast<DWORD>(std::size(localAppData)));
    if (length > 0 && length < std::size(localAppData))
        return std::wstring(localAppData, length);
    return {};
}

std::wstring RobloxArchivePath() {
    const std::wstring base = LocalAppDataDirectory();
    return base.empty() ? L"RobloxClient.rar" : base + L"\\Aurion\\RobloxClient.rar";
}

// Roblox installs its client under %LOCALAPPDATA%\Roblox\Versions for
// per-user installs and under %ProgramFiles%\Roblox\Versions when the
// installer runs elevated (as this loader does). Check every root.
std::vector<std::wstring> RobloxVersionRoots() {
    std::vector<std::wstring> roots;
    const std::wstring local = LocalAppDataDirectory();
    if (!local.empty()) roots.push_back(local + L"\\Roblox\\Versions");
    for (const wchar_t* envName : { L"ProgramFiles", L"ProgramFiles(x86)" }) {
        wchar_t base[MAX_PATH]{};
        const DWORD length = GetEnvironmentVariableW(envName, base, static_cast<DWORD>(std::size(base)));
        if (length > 0 && length < std::size(base))
            roots.push_back(std::wstring(base, length) + L"\\Roblox\\Versions");
    }
    return roots;
}

bool IsRegularFilePath(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

uint64_t FileWriteTimeKey(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        return 0;
    ULARGE_INTEGER stamp{};
    stamp.LowPart = data.ftLastWriteTime.dwLowDateTime;
    stamp.HighPart = data.ftLastWriteTime.dwHighDateTime;
    return stamp.QuadPart;
}

// Newest installed Roblox client under %LOCALAPPDATA%\Roblox\Versions. The
// official installer drops one version-<hash> folder per release, occasionally
// with the executable one level deeper; pick the RobloxPlayerBeta.exe with the
// most recent write time so a stale leftover never wins over a fresh install.
std::wstring FindRobloxExeUnder(const std::wstring& root) {
    std::wstring bestPath;
    uint64_t bestStamp = 0;
    auto consider = [&](const std::wstring& candidate) {
        if (!IsRegularFilePath(candidate)) return;
        const uint64_t stamp = FileWriteTimeKey(candidate);
        if (bestPath.empty() || stamp > bestStamp) {
            bestPath = candidate;
            bestStamp = stamp;
        }
    };
    consider(root + L"\\RobloxPlayerBeta.exe");

    std::error_code ec;
    size_t visited = 0;
    constexpr size_t kMaxEntries = 4096;
    std::filesystem::directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end && visited < kMaxEntries; it.increment(ec), ++visited) {
        std::error_code entryEc;
        if (!it->is_directory(entryEc) || entryEc) continue;
        const std::wstring dir = it->path().wstring();
        consider(dir + L"\\RobloxPlayerBeta.exe");
        std::error_code childEc;
        size_t children = 0;
        std::filesystem::directory_iterator child(dir, std::filesystem::directory_options::skip_permission_denied, childEc);
        for (; !childEc && child != end && children < 64; child.increment(childEc), ++children) {
            std::error_code childTypeEc;
            if (!child->is_directory(childTypeEc) || childTypeEc) continue;
            consider(child->path().wstring() + L"\\RobloxPlayerBeta.exe");
        }
    }
    return bestPath;
}

std::wstring FindInstalledRobloxExe() {
    std::wstring bestPath;
    uint64_t bestStamp = 0;
    for (const std::wstring& root : RobloxVersionRoots()) {
        const std::wstring exe = FindRobloxExeUnder(root);
        if (exe.empty()) continue;
        const uint64_t stamp = FileWriteTimeKey(exe);
        if (bestPath.empty() || stamp > bestStamp) {
            bestPath = exe;
            bestStamp = stamp;
        }
    }
    return bestPath;
}

std::string WinHttpFailureText(const char* step) {
    return std::string(step) + " failed: " + Win32ErrorText(GetLastError());
}

struct WinHttpHandle {
    HINTERNET handle = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET h) : handle(h) {}
    ~WinHttpHandle() {
        if (handle)
            WinHttpCloseHandle(handle);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    explicit operator bool() const { return handle != nullptr; }
};

// Streams an HTTPS download to disk (the archive does not fit the payload
// path's in-memory ceiling), hashing SHA-256 incrementally so the caller can
// log the digest of whatever was actually fetched.
bool DownloadFileHttps(const wchar_t* url, const std::wstring& destPath,
                       const std::function<void(const std::string&)>& progress,
                       std::string& sha256Hex, std::string& error) {
    sha256Hex.clear();
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    wchar_t host[256]{};
    wchar_t path[4096]{};
    wchar_t extra[4096]{};
    components.lpszHostName = host;
    components.dwHostNameLength = static_cast<DWORD>(std::size(host));
    components.lpszUrlPath = path;
    components.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    components.lpszExtraInfo = extra;
    components.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
    if (!WinHttpCrackUrl(url, 0, 0, &components)) {
        error = WinHttpFailureText("WinHttpCrackUrl");
        return false;
    }
    if (components.nScheme != INTERNET_SCHEME_HTTPS) {
        error = "refusing a non-HTTPS download URL";
        return false;
    }
    std::wstring requestPath(path, components.dwUrlPathLength);
    if (components.dwExtraInfoLength != 0)
        requestPath.append(extra, components.dwExtraInfoLength);

    WinHttpHandle session(WinHttpOpen(L"AurionV1Loader/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        error = WinHttpFailureText("WinHttpOpen");
        return false;
    }
    WinHttpSetTimeouts(session.handle, 15000, 15000, 15000, 30000);
    WinHttpHandle connection(WinHttpConnect(session.handle, host, components.nPort, 0));
    if (!connection) {
        error = WinHttpFailureText("WinHttpConnect");
        return false;
    }
    WinHttpHandle request(WinHttpOpenRequest(connection.handle, L"GET", requestPath.c_str(), nullptr,
                                             WINHTTP_NO_REFERER, nullptr, WINHTTP_FLAG_SECURE));
    if (!request) {
        error = WinHttpFailureText("WinHttpOpenRequest");
        return false;
    }
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));
    constexpr wchar_t kHeaders[] = L"User-Agent: AurionV1Loader/1.0\r\nAccept: */*\r\n";
    if (!WinHttpAddRequestHeaders(request.handle, kHeaders, static_cast<DWORD>(-1),
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
        error = WinHttpFailureText("WinHttpAddRequestHeaders");
        return false;
    }
    if (!WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        error = WinHttpFailureText("WinHttpSendRequest");
        return false;
    }
    if (!WinHttpReceiveResponse(request.handle, nullptr)) {
        error = WinHttpFailureText("WinHttpReceiveResponse");
        return false;
    }
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
        error = WinHttpFailureText("WinHttpQueryHeaders(status)");
        return false;
    }
    if (status != HTTP_STATUS_OK) {
        error = "download server returned HTTP " + std::to_string(status);
        return false;
    }

    HANDLE file = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "CreateFileW(download) failed: " + Win32ErrorText(GetLastError());
        return false;
    }
    auto failWithFile = [&](const std::string& message) {
        CloseHandle(file);
        DeleteFileW(destPath.c_str());
        error = message;
        return false;
    };

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        return failWithFile("BCryptOpenAlgorithmProvider failed: " + Win32ErrorText(GetLastError()));
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    const NTSTATUS createStatus = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
    if (!BCRYPT_SUCCESS(createStatus)) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return failWithFile("BCryptCreateHash failed: " + Win32ErrorText(GetLastError()));
    }

    std::array<uint8_t, 64 * 1024> buffer{};
    uint64_t total = 0;
    uint64_t nextProgress = 16ull * 1024ull * 1024ull;
    bool ok = true;
    std::string failure;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.handle, &available)) {
            failure = WinHttpFailureText("WinHttpQueryDataAvailable");
            ok = false;
            break;
        }
        if (available == 0)
            break;
        // WinHttpQueryDataAvailable can report more than one buffer's worth;
        // drain in capped chunks instead of treating that as a fatal size error.
        const uint64_t chunk = std::min<uint64_t>(available, buffer.size());
        if (total + chunk > kMaxRobloxDownloadBytes) {
            failure = "download exceeded the 256 MB ceiling";
            ok = false;
            break;
        }
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, buffer.data(), static_cast<DWORD>(chunk), &read)) {
            failure = WinHttpFailureText("WinHttpReadData");
            ok = false;
            break;
        }
        if (read == 0)
            break;
        if (total + read > kMaxRobloxDownloadBytes) {
            failure = "download exceeded the 256 MB ceiling";
            ok = false;
            break;
        }
        DWORD written = 0;
        if (!WriteFile(file, buffer.data(), read, &written, nullptr) || written != read) {
            failure = "WriteFile(download) failed: " + Win32ErrorText(GetLastError());
            ok = false;
            break;
        }
        if (!BCRYPT_SUCCESS(BCryptHashData(hash, buffer.data(), read, 0))) {
            failure = "BCryptHashData failed";
            ok = false;
            break;
        }
        total += read;
        if (total >= nextProgress) {
            if (progress)
                progress("Downloading Roblox: " + std::to_string(total / (1024 * 1024)) + " MB");
            nextProgress += 16ull * 1024ull * 1024ull;
        }
    }

    std::array<uint8_t, 32> digest{};
    if (ok && !BCRYPT_SUCCESS(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0))) {
        failure = "BCryptFinishHash failed";
        ok = false;
    }
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(destPath.c_str());
        error = failure;
        return false;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    sha256Hex.reserve(digest.size() * 2);
    for (uint8_t byte : digest) {
        sha256Hex.push_back(kHex[byte >> 4]);
        sha256Hex.push_back(kHex[byte & 0x0F]);
    }
    return true;
}

std::string UrlEncodeUtf8(const std::string& text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved)
            out.push_back(static_cast<char>(c));
        else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

// Small HTTPS GET returning the body as text (ScriptBlox catalog JSON).
bool HttpGetTextHttps(const std::wstring& url, std::string& body, std::string& error) {
    body.clear();
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    wchar_t host[256]{};
    wchar_t path[4096]{};
    wchar_t extra[4096]{};
    components.lpszHostName = host;
    components.dwHostNameLength = static_cast<DWORD>(std::size(host));
    components.lpszUrlPath = path;
    components.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    components.lpszExtraInfo = extra;
    components.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &components)) {
        error = WinHttpFailureText("WinHttpCrackUrl");
        return false;
    }
    if (components.nScheme != INTERNET_SCHEME_HTTPS) {
        error = "refusing a non-HTTPS catalog URL";
        return false;
    }
    std::wstring requestPath(path, components.dwUrlPathLength);
    if (components.dwExtraInfoLength != 0)
        requestPath.append(extra, components.dwExtraInfoLength);

    WinHttpHandle session(WinHttpOpen(L"AurionV1Loader/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        error = WinHttpFailureText("WinHttpOpen");
        return false;
    }
    WinHttpSetTimeouts(session.handle, 15000, 15000, 15000, 30000);
    WinHttpHandle connection(WinHttpConnect(session.handle, host, components.nPort, 0));
    if (!connection) {
        error = WinHttpFailureText("WinHttpConnect");
        return false;
    }
    WinHttpHandle request(WinHttpOpenRequest(connection.handle, L"GET", requestPath.c_str(), nullptr,
                                             WINHTTP_NO_REFERER, nullptr, WINHTTP_FLAG_SECURE));
    if (!request) {
        error = WinHttpFailureText("WinHttpOpenRequest");
        return false;
    }
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));
    constexpr wchar_t kHeaders[] = L"User-Agent: AurionV1Loader/1.0\r\nAccept: application/json\r\n";
    if (!WinHttpAddRequestHeaders(request.handle, kHeaders, static_cast<DWORD>(-1),
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
        error = WinHttpFailureText("WinHttpAddRequestHeaders");
        return false;
    }
    if (!WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        error = WinHttpFailureText("WinHttpSendRequest");
        return false;
    }
    if (!WinHttpReceiveResponse(request.handle, nullptr)) {
        error = WinHttpFailureText("WinHttpReceiveResponse");
        return false;
    }
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
        error = WinHttpFailureText("WinHttpQueryHeaders(status)");
        return false;
    }
    if (status != HTTP_STATUS_OK) {
        error = "catalog returned HTTP " + std::to_string(status);
        return false;
    }
    constexpr size_t kMaxCatalogBytes = 16u * 1024u * 1024u;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.handle, &available)) {
            error = WinHttpFailureText("WinHttpQueryDataAvailable");
            return false;
        }
        if (available == 0)
            break;
        if (available > kMaxCatalogBytes - body.size()) {
            error = "catalog response exceeded the 16 MB ceiling";
            return false;
        }
        const size_t oldSize = body.size();
        body.resize(oldSize + available);
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, body.data() + oldSize, available, &read)) {
            error = WinHttpFailureText("WinHttpReadData");
            body.clear();
            return false;
        }
        body.resize(oldSize + read);
        if (read == 0)
            break;
    }
    return true;
}

std::wstring QuoteArg(const std::wstring& arg) {
    if (arg.find_first_of(L" \t\"") == std::wstring::npos)
        return arg;
    return L"\"" + arg + L"\"";
}

// Runs a hidden helper process and waits up to timeoutMs. On timeout the
// process is terminated so a stuck installer cannot pin the loader's busy
// state forever.
bool RunProcessWait(const std::wstring& commandLine, DWORD timeoutMs, DWORD& exitCode, std::string& launchError) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    std::wstring mutableCommand = commandLine;
    if (!CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        launchError = Win32ErrorText(GetLastError());
        return false;
    }
    const DWORD wait = WaitForSingleObject(process.hProcess, timeoutMs);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
        launchError = "process timed out after " + std::to_string(timeoutMs / 1000) + " s";
        exitCode = 1;
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return false;
    }
    exitCode = 1;
    if (wait == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &exitCode);
    else
        launchError = Win32ErrorText(GetLastError());
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return wait == WAIT_OBJECT_0;
}

// Extracts the pinned client archive into <Versions> with the in-box bsdtar
// (Windows 10 1803+ ships C:\Windows\System32\tar.exe, which reads RAR5). The
// archive's root is version-<hash>/, so extracting under Versions drops
// RobloxPlayerBeta.exe where Roblox and the loader's detection both expect it.
bool ExtractRobloxArchive(const std::wstring& archivePath, const std::wstring& versionsRoot,
                          std::string& error) {
    wchar_t systemRoot[MAX_PATH]{};
    const DWORD rootLen = GetEnvironmentVariableW(L"SystemRoot", systemRoot, static_cast<DWORD>(std::size(systemRoot)));
    std::wstring tarPath = L"tar.exe";
    if (rootLen > 0 && rootLen < std::size(systemRoot)) {
        const std::wstring candidate = std::wstring(systemRoot, rootLen) + L"\\System32\\tar.exe";
        if (IsRegularFilePath(candidate)) tarPath = candidate;
    }
    std::error_code ec;
    std::filesystem::create_directories(versionsRoot, ec);
    if (ec) {
        error = "could not create " + Narrow(versionsRoot) + ": " + Win32ErrorText(ec.value());
        return false;
    }
    const std::wstring command =
        QuoteArg(tarPath) + L" -xf " + QuoteArg(archivePath) + L" -C " + QuoteArg(versionsRoot);
    DWORD exitCode = 1;
    std::string launchError;
    if (!RunProcessWait(command, kRobloxExtractTimeoutMs, exitCode, launchError)) {
        error = launchError.empty() ? "tar.exe exited with an unknown error" : launchError;
        return false;
    }
    if (exitCode != 0) {
        error = "tar.exe exited with code " + std::to_string(exitCode);
        return false;
    }
    return true;
}

std::string ResolveDiscordClientId(const App& app) {
    if (!app.config.discordClientId.empty())
        return Narrow(app.config.discordClientId);
    char env[64]{};
    const DWORD length = GetEnvironmentVariableA("AURION_DISCORD_CLIENT_ID", env, static_cast<DWORD>(sizeof(env)));
    if (length > 0 && length < sizeof(env))
        return std::string(env, length);
    return kDiscordDefaultClientId;
}

std::wstring NormalizeImagePath(const std::wstring& path) {
    if (path.empty()) return {};
    wchar_t buffer[MAX_PATH * 4]{};
    const DWORD length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(std::size(buffer)), buffer, nullptr);
    if (length == 0 || length >= std::size(buffer)) return path;
    return std::wstring(buffer, length);
}

bool IsDecompilerAlias(const std::wstring& name) {
    return EqualsIgnoreCase(name, L"decompiler.exe") || EqualsIgnoreCase(name, L"cache2.tmp");
}

// A running decompiler may have been renamed decompiler.exe -> cache2.tmp (or
// checked via the old name after the rename); QueryFullProcessImageNameW then
// reports the new basename. Match the normalized directory and either the same
// basename or the decompiler rename pair.
bool IsSameImage(const std::wstring& queried, const std::wstring& wanted) {
    if (EqualsIgnoreCase(queried, wanted)) return true;
    const std::wstring queriedName = FileNameOf(queried);
    const std::wstring wantedName = FileNameOf(wanted);
    if (queriedName.empty() || wantedName.empty()) return false;
    const bool sameName = EqualsIgnoreCase(queriedName, wantedName);
    const bool alias = IsDecompilerAlias(queriedName) && IsDecompilerAlias(wantedName);
    if (!sameName && !alias) return false;
    const std::wstring queriedDir = queried.substr(0, queried.size() - queriedName.size());
    const std::wstring wantedDir = wanted.substr(0, wanted.size() - wantedName.size());
    return EqualsIgnoreCase(queriedDir, wantedDir);
}

bool IsImageRunning(const std::wstring& imagePath) {
    if (imagePath.empty()) return false;
    const std::wstring normalizedWanted = NormalizeImagePath(imagePath);
    const std::wstring wantedName = FileNameOf(normalizedWanted);
    if (wantedName.empty()) return false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool running = false;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            // Cheap prefilter: the snapshot already carries the image
            // basename, so only same-name (or decompiler-alias) processes
            // pay for OpenProcess + QueryFullProcessImageNameW. Callers
            // poll this up to every 50ms while waiting for decompiler.exe.
            const bool sameName = EqualsIgnoreCase(entry.szExeFile, wantedName);
            const bool alias = IsDecompilerAlias(entry.szExeFile) && IsDecompilerAlias(wantedName);
            if (!sameName && !alias)
                continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process) continue;
            wchar_t image[MAX_PATH * 4]{};
            DWORD length = static_cast<DWORD>(std::size(image));
            const bool queried = QueryFullProcessImageNameW(process, 0, image, &length) != 0;
            CloseHandle(process);
            if (queried) {
                const std::wstring normalizedQueried = NormalizeImagePath(std::wstring(image, length));
                if (IsSameImage(normalizedQueried, normalizedWanted)) {
                    running = true;
                    break;
                }
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return running;
}

// Marks a file delete-on-close. For a mapped DLL or a running decompiler the
// image section keeps the file alive until that process exits, and Windows
// unlinks the name then. Never call it on a file nothing holds open: closing
// the only handle deletes it immediately. Returns false if the file could not
// be opened with delete-on-close so the caller can retry or fall back to the
// PID-exit sweeper.
bool ArmDeleteOnClose(const std::wstring& path, DWORD& error) {
    error = ERROR_SUCCESS;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        return false;
    }
    CloseHandle(h);
    return true;
}

// Module.dll probes Tovek from a detached thread and launches decompiler.exe
// from its own directory. Give that probe a short window to map the server
// before cleanup removes the executable out from under it.
void WaitForDecompilerLaunch(const AurionPayload::RuntimePayloads& payloads) {
    const ULONGLONG deadline = GetTickCount64() + kDecompilerLaunchWaitMs;
    while (!IsImageRunning(payloads.decompilerPath)) {
        if (GetTickCount64() >= deadline) return;
        Sleep(kDecompilerPollMs);
    }
}

void StartRuntimeSweeper(std::shared_ptr<App::LoaderShared> state, uint32_t pid,
                         AurionPayload::RuntimePayloads payloads, bool armDecompilerWhenRunning) {
    std::thread([state = std::move(state), pid, payloads = std::move(payloads),
                 armDecompilerWhenRunning]() {
        HANDLE process = nullptr;
        for (int attempt = 0; attempt < kProcessOpenAttempts && !process; ++attempt) {
            process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (process) break;
            if (GetLastError() == ERROR_INVALID_PARAMETER) break; // already exited
            Sleep(kProcessOpenDelayMs);
        }
        if (process) {
            // A deferred cache2.tmp stayed unarmed so Module.dll could launch
            // it after the DataModel loaded. Once the server image exists, arm
            // delete-on-close so it unlinks itself at server exit.
            if (armDecompilerWhenRunning && !payloads.decompilerPath.empty()) {
                bool armReportedFailure = false;
                for (;;) {
                    if (IsImageRunning(payloads.decompilerPath)) {
                        DWORD armError = ERROR_SUCCESS;
                        if (ArmDeleteOnClose(payloads.decompilerPath, armError)) {
                            state->log.add(LogLevel::Info,
                                           "Decompiler started after inject; cache2.tmp armed delete-on-close.");
                            break;
                        }
                        if (!armReportedFailure) {
                            armReportedFailure = true;
                            state->log.add(LogLevel::Warn,
                                           "Decompiler started after inject but cache2.tmp could not be armed delete-on-close (" +
                                               Win32ErrorText(armError) + "); retrying until the server exits.");
                        }
                    }
                    if (WaitForSingleObject(process, 1000) != WAIT_TIMEOUT)
                        break;
                }
            }
            WaitForSingleObject(process, INFINITE);
            CloseHandle(process);
        }
        AurionPayload::SweepRuntimeDirectory(payloads);
        if (GetFileAttributesW(payloads.runtimeDirectory.c_str()) != INVALID_FILE_ATTRIBUTES) {
            state->log.add(LogLevel::Warn, "Runtime payload folder is still locked after PID " + std::to_string(pid) +
                                               " exited; reboot cleanup remains queued.");
            return;
        }
        state->log.add(LogLevel::Success, "Removed runtime payloads after PID " + std::to_string(pid) + " exited.");
    }).detach();
}

} // namespace

void App::RefreshInstalledVersions() {
    installedVersions.clear();
    std::vector<std::pair<std::wstring, uint64_t>> found;
    std::error_code rootEc;
    for (const std::wstring& root : RobloxVersionRoots()) {
        if (!std::filesystem::exists(root, rootEc)) continue;
        std::error_code ec;
        std::filesystem::directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec);
        const std::filesystem::directory_iterator end;
        size_t visited = 0;
        for (; !ec && it != end && visited < 512; it.increment(ec), ++visited) {
            std::error_code typeEc;
            if (!it->is_directory(typeEc) || typeEc) continue;
            const std::wstring name = it->path().filename().wstring();
            if (name.rfind(L"version-", 0) != 0) continue;
            const std::wstring exe = it->path().wstring() + L"\\RobloxPlayerBeta.exe";
            if (!IsRegularFilePath(exe)) continue;
            if (std::any_of(found.begin(), found.end(), [&](const auto& entry) { return entry.first == name; }))
                continue;
            found.push_back({ name, FileWriteTimeKey(exe) });
        }
    }
    // Newest installed client first: "Latest" means newest on disk, not the
    // lexicographically greatest hash.
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first > b.first;
    });
    installedVersions.reserve(found.size());
    for (const auto& entry : found) installedVersions.push_back(entry.first);
}

bool App::IsRobloxVersionDetected(const std::wstring& version) const {
    if (version.rfind(L"version-", 0) != 0) return false;
    const std::wstring exeName = L"\\RobloxPlayerBeta.exe";
    for (const std::wstring& root : RobloxVersionRoots()) {
        if (IsRegularFilePath(root + L"\\" + version + exeName)) return true;
    }
    return false;
}

// ===========================================================================
// Lifecycle
// ===========================================================================

static std::wstring TabSessionPath() {
    return (std::filesystem::path(AurionInstall::WorkspaceDirectory()) / L"tabs.json").wstring();
}

void App::SaveTabSession() {
    if (restoringSession)
        return;
    nlohmann::json root;
    root["version"] = 1;
    root["active"] = activeTab;
    root["tabs"] = nlohmann::json::array();
    for (const Tab& t : tabs) {
        if (t.kind != TabKind::Script)
            continue;
        std::string content;
        for (size_t i = 0; i < t.lines.size(); ++i) {
            if (i > 0)
                content += '\n';
            content += Narrow(t.lines[i]);
        }
        nlohmann::json item;
        item["title"] = Narrow(t.title);
        item["path"] = Narrow(t.path);
        item["dirty"] = t.dirty;
        item["caretLine"] = t.caretLine;
        item["caretCol"] = t.caretCol;
        item["scrollLine"] = t.scrollLine;
        item["content"] = content;
        root["tabs"].push_back(std::move(item));
    }
    const std::filesystem::path fsPath(TabSessionPath());
    if (root["tabs"].empty()) {
        // Closing every script tab must not leave the previous session on disk
        // to resurrect on the next launch.
        std::error_code removeError;
        std::filesystem::remove(fsPath, removeError);
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(fsPath.parent_path(), ec);
    if (ec)
        return;
    // Atomic replace: a crash mid-write must not truncate the last session.
    std::filesystem::path tmpPath = fsPath;
    tmpPath += L".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
            return;
        out << root.dump(2);
    }
    MoveFileExW(tmpPath.c_str(), fsPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

bool App::RestoreTabSession() {
    std::ifstream in(std::filesystem::path(TabSessionPath()), std::ios::binary);
    if (!in)
        return false;
    const std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const nlohmann::json root = nlohmann::json::parse(data, nullptr, false);
    if (root.is_discarded() || !root.is_object())
        return false;
    struct RestoredTab {
        std::wstring title;
        std::wstring path;
        std::string content;
        bool dirty = false;
        int caretLine = 0;
        int caretCol = 0;
        int scrollLine = 0;
    };
    std::vector<RestoredTab> restored;
    int restoredActive = 0;
    try {
        const auto tabsIt = root.find("tabs");
        if (tabsIt == root.end() || !tabsIt->is_array() || tabsIt->empty())
            return false;
        const auto stringField = [](const nlohmann::json& obj, const char* key, const char* fallback) {
            const auto it = obj.find(key);
            return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string(fallback);
        };
        const auto intField = [](const nlohmann::json& obj, const char* key, int fallback) {
            const auto it = obj.find(key);
            if (it == obj.end() || !it->is_number_integer())
                return fallback;
            const long long value = it->get<long long>();
            return static_cast<int>(std::clamp<long long>(value, INT_MIN, INT_MAX));
        };
        for (const auto& item : *tabsIt) {
            if (!item.is_object())
                continue;
            RestoredTab entry;
            entry.title = Widen(stringField(item, "title", "untitled.lua"));
            entry.path = Widen(stringField(item, "path", ""));
            entry.content = stringField(item, "content", "");
            const auto dirtyIt = item.find("dirty");
            entry.dirty = dirtyIt != item.end() && dirtyIt->is_boolean() ? dirtyIt->get<bool>() : false;
            entry.caretLine = intField(item, "caretLine", 0);
            entry.caretCol = intField(item, "caretCol", 0);
            entry.scrollLine = intField(item, "scrollLine", 0);
            restored.push_back(std::move(entry));
        }
        restoredActive = intField(root, "active", 0);
    } catch (const std::exception&) {
        return false;
    }
    if (restored.empty())
        return false;

    struct RestoreFlagReset {
        bool& flag;
        ~RestoreFlagReset() { flag = false; }
    };
    restoringSession = true;
    RestoreFlagReset restoreReset{restoringSession};
    for (const RestoredTab& entry : restored) {
        NewScript(entry.title, Widen(entry.content), entry.path);
        Tab& t = tabs.back();
        t.dirty = entry.dirty;
        t.caretLine = entry.caretLine;
        t.caretCol = entry.caretCol;
        t.scrollLine = entry.scrollLine;
        if (t.caretLine < 0 || t.caretLine >= static_cast<int>(t.lines.size()))
            t.caretLine = 0;
        if (t.caretCol < 0)
            t.caretCol = 0;
        if (t.scrollLine < 0)
            t.scrollLine = 0;
        if (!t.path.empty()) {
            WIN32_FILE_ATTRIBUTE_DATA attrs{};
            if (GetFileAttributesExW(t.path.c_str(), GetFileExInfoStandard, &attrs)) {
                t.autosaveMtime = (static_cast<ULONGLONG>(attrs.ftLastWriteTime.dwHighDateTime) << 32) |
                                  attrs.ftLastWriteTime.dwLowDateTime;
                t.autosaveSize = (static_cast<ULONGLONG>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow;
            }
            t.autosaveSnapshot.clear();
        }
    }

    activeTab = std::clamp(restoredActive, 0, static_cast<int>(tabs.size()) - 1);
    page = Page::Editor;
    return true;
}

void App::LoaderInit(HWND h) {
    (void)h;
    shared = std::make_shared<LoaderShared>();
    config = LoadConfig();
    {
        // Seed from a portable/exe-adjacent install before EnsureLayout writes
        // default files, so a legacy custom.css and session are preserved.
        std::vector<wchar_t> exePath(32768);
        const DWORD len = GetModuleFileNameW(nullptr, exePath.data(), static_cast<DWORD>(exePath.size()));
        if (len > 0) {
            std::filesystem::path legacyDir = std::filesystem::path(std::wstring(exePath.data(), len)).parent_path();
            AurionInstall::MigrateLegacy(legacyDir.wstring());
        }
        AurionInstall::EnsureLayout();
    }
    autoScrollLog = config.autoScroll;
    toggles[L"mcpEnable"] = config.mcpEnabled;
    numbers[L"mcpPort"] = config.mcpPort;
    toggles[L"mcpReadOnly"] = config.mcpReadOnly;
    numbers[L"mcpBind"] = config.mcpBind;
    multiInstance = config.multiInstance;
    toggles[L"multiInstance"] = multiInstance;
    LoadPersistedSettings();
    ApplyLanguageConfig();
    config.mcpEnabled = IsOn(L"mcpEnable");
    config.mcpPort = Num(L"mcpPort");
    config.mcpReadOnly = IsOn(L"mcpReadOnly");
    config.mcpBind = Num(L"mcpBind");
    config.multiInstance = IsOn(L"multiInstance");
    multiInstance = config.multiInstance;
    SetMcpMarker(config.mcpEnabled);
    ParseAccounts(config.accounts);
    activeAccount = config.activeAccount;
    RefreshAccountState();
    RefreshInstalledVersions();
    selectedTheme = config.themeName.empty() ? L"Aurion V1" : config.themeName;
    const auto themeIt = std::find_if(themes.begin(), themes.end(), [this](const ThemeDef& th) {
        return th.name == selectedTheme;
    });
    if (themeIt != themes.end()) ApplyThemePalette(*themeIt);
    else { selectedTheme = themes.empty() ? L"Aurion V1" : themes.front().name; if (!themes.empty()) ApplyThemePalette(themes.front()); }

    WSADATA wsa{};
    wsaStarted = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;

    if (!IsOn(L"restoreTabs") || !RestoreTabSession()) {
        std::wstring initialTitle = L"untitled.lua";
        std::wstring initialContent = Widen(kDefaultScript);
        std::wstring initialPath;
        if (!config.lastScriptPath.empty()) {
            std::string text;
            std::string error;
            if (ReadTextFileUtf8(config.lastScriptPath, text, error)) {
                initialContent = Widen(text);
                initialPath = config.lastScriptPath;
                initialTitle = FileNameOf(initialPath);
            }
        }
        NewScript(initialTitle, initialContent, initialPath);
    }
    // Restored tabs stay open in the tab strip, but startup always lands on
    // Home so the editor does not jump straight into a script.
    page = Page::Editor;
    showHome = true;
    focus = Focus::None;

    RefreshProcesses();
    RefreshInstances();
    nextRefreshTick = GetTickCount64() + kRefreshIntervalMs;
    // Prime the Roblox console tailer before the "ready" lines land, so only
    // console output produced from now on is mirrored into the terminal.
    robloxConsole.Poll(shared->log);
    nextConsolePollTick = GetTickCount64() + kConsolePollIntervalMs;

    const bool elevated = IsProcessElevated();
    shared->log.add(LogLevel::Info, std::string("Aurion V1 Loader ") + Narrow(kLoaderVersion) + " ready" +
                                        (elevated ? " (elevated)" : " (not elevated - injection needs administrator)"));
    if (processes.empty())
        shared->log.add(LogLevel::Info, "No RobloxPlayerBeta.exe running yet. Start Roblox, then press Refresh.");
    else
        shared->log.add(LogLevel::Info, "Watching " + std::to_string(processes.size()) + " Roblox process" +
                                            (processes.size() == 1 ? "" : "es") + ".");
    if (IsOn(L"discordRpc"))
        StartDiscordRpc();

    // Auto-download the pinned payloads into the verified local cache in
    // the background, so inject never waits on the network.
    {
        std::shared_ptr<LoaderShared> prefetchState = shared;
        std::thread([prefetchState]() {
            AurionPayload::PrefetchPayloads([prefetchState](const std::string& line) {
                prefetchState->log.add(LogLevel::Info, line);
            });
        }).detach();
    }
    Invalidate();
}

void App::LoaderShutdown() {
    robloxConsole.Reset();
    StopHubFetch();
    StopDiscordRpc();
    if (hwnd && IsWindow(hwnd)) {
        RECT rc{};
        if (GetWindowRect(hwnd, &rc)) {
            config.hasWindowRect = true;
            config.windowX = rc.left;
            config.windowY = rc.top;
            config.windowW = rc.right - rc.left;
            config.windowH = rc.bottom - rc.top;
        }
    }
    config.autoScroll = autoScrollLog;
    config.mcpEnabled = IsOn(L"mcpEnable");
    config.mcpPort = Num(L"mcpPort");
    config.mcpReadOnly = IsOn(L"mcpReadOnly");
    config.mcpBind = Num(L"mcpBind");
    config.themeName = selectedTheme;
    config.accounts = SerializeAccounts();
    config.activeAccount = activeAccount;
    config.multiInstance = IsOn(L"multiInstance");
    multiInstance = config.multiInstance;
    SetMcpMarker(config.mcpEnabled);
    SaveTabSession();
    PersistSettings();
    AurionMusic::Shutdown();
    if (wsaStarted) {
        WSACleanup();
        wsaStarted = false;
    }
}

void App::PollLoader() {
    if (!shared) return;
    bool changed = false;
    const uint64_t now = GetTickCount64();
    {
        const int av = shared->avExcludeState.load();
        if (av >= 2 && av != avExcludeSeen) {
            avExcludeSeen = av;
            std::string message;
            {
                std::lock_guard<std::mutex> lock(shared->avMutex);
                message = shared->avExcludeMessage;
            }
            shared->avExcludeState.store(0);
            avExcludeSeen = 0;
            Toast(Widen(message));
            changed = true;
        }
    }
    if (hwnd) {
        AurionMusic::Refresh(IsOn(L"musicEnable"), Num(L"musicVolume"), IsOn(L"musicFocus"),
                             GetForegroundWindow() == hwnd);
    }
    if (now >= nextRefreshTick) {
        const std::vector<RobloxProcess> oldProcesses = processes;
        const std::vector<InstanceRecord> oldInstances = instances;
        // Enumeration (process snapshot, instance registry scan, installed
        // client FS scan) runs on a worker; apply the last completed result
        // here so the UI thread never blocks on it.
        if (shared->refreshRunning.load(std::memory_order_acquire))
        {
            const ULONGLONG startedTick = shared->refreshStartedTick.load(std::memory_order_acquire);
            if (startedTick != 0 && now - startedTick > 15000)
            {
                // Wedged enumeration (e.g. a hung cross-process query):
                // invalidate its generation and allow a fresh kick.
                shared->refreshGeneration.fetch_add(1, std::memory_order_acq_rel);
                shared->refreshRunning.store(false, std::memory_order_release);
                shared->log.add(LogLevel::Warn, "Instance refresh timed out; restarting enumeration.");
                changed = true;
            }
        }
        KickRefreshWorker();
        ApplyRefreshResults();
        // Only repaint when the visible target lists actually changed; the
        // 1.5 s poll used to invalidate the layered frame unconditionally.
        const bool processesChanged =
            oldProcesses.size() != processes.size() ||
            !std::equal(oldProcesses.begin(), oldProcesses.end(), processes.begin(),
                        [](const RobloxProcess& a, const RobloxProcess& b) {
                            return a.pid == b.pid && a.windowTitle == b.windowTitle &&
                                   a.versionHash == b.versionHash;
                        });
        const bool instancesChanged =
            oldInstances.size() != instances.size() ||
            !std::equal(oldInstances.begin(), oldInstances.end(), instances.begin(),
                        [](const InstanceRecord& a, const InstanceRecord& b) {
                            return a.id == b.id && a.pid == b.pid && a.port == b.port &&
                                   a.username == b.username && a.placeId == b.placeId &&
                                   a.jobId == b.jobId && a.version == b.version;
                        });
        if (processesChanged || instancesChanged || AutosaveDirtyTabs())
            changed = true;
        {
            // Discord presence follows the detected Roblox account.
            std::string detected;
            for (const InstanceRecord& inst : instances) {
                if (!inst.username.empty()) {
                    detected = inst.username;
                    break;
                }
            }
            const std::string target = detected.empty() ? std::string{"Aurion V1 Loader"} : detected;
            bool stateChanged = false;
            {
                std::lock_guard<std::mutex> lock(discordStateMutex);
                if (discordState != target) {
                    discordState = target;
                    stateChanged = true;
                }
            }
            if (stateChanged && !detected.empty())
                shared->log.add(LogLevel::Info, "Discord RPC: Roblox account detected: " + detected);
        }
        nextRefreshTick = now + kRefreshIntervalMs;
    }
    {
        const int injectState = shared->lastInjectState.load(std::memory_order_acquire);
        if (injectState == 0 && lastInjectStateShown != 0)
        {
            lastInjectStateShown = 0;
            const std::string message = LastInjectMessage();
            if (!message.empty())
                Toast(Widen(message));
            changed = true;
        }
        else if (injectState != 0)
        {
            lastInjectStateShown = injectState;
        }
        if (injectState == 0 && (pendingSelectPid != 0 || pendingSelectUntil != 0)) {
            pendingSelectPid = 0;
            pendingSelectUntil = 0;
            changed = true;
        }
    }
    if (pendingSelectPid != 0 && pendingSelectUntil != 0 && now >= pendingSelectUntil) {
        pendingSelectPid = 0;
        pendingSelectUntil = 0;
        changed = true;
    }
    if (now >= nextConsolePollTick) {
        if (robloxConsole.Poll(shared->log)) changed = true;
        nextConsolePollTick = now + kConsolePollIntervalMs;
    }
    const size_t rev = shared->log.revision();
    if (rev != logRevision) {
        logView = shared->log.snapshot();
        logRevision = rev;
        if (autoScrollLog) consoleScroll = 0.0f;
        changed = true;
    }
    const bool busy = shared->busy.load();
    if (busy != loaderBusyShown) {
        loaderBusyShown = busy;
        changed = true;
    }
    if (changed) Invalidate();
}

bool App::LoaderNeedsPaint() const {
    if (!shared) return false;
    if (shared->log.revision() != logRevision) return true;
    if (GetTickCount64() >= nextRefreshTick) return true;
    if (shared->busy.load() != loaderBusyShown) return true;
    return false;
}

bool App::HandleCloseRequest() {
    if (forceQuit) return true;
    AutosaveDirtyTabs(true);
    if (AnyDirty()) {
        PromptConfirm(ConfirmKind::CloseApp, -1);
        return false;
    }
    return true;
}

void App::StartExcludeFromAntivirus() {
    if (!shared) return;
    if (shared->avExcludeState.load() == 1) {
        Toast(L"Waiting for administrator approval...");
        return;
    }
    shared->avExcludeState.store(1);
    std::wstring psRoot;
    const std::wstring root = AurionInstall::RootDirectory();
    for (wchar_t c : root) {
        if (c == L'\'') psRoot += L"''";
        else psRoot += c;
    }
    const std::wstring parameters =
        L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \""
        L"$ErrorActionPreference='Stop'; "
        L"Add-MpPreference -ExclusionPath '" + psRoot + L"'; "
        L"Add-MpPreference -ExclusionProcess 'AurionLoader.exe'; "
        L"Add-MpPreference -ExclusionProcess 'AurionLauncher.exe'\"";
    std::shared_ptr<LoaderShared> state = shared;
    std::thread([state, parameters]() {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"runas";
        sei.lpFile = L"powershell.exe";
        sei.lpParameters = parameters.c_str();
        sei.nShow = SW_HIDE;
        const BOOL launched = ShellExecuteExW(&sei);
        DWORD exitCode = 1;
        if (launched && sei.hProcess) {
            WaitForSingleObject(sei.hProcess, 180000);
            GetExitCodeProcess(sei.hProcess, &exitCode);
            CloseHandle(sei.hProcess);
        }
        std::lock_guard<std::mutex> lock(state->avMutex);
        if (launched && exitCode == 0) {
            state->avExcludeMessage = "Aurion added to Windows Defender exclusions.";
            state->avExcludeState.store(2);
        } else if (!launched) {
            state->avExcludeMessage = "Administrator approval was cancelled or unavailable.";
            state->avExcludeState.store(3);
        } else {
            state->avExcludeMessage = "Windows Defender exclusion failed (exit code " + std::to_string(exitCode) + ").";
            state->avExcludeState.store(3);
        }
    }).detach();
    Toast(L"Requesting administrator approval to exclude Aurion from Windows Defender...");
}

// ===========================================================================
// Data
// ===========================================================================

void App::RefreshNow() {
    RefreshProcesses();
    RefreshInstances();
    nextRefreshTick = GetTickCount64() + kRefreshIntervalMs;
    Invalidate();
}

void App::ApplyProcessSnapshot(std::vector<RobloxProcess> fresh, std::wstring robloxExe) {
    processes = std::move(fresh);
    if (selectedPid != 0) {
        const bool stillPresent = std::any_of(processes.begin(), processes.end(),
                                              [this](const RobloxProcess& p) { return p.pid == selectedPid; });
        if (!stillPresent) selectedPid = 0;
    }
    if (selectedPid == 0 && !processes.empty()) selectedPid = processes.front().pid;
    if (shared) shared->robloxInstalled.store(!robloxExe.empty());
}

void App::KickRefreshWorker() {
    if (!shared || shared->refreshRunning.exchange(true, std::memory_order_acq_rel))
        return;
    const uint64_t gen = shared->refreshGeneration.load(std::memory_order_acquire);
    shared->refreshStartedTick.store(GetTickCount64(), std::memory_order_release);
    std::shared_ptr<LoaderShared> state = shared;
    try {
        std::thread([state, gen]() {
            try {
                std::vector<RobloxProcess> procs = EnumerateRobloxProcesses();
                std::vector<InstanceRecord> insts = EnumerateInstances();
                std::wstring exe = FindInstalledRobloxExe();
                std::lock_guard<std::mutex> lock(state->refreshMutex);
                // Discard if a synchronous refresh or the watchdog
                // superseded this enumeration while it was running.
                if (gen == state->refreshGeneration.load(std::memory_order_acquire))
                {
                    state->refreshedProcesses = std::move(procs);
                    state->refreshedInstances = std::move(insts);
                    state->refreshedRobloxExe = std::move(exe);
                    state->refreshReady = true;
                }
            } catch (...) {
            }
            state->refreshRunning.store(false, std::memory_order_release);
        }).detach();
    } catch (...) {
        shared->refreshRunning.store(false, std::memory_order_release);
    }
}

bool App::ApplyRefreshResults() {
    if (!shared) return false;
    std::vector<RobloxProcess> procs;
    std::vector<InstanceRecord> insts;
    std::wstring exe;
    {
        std::lock_guard<std::mutex> lock(shared->refreshMutex);
        if (!shared->refreshReady) return false;
        procs = std::move(shared->refreshedProcesses);
        insts = std::move(shared->refreshedInstances);
        exe = std::move(shared->refreshedRobloxExe);
        shared->refreshReady = false;
    }
    ApplyProcessSnapshot(std::move(procs), std::move(exe));
    ApplyInstanceSnapshot(std::move(insts));
    return true;
}

void App::RefreshProcesses() {
    if (ApplyRefreshResults())
        return;
    // Explicit action callers (delete/close guards, manual refresh) need a
    // fresh answer now; enumerate synchronously off the periodic path.
    // Bump the generation so an older in-flight worker result cannot
    // overwrite this fresher snapshot when it completes.
    if (shared)
        shared->refreshGeneration.fetch_add(1, std::memory_order_acq_rel);
    ApplyProcessSnapshot(EnumerateRobloxProcesses(), FindInstalledRobloxExe());
}

void App::RefreshInstances() {
    if (ApplyRefreshResults())
        return;
    if (shared)
        shared->refreshGeneration.fetch_add(1, std::memory_order_acq_rel);
    ApplyInstanceSnapshot(EnumerateInstances());
}

void App::ApplyInstanceSnapshot(std::vector<InstanceRecord> fresh) {
    instances = std::move(fresh);
    std::unordered_set<std::string> liveIds;
    liveIds.reserve(instances.size());
    for (const InstanceRecord& instance : instances) {
        liveIds.insert(instance.id);
        if (knownInstances.emplace(instance.id, instance.pid).second) {
            selectedInstances.insert(instance.id);
            std::string line = "Instance online: PID " + std::to_string(instance.pid);
            if (!instance.username.empty()) line += " (" + instance.username + ")";
            line += " \u00B7 port " + std::to_string(instance.port);
            if (!instance.version.empty()) line += " \u00B7 v" + instance.version;
            shared->log.add(LogLevel::Success, line);
        }
        if (pendingSelectPid == instance.pid) {
            selectedInstances.insert(instance.id);
            pendingSelectPid = 0;
            pendingSelectUntil = 0;
        }
    }

    for (auto it = selectedInstances.begin(); it != selectedInstances.end();)
        it = liveIds.count(*it) != 0 ? std::next(it) : selectedInstances.erase(it);

    for (auto it = knownInstances.begin(); it != knownInstances.end();) {
        if (liveIds.count(it->first) != 0) {
            ++it;
            continue;
        }
        it = knownInstances.erase(it);
    }
}

bool App::IsPidInjected(uint32_t pid) const {
    return std::any_of(instances.begin(), instances.end(),
                       [pid](const InstanceRecord& instance) { return instance.pid == pid; });
}

std::wstring App::BusyText() const {
    if (!shared) return L"Ready";
    switch (static_cast<int>(shared->busyKind.load())) {
    case 1: return L"Injecting Module.dll...";
    case 2: return L"Executing script...";
    case 3: return L"Pinging instances...";
    case 4: return L"Sending script over legacy channel...";
    case 5: return L"Downloading payloads...";
    case 6: return L"Cleaning staged payloads...";
    case 7: return L"Downloading Roblox...";
    case 8: return L"Installing Roblox...";
    case 9: return L"Deleting Roblox...";
    default: return L"Ready";
    }
}

std::string App::LastInjectMessage() const {
    if (!shared) return {};
    std::lock_guard<std::mutex> lock(shared->messageMutex);
    return shared->lastInjectMessage;
}

// ===========================================================================
// Worker actions
// ===========================================================================

void App::StartInject(uint32_t pid) {
    if (!shared) return;
    if (pid == 0) {
        Toast(L"Select a Roblox process first.");
        return;
    }
    if (shared->busy.load()) {
        Toast(L"Busy: " + BusyText());
        return;
    }
    if (IsPidInjected(pid)) {
        Toast(L"PID " + std::to_wstring(pid) + L" is already injected.");
        return;
    }
    if (!IsProcessElevated()) {
        shared->log.add(LogLevel::Warn,
                        "Loader is not elevated: injecting into an elevated (administrator) Roblox process will "
                        "fail with access denied. Restart the loader as administrator if injection errors.");
        Toast(L"Not elevated: run the loader as administrator if Roblox is elevated.");
    }
    if (shared->busy.exchange(true)) return;
    shared->busyKind.store(5);
    shared->lastInjectState.store(-1);
    {
        std::lock_guard<std::mutex> lock(shared->messageMutex);
        shared->lastInjectMessage.clear();
    }
    pendingSelectPid = pid;
    pendingSelectUntil = GetTickCount64() + 60000;

    std::shared_ptr<LoaderShared> state = shared;
    std::thread([state, pid]() {
        AurionPayload::RuntimePayloads payloads;
        auto progress = [&state](const std::string& line) {
            state->log.add(LogLevel::Info, line);
        };
        try {
            state->log.add(LogLevel::Info, "Preparing payloads for PID " + std::to_string(pid) + "...");
            std::string error;
            if (!AurionPayload::StageAll(progress, payloads, error)) {
                state->log.add(LogLevel::Error, "Payload staging failed: " + error);
                LogRemovals(*state, AurionPayload::RemoveAll(payloads));
                state->lastInjectState.store(0);
                {
                    std::lock_guard<std::mutex> lock(state->messageMutex);
                    state->lastInjectMessage = error;
                }
                FinishInjectThread(*state);
                return;
            }

            state->busyKind.store(1);
            state->log.add(LogLevel::Info, "Injecting Module.dll into PID " + std::to_string(pid) + "...");
            const InjectResult result = InjectModule(pid, payloads.modulePath, progress);

            state->busyKind.store(6);
            if (result.moduleLoaded && !payloads.decompilerPath.empty())
                WaitForDecompilerLaunch(payloads);

            if (result.moduleLoaded)
            {
                // Verify registration before declaring success: attach
                // returning does not prove the module finished initializing
                // (its instance registration happens near the end of its
                // init thread). Poll the registry for this PID.
                bool registrationVerified = false;
                for (int attempt = 0; attempt < 60 && !registrationVerified; ++attempt)
                {
                    for (const InstanceRecord& inst : EnumerateInstances())
                    {
                        if (inst.pid == pid)
                        {
                            registrationVerified = true;
                            break;
                        }
                    }
                    if (!registrationVerified)
                        Sleep(500);
                }
                if (registrationVerified)
                {
                    state->log.add(LogLevel::Success, "Instance registered for PID " + std::to_string(pid) + ".");
                    // Cache is single-use: once the module is loaded in the target,
                    // drop %LOCALAPPDATA%\Aurion\payloads so nothing stays on disk.
                    AurionPayload::PurgePayloadCache(progress);
                }
                else
                {
                    state->log.add(LogLevel::Error,
                                   "Module loaded into PID " + std::to_string(pid) +
                                       " but its instance never registered within 30s. Execution will fall back to "
                                       "the legacy channel; check Logs.log next to Module.dll.");
                }
            }

            bool keepDecompilerForModule = false;
            if (result.moduleLoaded)
            {
                // Hide the staged payload name while the game keeps it
                // mapped: Windows refuses DeleteFile on a mapped image, but
                // renaming a running module is allowed. Rename to
                // cache.tmp, then arm delete-on-close so it unlinks itself
                // at unload when the share allows it; the PID-exit sweeper
                // remains the backstop either way.
                const std::wstring renamedPath =
                    payloads.modulePath.substr(0, payloads.modulePath.find_last_of(L"\\") + 1) + L"cache.tmp";
                if (MoveFileExW(payloads.modulePath.c_str(), renamedPath.c_str(), MOVEFILE_WRITE_THROUGH))
                {
                    payloads.modulePath = renamedPath;
                    DWORD armError = ERROR_SUCCESS;
                    if (ArmDeleteOnClose(renamedPath, armError))
                        state->log.add(LogLevel::Info,
                                       "Staged payload renamed to cache.tmp while in use (deleted when the game exits).");
                    else
                        state->log.add(LogLevel::Warn,
                                       "Staged payload renamed to cache.tmp but could not be armed delete-on-close (" +
                                           Win32ErrorText(armError) + "); PID-exit cleanup will remove it.");
                }
                else
                {
                    state->log.add(LogLevel::Warn,
                                   "Module.dll is in use; it will be removed when the game exits.");
                }

                // Same renaming for the staged decompiler.exe. Only arm
                // delete-on-close when the process already runs: Module.dll
                // launches the decompiler on its first request, which can
                // arrive minutes after inject, and deleting the unlaunched
                // file would leave the session with no decompiler at all.
                if (!payloads.decompilerPath.empty())
                {
                    const bool decompilerRunning = IsImageRunning(payloads.decompilerPath);
                    const std::wstring renamedDecompiler =
                        payloads.decompilerPath.substr(0, payloads.decompilerPath.find_last_of(L"\\") + 1) +
                        L"cache2.tmp";
                    if (MoveFileExW(payloads.decompilerPath.c_str(), renamedDecompiler.c_str(),
                                    MOVEFILE_WRITE_THROUGH))
                    {
                        payloads.decompilerPath = renamedDecompiler;
                        if (decompilerRunning || IsImageRunning(renamedDecompiler))
                        {
                            DWORD armError = ERROR_SUCCESS;
                            if (ArmDeleteOnClose(renamedDecompiler, armError))
                                state->log.add(LogLevel::Info,
                                               "Staged decompiler renamed to cache2.tmp (deleted when the server exits).");
                            else
                                state->log.add(LogLevel::Warn,
                                               "Staged decompiler renamed to cache2.tmp but could not be armed delete-on-close (" +
                                                   Win32ErrorText(armError) + "); PID-exit cleanup will remove it.");
                        }
                        else
                        {
                            keepDecompilerForModule = true;
                            state->log.add(LogLevel::Info,
                                           "Staged decompiler renamed to cache2.tmp; kept until Module.dll launches it.");
                        }
                    }
                }
            }

            // Injection is done. The visible staging directory is already
            // empty; the runtime copies are deleted now unless a mapped DLL or
            // running decompiler holds them (swept when this PID exits). Keep
            // the runtime folder intact while an unlaunched cache2.tmp waits
            // for Module.dll's first request.
            AurionPayload::RuntimePayloads cleanupPayloads = payloads;
            if (keepDecompilerForModule)
            {
                cleanupPayloads.decompilerPath.clear();
                cleanupPayloads.runtimeDirectory.clear();
            }
            LogRemovals(*state, AurionPayload::RemoveAll(cleanupPayloads));
            const bool leftovers =
                GetFileAttributesW(payloads.modulePath.c_str()) != INVALID_FILE_ATTRIBUTES ||
                (!keepDecompilerForModule && !payloads.decompilerPath.empty() &&
                 GetFileAttributesW(payloads.decompilerPath.c_str()) != INVALID_FILE_ATTRIBUTES) ||
                GetFileAttributesW(payloads.runtimeDirectory.c_str()) != INVALID_FILE_ATTRIBUTES;
            if (leftovers)
                StartRuntimeSweeper(state, pid, payloads, keepDecompilerForModule);

            if (result.ok) {
                const std::string message =
                    "Injected into PID " + std::to_string(pid) + " \u00B7 waiting for the instance to register";
                state->log.add(LogLevel::Success, "Attached to PID " + std::to_string(pid) +
                                                       " \u2014 module services are starting.");
                state->lastInjectState.store(1);
                std::lock_guard<std::mutex> lock(state->messageMutex);
                state->lastInjectMessage = message;
            } else {
                state->log.add(LogLevel::Error, "Injection failed for PID " + std::to_string(pid) + ": " + result.error);
                state->lastInjectState.store(0);
                std::lock_guard<std::mutex> lock(state->messageMutex);
                state->lastInjectMessage = result.error;
            }
            FinishInjectThread(*state);
        } catch (const std::exception& ex) {
            state->log.add(LogLevel::Error, std::string("Inject worker failed: ") + ex.what());
            LogRemovals(*state, AurionPayload::RemoveAll(payloads));
            state->lastInjectState.store(0);
            {
                std::lock_guard<std::mutex> lock(state->messageMutex);
                state->lastInjectMessage = ex.what();
            }
            FinishInjectThread(*state);
        } catch (...) {
            state->log.add(LogLevel::Error, "Inject worker failed with an unknown error.");
            LogRemovals(*state, AurionPayload::RemoveAll(payloads));
            state->lastInjectState.store(0);
            {
                std::lock_guard<std::mutex> lock(state->messageMutex);
                state->lastInjectMessage = "unknown inject worker error";
            }
            FinishInjectThread(*state);
        }
    }).detach();
    Invalidate();
}

std::wstring App::RobloxExePath() const {
    return FindInstalledRobloxExe();
}

void App::StartRobloxDownload() {
    if (!shared) return;
    if (shared->busy.load()) {
        Toast(L"Busy: " + BusyText());
        return;
    }
    if (!RobloxExePath().empty()) {
        Toast(L"Roblox is already installed - use Launch or Delete Roblox.");
        return;
    }
    if (shared->busy.exchange(true)) return;
    shared->busyKind.store(7);
    std::shared_ptr<LoaderShared> state = shared;
    std::thread([state]() {
        auto fail = [&state](const std::string& message) {
            state->log.add(LogLevel::Error, message);
            FinishInjectThread(*state);
        };
        try {
            const std::wstring archive = RobloxArchivePath();
            const std::wstring archiveDir = archive.substr(0, archive.find_last_of(L"\\/"));
            {
                std::error_code ec;
                if (!archiveDir.empty()) std::filesystem::create_directories(archiveDir, ec);
                if (ec) {
                    fail("Roblox download failed: could not create " + Narrow(archiveDir) + ": " +
                         Win32ErrorText(ec.value()));
                    return;
                }
            }
            state->log.add(LogLevel::Info, "Downloading Roblox client archive...");
            auto progress = [&state](const std::string& line) { state->log.add(LogLevel::Info, line); };
            std::string sha256;
            std::string error;
            if (!DownloadFileHttps(kRobloxArchiveUrl, archive, progress, sha256, error)) {
                fail("Roblox download failed: " + error);
                return;
            }
            state->log.add(LogLevel::Info, "Roblox archive downloaded. SHA-256: " + sha256);

            // Fail closed on a truncated, swapped or re-uploaded archive: only
            // the exact pinned bytes are ever handed to tar.exe.
            std::error_code sizeEc;
            const std::uintmax_t archiveBytes = std::filesystem::file_size(archive, sizeEc);
            if (sizeEc || archiveBytes != kRobloxArchiveSize || sha256 != kRobloxArchiveSha256) {
                DeleteFileW(archive.c_str());
                fail("Roblox archive failed verification (size " +
                     (sizeEc ? std::string("unreadable") : std::to_string(archiveBytes)) + ", expected " +
                     std::to_string(kRobloxArchiveSize) + "; SHA-256 " + sha256 + ")");
                return;
            }

            state->busyKind.store(8);
            const std::wstring local = LocalAppDataDirectory();
            const std::wstring versionsRoot =
                local.empty() ? std::wstring(L"Roblox\\Versions") : local + L"\\Roblox\\Versions";
            state->log.add(LogLevel::Info, "Extracting Roblox client to " + Narrow(versionsRoot) + "...");
            if (!ExtractRobloxArchive(archive, versionsRoot, error)) {
                DeleteFileW(archive.c_str());
                fail("Roblox extraction failed: " + error);
                return;
            }
            DeleteFileW(archive.c_str());

            // Detection pass: pick the freshly extracted RobloxPlayerBeta.exe.
            const std::wstring exe = FindInstalledRobloxExe();
            if (exe.empty()) {
                state->robloxInstalled.store(false);
                fail("Roblox archive extracted but no RobloxPlayerBeta.exe was found under "
                     "%LOCALAPPDATA%\\Roblox\\Versions or %ProgramFiles%\\Roblox\\Versions");
                return;
            }
            state->robloxInstalled.store(true);
            state->log.add(LogLevel::Success,
                           "Roblox installed: " + Narrow(exe) + " - use Launch Roblox, then Inject.");
            FinishInjectThread(*state);
        } catch (const std::exception& ex) {
            fail(std::string("Roblox download worker failed: ") + ex.what());
        } catch (...) {
            fail("Roblox download worker failed with an unknown error.");
        }
    }).detach();
    Invalidate();
}

void App::StartRobloxDelete() {
    if (!shared) return;
    if (shared->busy.load()) {
        Toast(L"Busy: " + BusyText());
        return;
    }
    RefreshProcesses();
    if (!processes.empty()) {
        Toast(L"Close Roblox before deleting it.");
        shared->log.add(LogLevel::Warn, "Delete Roblox requested while Roblox is running - close it first.");
        Invalidate();
        return;
    }
    if (RobloxExePath().empty()) {
        shared->robloxInstalled.store(false);
        shared->log.add(LogLevel::Info, "Delete Roblox: Roblox is not installed.");
        Toast(L"Roblox is not installed.");
        Invalidate();
        return;
    }
    if (shared->busy.exchange(true)) return;
    shared->busyKind.store(9);
    std::shared_ptr<LoaderShared> state = shared;
    std::thread([state]() {
        auto refreshInstalled = [&state]() { state->robloxInstalled.store(!FindInstalledRobloxExe().empty()); };
        try {
            // Every version folder under the roots detection scans that still
            // holds RobloxPlayerBeta.exe is a client install; remove it.
            std::vector<std::filesystem::path> targets;
            for (const std::wstring& root : RobloxVersionRoots()) {
                std::error_code ec;
                std::filesystem::directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec);
                const std::filesystem::directory_iterator end;
                for (; !ec && it != end; it.increment(ec)) {
                    std::error_code typeEc;
                    if (!it->is_directory(typeEc) || typeEc) continue;
                    std::error_code exeEc;
                    if (!std::filesystem::exists(it->path() / L"RobloxPlayerBeta.exe", exeEc)) continue;
                    targets.push_back(it->path());
                }
            }
            if (targets.empty()) {
                refreshInstalled();
                state->log.add(LogLevel::Warn, "Delete Roblox: no installed client folder was found.");
                FinishInjectThread(*state);
                return;
            }
            state->log.add(LogLevel::Info, "Deleting Roblox (" + std::to_string(targets.size()) + " version folder" +
                                               (targets.size() == 1 ? "" : "s") + ")...");
            size_t removed = 0;
            std::string firstError;
            for (const std::filesystem::path& dir : targets) {
                std::error_code ec;
                std::filesystem::remove_all(dir, ec);
                if (ec) {
                    if (firstError.empty())
                        firstError = Narrow(dir.wstring()) + ": " + Win32ErrorText(ec.value());
                    continue;
                }
                ++removed;
            }
            DeleteFileW(RobloxArchivePath().c_str());
            refreshInstalled();
            if (!state->robloxInstalled.load()) {
                state->log.add(LogLevel::Success, "Roblox deleted (" + std::to_string(removed) + " version folder" +
                                                       (removed == 1 ? "" : "s") +
                                                       " removed). Use Download Roblox to reinstall.");
            } else {
                state->log.add(LogLevel::Error, "Delete Roblox: some files could not be removed" +
                                                   (firstError.empty() ? std::string(".") : " (" + firstError + ")."));
            }
            FinishInjectThread(*state);
        } catch (const std::exception& ex) {
            state->log.add(LogLevel::Error, std::string("Delete Roblox worker failed: ") + ex.what());
            refreshInstalled();
            FinishInjectThread(*state);
        } catch (...) {
            state->log.add(LogLevel::Error, "Delete Roblox worker failed with an unknown error.");
            refreshInstalled();
            FinishInjectThread(*state);
        }
    }).detach();
    Invalidate();
}

void App::StartRobloxClose() {
    // Close every running Roblox client; explicit action behind the menu's
    // Close Roblox entry so Launch Roblox always launches instead of toggling.
    RefreshProcesses();
    if (processes.empty()) {
        Toast(L"No running Roblox process.");
        return;
    }
    int closed = 0;
    for (const RobloxProcess& proc : processes) {
        HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, proc.pid);
        if (!process) {
            if (shared)
                shared->log.add(LogLevel::Error,
                                "Close Roblox: could not open PID " + std::to_string(proc.pid) + ": " +
                                    Win32ErrorText(GetLastError()));
            continue;
        }
        if (TerminateProcess(process, 0)) {
            WaitForSingleObject(process, 3000);
            ++closed;
        } else if (shared) {
            shared->log.add(LogLevel::Error,
                            "Close Roblox: TerminateProcess failed for PID " + std::to_string(proc.pid) + ": " +
                                Win32ErrorText(GetLastError()));
        }
        CloseHandle(process);
    }
    RefreshProcesses();
    if (shared && closed > 0)
        shared->log.add(LogLevel::Success, "Closed Roblox (" + std::to_string(closed) + " process" +
                                               (closed == 1 ? ")." : "es)."));
    Toast(closed > 0 ? L"Roblox closed." : L"Could not close Roblox.");
    Invalidate();
}

void App::StartRobloxLaunch() {
    if (shared && shared->busy.load()) {
        Toast(L"Busy: " + BusyText());
        return;
    }
    const std::wstring exe = RobloxExePath();
    if (exe.empty()) {
        Toast(L"Roblox is not installed yet - use Download Roblox first.");
        if (shared)
            shared->log.add(LogLevel::Warn, "Launch Roblox requested but the client is not installed yet.");
        return;
    }
    const std::wstring workingDir = exe.substr(0, exe.find_last_of(L"\\"));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, workingDir.c_str(), &startup,
                        &process)) {
        const std::string error = Win32ErrorText(GetLastError());
        Toast(L"Could not launch Roblox.");
        if (shared)
            shared->log.add(LogLevel::Error, "Launch Roblox failed: " + error);
        return;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (shared)
        shared->log.add(LogLevel::Success, "Launched Roblox: " + Narrow(exe));
    Toast(L"Roblox launching...");
    RefreshProcesses();
}

void App::DiscordRpcLoop(std::shared_ptr<LoaderShared> state) {
    auto sleepStopAware = [this](int slices) {
        for (int i = 0; i < slices && !discordRpcStop.load(); ++i)
            Sleep(250);
    };
    while (!discordRpcStop.load()) {
        HANDLE pipe = ConnectDiscordPipe();
        if (pipe == INVALID_HANDLE_VALUE) {
            sleepStopAware(20); // Discord not running yet; retry in ~5s
            continue;
        }
        discordPipe = pipe;
        bool connected = false;
        {
            const std::string clientId = ResolveDiscordClientId(*this);
            const std::string handshake = nlohmann::json{ { "v", 1 }, { "client_id", clientId } }.dump();
            if (SendDiscordFrame(pipe, 0, handshake)) {
                uint32_t opcode = 0;
                std::string payload;
                connected = ReadDiscordFrame(pipe, opcode, payload);
                if (connected) {
                    // READY payload carries the logged-in Discord account.
                    try {
                        const std::string userName =
                            nlohmann::json::parse(payload)
                                .value("data", nlohmann::json::object())
                                .value("user", nlohmann::json::object())
                                .value("username", std::string{});
                        if (!userName.empty()) {
                            std::lock_guard<std::mutex> lock(discordStateMutex);
                            discordUser = userName;
                        }
                    } catch (...) {
                    }
                }
            }
        }
        if (connected) {
            std::string lastSentState;
            long long nonceCounter = 0;
            const long long sessionStart = static_cast<long long>(std::time(nullptr));
            auto sendActivity = [&](const std::string& activityState) {
                const nlohmann::json activity = {
                    { "details", "Playing Aurion V1" },
                    { "state", activityState.empty() ? "Aurion V1 Loader" : activityState },
                    { "timestamps", { { "start", sessionStart } } },
                    { "assets", { { "large_image", kDiscordLargeImage }, { "large_text", "Aurion V1" } } },
                    { "instance", false },
                };
                const nlohmann::json root = {
                    { "cmd", "SET_ACTIVITY" },
                    { "args", { { "pid", static_cast<long long>(GetCurrentProcessId()) }, { "activity", activity } } },
                    { "nonce", std::to_string(++nonceCounter) },
                };
                return SendDiscordFrame(pipe, 1, root.dump());
            };
            // Poll the pipe so account/state changes refresh the presence
            // without waiting for inbound frames.
            while (!discordRpcStop.load()) {
                std::string stateNow;
                {
                    std::lock_guard<std::mutex> lock(discordStateMutex);
                    stateNow = discordState;
                }
                if (stateNow != lastSentState) {
                    if (!sendActivity(stateNow))
                        break;
                    lastSentState = stateNow;
                }
                DWORD available = 0;
                if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr))
                    break;
                if (available >= 8) {
                    uint32_t opcode = 0;
                    std::string payload;
                    if (!ReadDiscordFrame(pipe, opcode, payload))
                        break;
                    if (opcode == 3) // PING -> PONG
                        SendDiscordFrame(pipe, 4, payload);
                    else if (opcode == 2) // CLOSE
                        break;
                    else if (opcode == 1 && state) {
                        // Surface Discord's verdict on our SET_ACTIVITY so a
                        // rejected presence is diagnosable from OUTPUT.
                        try {
                            const nlohmann::json frame = nlohmann::json::parse(payload);
                            if (frame.value("cmd", std::string{}) == "SET_ACTIVITY") {
                                if (frame.value("evt", std::string{}) == "ERROR") {
                                    const auto data = frame.value("data", nlohmann::json::object());
                                    state->log.add(LogLevel::Error,
                                                   "Discord RPC activity rejected (code " +
                                                       std::to_string(data.value("code", -1)) +
                                                       "): " + data.value("message", payload.substr(0, 160)));
                                } else {
                                    state->log.add(LogLevel::Info, "Discord RPC activity accepted: Playing Aurion V1");
                                }
                            }
                        } catch (...) {
                        }
                    }
                } else {
                    Sleep(200);
                }
            }
        }
        CloseHandle(pipe);
        if (discordPipe == pipe)
            discordPipe = nullptr;
        sleepStopAware(8); // reconnect delay (~2s); loop re-checks stop
    }
}

void App::StartDiscordRpc() {
    if (ResolveDiscordClientId(*this).empty()) {
        if (shared)
            shared->log.add(LogLevel::Warn,
                            "Discord RPC disabled: no Discord Application ID configured (loader.ini "
                            "discord_client_id, AURION_DISCORD_CLIENT_ID env var, or built-in default).");
        return;
    }
    if (discordRpcThread.joinable())
        return;
    discordRpcStop.store(false);
    std::shared_ptr<LoaderShared> state = shared;
    discordRpcThread = std::thread([this, state]() { DiscordRpcLoop(state); });
}

void App::StopDiscordRpc() {
    discordRpcStop.store(true);
    if (discordRpcThread.joinable()) {
        CancelSynchronousIo(discordRpcThread.native_handle());
        discordRpcThread.join();
    }
}

namespace {
// ScriptBlox caps every response at max=20 and rejects page * max > 10,000
// ("Too many results!"), so a single sorted query exposes only a 10k window.
// The catalogue is larger than that, so the loader walks several sort windows
// (newest/oldest updated, created, views and likes), dedupes by script id and
// keeps going until the API-reported catalogue total is reached, bounded by
// kHubScriptBloxMaxScripts.
constexpr int kHubScriptBloxPageSize = 20;
constexpr int kHubScriptBloxWindowPages = 500;
constexpr int kHubScriptBloxMaxScripts = 9999999;
constexpr int kHubScriptBloxWorkers = 12;
constexpr int kHubFailureStormThreshold = 24;

struct HubSortWindow {
    const wchar_t* sortBy; // nullptr -> default home listing
    const wchar_t* order;
};

constexpr HubSortWindow kHubSortWindows[] = {
    { nullptr, nullptr },           // newest updated (home listing)
    { L"views", L"desc" },          // most viewed
    { L"createdAt", L"desc" },      // newest created
    { L"updatedAt", L"asc" },       // oldest updated
    { L"createdAt", L"asc" },       // oldest created
    { L"views", L"asc" },           // least viewed
    { L"likeCount", L"desc" },      // most liked
    { L"likeCount", L"asc" },       // least liked
    { L"dislikeCount", L"desc" },
    { L"dislikeCount", L"asc" },
};

struct HubPageData {
    std::vector<HubScript> entries;
    int totalPages = 0;
    bool scriptsArrayEmpty = false;
};

bool ParseHubPage(const std::string& body, int page, HubPageData& out, std::string& error,
                  bool markFeatured = false, int ageBase = 0) {
    nlohmann::json root;
    try {
        root = nlohmann::json::parse(body);
    } catch (const std::exception& ex) {
        error = std::string("Script Hub response parse failed: ") + ex.what();
        return false;
    }
    auto jsonString = [](const nlohmann::json& object, const char* key,
                         const std::string& fallback = {}) -> std::string {
        if (!object.is_object())
            return fallback;
        const auto it = object.find(key);
        return (it != object.end() && it->is_string()) ? it->get<std::string>() : fallback;
    };
    auto jsonBool = [](const nlohmann::json& object, const char* key) -> bool {
        if (!object.is_object())
            return false;
        const auto it = object.find(key);
        return (it != object.end() && it->is_boolean()) ? it->get<bool>() : false;
    };
    auto jsonInt = [](const nlohmann::json& object, const char* key) -> long long {
        if (!object.is_object())
            return 0;
        const auto it = object.find(key);
        if (it == object.end())
            return 0;
        if (it->is_number_integer())
            return it->get<long long>();
        if (it->is_number_unsigned())
            return static_cast<long long>(it->get<unsigned long long>());
        if (it->is_number_float())
            return static_cast<long long>(it->get<double>());
        return 0;
    };
    const nlohmann::json result =
        (root.is_object() && root.contains("result") && root["result"].is_object())
            ? root["result"]
            : nlohmann::json::object();
    const nlohmann::json scriptsIt =
        (result.contains("scripts") && result["scripts"].is_array()) ? result["scripts"] : nlohmann::json::array();
    if (scriptsIt.empty()) {
        out.scriptsArrayEmpty = true;
        out.totalPages = page;
        return true;
    }
    const long long parsedTotalPages = jsonInt(result, "totalPages");
    out.totalPages = parsedTotalPages > 0
                         ? static_cast<int>(std::min<long long>(parsedTotalPages, INT_MAX))
                         : page;
    int index = 0;
    for (const auto& item : scriptsIt) {
        if (!item.is_object())
            continue;
        const std::string code = jsonString(item, "script");
        if (code.empty() || code.size() > 1024u * 1024u)
            continue;
        HubScript entry;
        entry.id = jsonString(item, "_id");
        entry.source = L"ScriptBlox";
        entry.title = Widen(jsonString(item, "title", "Untitled"));
        const nlohmann::json game =
            (item.contains("game") && item["game"].is_object()) ? item["game"] : nlohmann::json::object();
        std::string gameName = jsonString(game, "name");
        if (gameName.empty())
            gameName = "ScriptBlox";
        entry.sourceTag = Widen(gameName);
        {
            std::string image = jsonString(item, "image");
            if (image.empty())
                image = jsonString(game, "imageUrl");
            if (!image.empty()) {
                std::wstring imageUrl = Widen(image);
                if (imageUrl.rfind(L"http://", 0) != 0 && imageUrl.rfind(L"https://", 0) != 0)
                    imageUrl =
                        L"https://scriptblox.com" + (imageUrl.starts_with(L"/") ? imageUrl : L"/" + imageUrl);
                entry.imageUrl = imageUrl;
            }
        }
        entry.verified = jsonBool(item, "verified");
        entry.key = jsonBool(item, "key") && !jsonBool(item, "keyless");
        entry.patched = jsonBool(item, "isPatched");
        const long long views = jsonInt(item, "views");
        const long long likes = jsonInt(item, "likeCount");
        entry.views = static_cast<int>(std::clamp<long long>(views, 0, INT_MAX));
        entry.likes = static_cast<int>(std::clamp<long long>(likes, 0, INT_MAX));
        entry.featured = markFeatured && page == 1 && index < 4;
        entry.art = index % 8;
        entry.age = ageBase + (page - 1) * kHubScriptBloxPageSize + index;
        const std::wstring wideCode = Widen(code);
        std::wstring current;
        for (wchar_t ch : wideCode) {
            if (ch == L'\n') {
                if (!current.empty() && current.back() == L'\r')
                    current.pop_back();
                entry.lines.push_back(current);
                current.clear();
            } else {
                current.push_back(ch);
            }
        }
        if (!current.empty() || entry.lines.empty())
            entry.lines.push_back(current);
        out.entries.push_back(std::move(entry));
        ++index;
    }
    return true;
}

std::wstring HubThumbCacheDir() {
    std::wstring cacheDir = L"thumbcache";
    wchar_t localAppData[MAX_PATH]{};
    const DWORD envLength =
        GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, static_cast<DWORD>(std::size(localAppData)));
    if (envLength > 0 && envLength < std::size(localAppData))
        cacheDir = std::wstring(localAppData, envLength) + L"\\AurionV1Loader\\thumbcache";
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);
    return ec ? std::wstring{} : cacheDir;
}

bool HubThumbCachePath(const std::wstring& cacheDir, const std::wstring& imageUrl, std::wstring& outPath) {
    if (cacheDir.empty() || imageUrl.empty())
        return false;
    const std::string urlNarrow = Narrow(imageUrl);
    uint64_t hash = 1469598103934665603ull;
    for (unsigned char c : urlNarrow) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    char nameBuf[32]{};
    std::snprintf(nameBuf, sizeof(nameBuf), "%016llx", static_cast<unsigned long long>(hash));
    std::wstring ext = L".png";
    const std::string clean = urlNarrow.substr(0, urlNarrow.find('?'));
    const size_t slash = clean.find_last_of('/');
    const size_t dot = clean.find_last_of('.');
    if (slash != std::string::npos && dot != std::string::npos && dot > slash) {
        std::string candidate = clean.substr(dot);
        for (char& c : candidate)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (candidate == ".png" || candidate == ".jpg" || candidate == ".jpeg" ||
            candidate == ".webp" || candidate == ".gif" || candidate == ".bmp")
            ext = Widen(candidate);
    }
    outPath = cacheDir + L"\\" + Widen(nameBuf) + ext;
    return true;
}
} // namespace

void App::StartHubFetch(bool force) {
    if (hubLoaded.load() && !force)
        return;
    if (hubStop.load())
        return;
    if (hubLoading.exchange(true)) {
        // A refresh landed while the current prefetch is still running: bump
        // the generation so the in-flight responses are discarded, and let
        // RenderHub replay the request once hubLoading clears.
        hubGeneration.fetch_add(1);
        hubReloadPending.store(true);
        Invalidate();
        return;
    }
    const int generation = hubGeneration.fetch_add(1) + 1;
    hubReloadPending.store(false);
    hubLastFailTick.store(0);
    hubTotalTarget.store(0);
    if (hubFetchThread.joinable())
        hubFetchThread.join();
    {
        std::lock_guard<std::mutex> lock(hubThumbMutex);
        hubThumbQueue.clear();
    }
    if (!hubThumbThread.joinable())
        hubThumbThread = std::thread([this]() { HubThumbWorker(); });
    std::shared_ptr<LoaderShared> state = shared;
    hubFetchThread = std::thread([this, state, generation]() {
        auto stopped = [this, generation]() {
            return hubStop.load() || hubGeneration.load() != generation;
        };
        auto abortStale = [this]() {
            hubLoading.store(false);
            Invalidate();
        };
        auto logTo = [state](LogLevel level, const std::string& line) {
            if (state)
                state->log.add(level, line);
        };
        try {
            constexpr int kWindowCount = static_cast<int>(std::size(kHubSortWindows));
            auto makeUrl = [](int window, int page) -> std::wstring {
                std::wstring url = L"https://scriptblox.com/api/script/fetch?page=" + std::to_wstring(page) +
                                   L"&max=" + std::to_wstring(kHubScriptBloxPageSize);
                if (window >= 0 && window < kWindowCount && kHubSortWindows[window].sortBy) {
                    url += L"&sortBy=" + std::wstring(kHubSortWindows[window].sortBy) + L"&order=" +
                           kHubSortWindows[window].order;
                }
                return url;
            };
            const std::wstring cacheDir = HubThumbCacheDir();

            // Thumbnails are queued on demand for cards that enter the viewport,
            // not for every prefetched entry (that would be gigabytes of
            // downloads); only already-cached files are attached here.
            auto mergePage = [&](std::vector<HubScript>&& entries, bool replace) -> int {
                const int incoming = static_cast<int>(entries.size());
                for (HubScript& entry : entries) {
                    std::wstring cachePath;
                    if (HubThumbCachePath(cacheDir, entry.imageUrl, cachePath) &&
                        IsRegularFilePath(cachePath))
                        entry.imagePath = cachePath;
                }
                int added = 0;
                {
                    std::lock_guard<std::mutex> lock(hubMutex);
                    if (stopped())
                        return -1;
                    if (replace) {
                        std::vector<HubScript> merged = std::move(entries);
                        for (HubScript& old : hub) {
                            if (old.source != L"ScriptBlox")
                                merged.push_back(std::move(old));
                        }
                        hub.swap(merged);
                        added = incoming;
                    } else {
                        std::unordered_set<std::string> seen;
                        seen.reserve(hub.size() + entries.size());
                        for (const HubScript& old : hub) {
                            if (!old.id.empty())
                                seen.insert(old.id);
                        }
                        for (HubScript& entry : entries) {
                            if (!entry.id.empty() && !seen.insert(entry.id).second)
                                continue;
                            hub.push_back(std::move(entry));
                            ++added;
                        }
                    }
                }
                if (added > 0) {
                    ++hubCatalogVersion;
                    Invalidate();
                }
                return added;
            };

            std::string body;
            std::string error;
            if (!HttpGetTextHttps(makeUrl(0, 1), body, error)) {
                if (stopped()) {
                    abortStale();
                    return;
                }
                logTo(LogLevel::Error, "Script Hub fetch failed: " + error + " (keeping current catalog)");
                hubLastFailTick.store(GetTickCount64());
                hubLoading.store(false);
                Invalidate();
                return;
            }
            if (stopped()) {
                abortStale();
                return;
            }
            HubPageData first;
            std::string parseError;
            if (!ParseHubPage(body, 1, first, parseError, true, 0)) {
                logTo(LogLevel::Error, parseError + " (keeping current catalog)");
                hubLastFailTick.store(GetTickCount64());
                hubLoading.store(false);
                Invalidate();
                return;
            }
            if (first.scriptsArrayEmpty) {
                hubLastFailTick.store(GetTickCount64());
                hubLoading.store(false);
                Invalidate();
                return;
            }
            if (first.entries.empty()) {
                hubLastFailTick.store(GetTickCount64());
                hubLoading.store(false);
                Invalidate();
                return;
            }
            const long long catalogEstimate =
                static_cast<long long>(std::max(1, first.totalPages)) * kHubScriptBloxPageSize;
            const int targetCount = static_cast<int>(
                std::clamp<long long>(catalogEstimate, 0, kHubScriptBloxMaxScripts));
            hubTotalTarget.store(targetCount);
            const int firstAdded = mergePage(std::move(first.entries), true);
            if (firstAdded < 0) {
                abortStale();
                return;
            }
            hubLoaded.store(true);

            const int lastPage = std::clamp(first.totalPages > 0 ? first.totalPages : 1, 1,
                                            kHubScriptBloxWindowPages);
            // Job 0 (window 0, page 1) was fetched above; the rest of the
            // windows walk the same bounded page range in different sort
            // orders, deduping by script id until the reported total is met.
            const long long totalJobsLL = static_cast<long long>(lastPage) * kWindowCount;
            const int totalJobs = static_cast<int>(std::min<long long>(totalJobsLL, INT_MAX));
            std::atomic<int> nextJob{1};
            std::atomic<bool> pageFailed{false};
            std::atomic<int> failedCount{0};
            std::atomic<int> collected{firstAdded};
            std::atomic<bool> targetReached{targetCount > 0 && firstAdded >= targetCount};
            std::atomic<bool> windowEnded[kWindowCount];
            for (int i = 0; i < kWindowCount; ++i)
                windowEnded[i].store(false);
            std::mutex failMutex;
            std::string failText;
            auto noteFailure = [&](std::string message) {
                {
                    std::lock_guard<std::mutex> lock(failMutex);
                    if (failText.empty())
                        failText = std::move(message);
                }
                // A handful of page errors is survivable (the rest of the
                // catalog still prefetches); a storm means the network is down.
                if (failedCount.fetch_add(1) + 1 >= kHubFailureStormThreshold)
                    pageFailed.store(true);
            };
            auto worker = [&]() {
                for (;;) {
                    if (stopped() || pageFailed.load() || targetReached.load())
                        return;
                    const int job = nextJob.fetch_add(1);
                    if (job >= totalJobs)
                        return;
                    const int window = job / lastPage;
                    const int page = job % lastPage + 1;
                    if (window >= kWindowCount || windowEnded[window].load())
                        continue;
                    std::string pageBody;
                    std::string pageError;
                    bool fetched = false;
                    for (int attempt = 0; attempt < 2; ++attempt) {
                        if (stopped() || pageFailed.load() || targetReached.load())
                            return;
                        if (HttpGetTextHttps(makeUrl(window, page), pageBody, pageError)) {
                            fetched = true;
                            break;
                        }
                        if (attempt == 0)
                            Sleep(250);
                    }
                    if (!fetched) {
                        if (!stopped())
                            noteFailure("window " + std::to_string(window) + " page " +
                                        std::to_string(page) + " failed: " + pageError);
                        continue;
                    }
                    if (stopped() || pageFailed.load())
                        return;
                    HubPageData data;
                    std::string perr;
                    const int ageBase = window * lastPage * kHubScriptBloxPageSize;
                    if (!ParseHubPage(pageBody, page, data, perr, false, ageBase)) {
                        noteFailure("window " + std::to_string(window) + " page " +
                                    std::to_string(page) + ": " + perr);
                        continue;
                    }
                    if (data.scriptsArrayEmpty) {
                        windowEnded[window].store(true);
                        continue;
                    }
                    if (data.entries.empty()) {
                        noteFailure("window " + std::to_string(window) + " page " +
                                    std::to_string(page) + " returned no usable scripts");
                        continue;
                    }
                    const int added = mergePage(std::move(data.entries), false);
                    if (added < 0)
                        return;
                    if (added > 0) {
                        const int now = collected.fetch_add(added) + added;
                        if (targetCount > 0 && now >= targetCount)
                            targetReached.store(true);
                    }
                }
            };
            const int workerCount = std::max(0, std::min(kHubScriptBloxWorkers, totalJobs - 1));
            std::vector<std::thread> workers;
            workers.reserve(static_cast<size_t>(workerCount));
            for (int i = 0; i < workerCount; ++i)
                workers.emplace_back(worker);
            for (std::thread& t : workers)
                t.join();
            if (stopped()) {
                abortStale();
                return;
            }

            size_t total = 0;
            {
                std::lock_guard<std::mutex> lock(hubMutex);
                for (const HubScript& s : hub) {
                    if (s.source == L"ScriptBlox")
                        ++total;
                }
            }
            std::string failure;
            {
                std::lock_guard<std::mutex> lock(failMutex);
                failure = failText;
            }
            if (failure.empty()) {
                logTo(LogLevel::Info, "Script Hub: loaded " + std::to_string(total) +
                                          " scripts from ScriptBlox (API total ~" +
                                          std::to_string(targetCount) + ")");
            } else {
                logTo(LogLevel::Warn, "Script Hub: loaded " + std::to_string(total) +
                                          " scripts from ScriptBlox (" +
                                          std::to_string(failedCount.load()) + " page(s) failed; first: " +
                                          failure + ")");
            }
            hubLoading.store(false);
            Invalidate();
        } catch (const std::exception& ex) {
            if (stopped()) {
                abortStale();
            } else {
                logTo(LogLevel::Error, std::string("Script Hub fetch failed: ") + ex.what());
                hubLastFailTick.store(GetTickCount64());
                hubLoading.store(false);
                Invalidate();
            }
        } catch (...) {
            if (stopped()) {
                abortStale();
            } else {
                logTo(LogLevel::Error, "Script Hub fetch failed with an unknown error.");
                hubLastFailTick.store(GetTickCount64());
                hubLoading.store(false);
                Invalidate();
            }
        }
    });
}

void App::StopHubFetch() {
    hubStop.store(true);
    {
        std::lock_guard<std::mutex> lock(hubThumbMutex);
        hubThumbStop.store(true);
        hubThumbQueue.clear();
    }
    hubThumbCv.notify_all();
    if (hubFetchThread.joinable())
        hubFetchThread.join();
    if (hubThumbThread.joinable())
        hubThumbThread.join();
}

void App::HubThumbWorker() {
    for (;;) {
        HubThumbJob job;
        {
            std::unique_lock<std::mutex> lock(hubThumbMutex);
            hubThumbCv.wait(lock, [this]() {
                return hubThumbStop.load() || !hubThumbQueue.empty();
            });
            if (hubThumbStop.load())
                return;
            job = std::move(hubThumbQueue.front());
            hubThumbQueue.pop_front();
        }
        if (hubStop.load() || hubGeneration.load() != job.generation)
            continue;
        std::string sha;
        std::string error;
        if (!DownloadFileHttps(job.imageUrl.c_str(), job.cachePath, nullptr, sha, error))
            continue;
        if (hubStop.load() || hubGeneration.load() != job.generation)
            continue;
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(hubMutex);
            if (hubStop.load() || hubGeneration.load() != job.generation)
                continue;
            for (HubScript& s : hub) {
                if (s.source != L"ScriptBlox")
                    continue;
                if ((!job.id.empty() && s.id == job.id) ||
                    (job.id.empty() && s.imageUrl == job.imageUrl)) {
                    if (s.imagePath != job.cachePath) {
                        s.imagePath = job.cachePath;
                        changed = true;
                    }
                    break;
                }
            }
        }
        if (changed)
            Invalidate();
    }
}

void App::QueueHubThumbnails(const std::vector<int>& indices) {
    if (indices.empty() || hubStop.load() || hubThumbStop.load())
        return;
    const int generation = hubGeneration.load();
    const std::wstring cacheDir = HubThumbCacheDir();
    std::vector<HubThumbJob> jobs;
    bool hitCache = false;
    {
        std::lock_guard<std::mutex> lock(hubMutex);
        for (int index : indices) {
            if (index < 0 || index >= static_cast<int>(hub.size()))
                continue;
            HubScript& s = hub[static_cast<size_t>(index)];
            if (s.source != L"ScriptBlox" || !s.imagePath.empty() || s.thumbRequested || s.imageUrl.empty())
                continue;
            std::wstring cachePath;
            if (!HubThumbCachePath(cacheDir, s.imageUrl, cachePath))
                continue;
            if (IsRegularFilePath(cachePath)) {
                s.imagePath = cachePath;
                hitCache = true;
                continue;
            }
            s.thumbRequested = true;
            HubThumbJob job;
            job.generation = generation;
            job.id = s.id;
            job.imageUrl = s.imageUrl;
            job.cachePath = cachePath;
            jobs.push_back(std::move(job));
        }
    }
    if (hitCache)
        Invalidate();
    if (jobs.empty())
        return;
    if (!hubThumbThread.joinable())
        hubThumbThread = std::thread([this]() { HubThumbWorker(); });
    {
        std::lock_guard<std::mutex> lock(hubThumbMutex);
        for (HubThumbJob& job : jobs)
            hubThumbQueue.push_back(std::move(job));
    }
    hubThumbCv.notify_one();
}

void App::StartExecute() {
    if (!shared) return;
    if (!ActiveIsScript()) {
        Toast(L"No script tab open \u2014 create or open one first.");
        return;
    }
    const Tab& tab = ActiveTab();
    StartExecuteText(JoinLinesW(tab.lines, L"\n"), true);
}

bool App::StartExecuteText(const std::wstring& text, bool fromEditor) {
    if (!shared) return false;
    const std::string script = Narrow(text);
    // A background ping must not gate Execute: ping holds `busy` for up to
    // its IO timeout per instance, which read as send delay. Only inject /
    // execute / staging work blocks a send.
    const bool busyPingOnly = shared->busy.load() && shared->busyKind.load() == 3;
    if (shared->busy.load() && !busyPingOnly) {
        Toast(L"Busy: " + BusyText());
        return false;
    }
    if (instances.empty())
        RefreshInstances();
    if (TrimCopy(script).empty()) {
        shared->log.add(LogLevel::Warn,
                        fromEditor ? "Nothing to execute: the editor is empty."
                                   : "Nothing to execute: the script is empty.");
        Toast(fromEditor ? L"Nothing to execute: the editor is empty."
                         : L"Nothing to execute: the script is empty.");
        Invalidate();
        return false;
    }
    if (script.size() > kMaxScriptBytes) {
        shared->log.add(LogLevel::Error, "Script is " + std::to_string(script.size()) +
                                             " bytes; the instance protocol caps scripts at 64 MB.");
        Toast(L"Script is larger than the 64 MB instance limit.");
        Invalidate();
        return false;
    }

    std::vector<InstanceRecord> targets;
    if (targetAll) {
        targets = instances;
    } else {
        for (const InstanceRecord& instance : instances) {
            if (selectedInstances.count(instance.id) != 0) targets.push_back(instance);
        }
    }

    if (targets.empty() && !fromEditor && !instances.empty()) {
        // ScriptBlox one-click launch: if no instance is ticked, target the
        // registered instances instead of bouncing back with a selection error.
        targets = instances;
        shared->log.add(LogLevel::Info, "No instance selected \u2014 targeting " +
                                            std::to_string(targets.size()) +
                                            (targets.size() == 1 ? " active instance." : " active instances."));
    }

    if (targets.empty()) {
        if (!instances.empty()) {
            shared->log.add(LogLevel::Warn,
                            "No target instance selected \u2014 tick an instance on the left or switch the target mode to All.");
            Toast(L"No target instance selected.");
            Invalidate();
            return false;
        }
        if (!busyPingOnly && shared->busy.exchange(true)) return false;
        shared->busy.store(true);
        shared->busyKind.store(4);
        std::shared_ptr<LoaderShared> state = shared;
        state->log.add(LogLevel::Info, "No registered instance; trying legacy 127.0.0.1:7799...");
        std::thread([state, script]() {
            std::string error;
            if (SendLegacyScript(script, error))
                state->log.add(LogLevel::Success, "Sent " + std::to_string(script.size()) +
                                                      " bytes over the legacy channel (fire-and-forget, no result).");
            else
            {
                state->log.add(LogLevel::Error, "Legacy send failed: " + error);
                state->log.add(LogLevel::Warn,
                               "Hint: no Module is listening yet - launch Roblox, click Inject (as administrator if needed), then execute again.");
            }
            state->busyKind.store(0);
            state->busy.store(false);
        }).detach();
        Invalidate();
        return true;
    }

    if (!busyPingOnly && shared->busy.exchange(true)) return false;
    shared->busy.store(true);
    shared->busyKind.store(2);
    std::shared_ptr<LoaderShared> state = shared;
    state->log.add(LogLevel::Info, "Executing " + std::to_string(script.size()) + " bytes on " +
                                       std::to_string(targets.size()) +
                                       (targets.size() == 1 ? " instance..." : " instances..."));
    std::thread([state, targets, script]() {
        std::vector<std::thread> workers;
        workers.reserve(targets.size());
        for (const InstanceRecord& target : targets) {
            workers.emplace_back([state, target, script]() {
                const ControlResult result = ExecuteOnInstance(target, script);
                const std::string prefix = InstancePrefix(target);
                switch (result.outcome) {
                case ControlOutcome::Success:
                    state->log.add(LogLevel::Success, prefix + result.message);
                    break;
                case ControlOutcome::Queued:
                    state->log.add(LogLevel::Warn,
                                   prefix + result.message + " (may still run later; re-sending would duplicate it)");
                    break;
                case ControlOutcome::Rejected:
                    state->log.add(LogLevel::Warn, prefix + result.message);
                    break;
                case ControlOutcome::Failed:
                    state->log.add(LogLevel::Error, prefix + result.message);
                    break;
                case ControlOutcome::TransportError:
                    state->log.add(LogLevel::Error, prefix + "No control response \u2014 " + result.message);
                    break;
                }
            });
        }
        for (std::thread& worker : workers) worker.join();
        state->busyKind.store(0);
        state->busy.store(false);
    }).detach();
    Invalidate();
    return true;
}

void App::StartPing() {
    if (!shared) return;
    if (instances.empty()) {
        shared->log.add(LogLevel::Warn, "No instances to ping.");
        Toast(L"No instances to ping.");
        Invalidate();
        return;
    }
    if (shared->busy.exchange(true)) return;
    shared->busyKind.store(3);
    std::shared_ptr<LoaderShared> state = shared;
    const std::vector<InstanceRecord> targets = instances;
    state->log.add(LogLevel::Info, "Pinging " + std::to_string(targets.size()) +
                                       (targets.size() == 1 ? " instance..." : " instances..."));
    std::thread([state, targets]() {
        for (const InstanceRecord& target : targets) {
            const ControlResult result = PingInstance(target);
            const std::string prefix = InstancePrefix(target);
            if (result.outcome == ControlOutcome::Success) {
                std::string detail = result.message;
                const nlohmann::json json = nlohmann::json::parse(result.message, nullptr, false);
                if (!json.is_discarded() && json.is_object()) {
                    const std::string version = JsonFieldText(json, "version");
                    const std::string ordinal = JsonFieldText(json, "ordinal");
                    const std::string instanceId = JsonFieldText(json, "instanceId");
                    detail = "pong \u00B7 " + (version.empty() ? std::string("version ?") : "v" + version);
                    if (!ordinal.empty()) detail += " \u00B7 ordinal " + ordinal;
                    if (!instanceId.empty()) detail += " \u00B7 " + instanceId;
                }
                state->log.add(LogLevel::Success, prefix + detail);
            } else {
                state->log.add(LogLevel::Error, prefix + "Ping failed \u2014 " +
                                                    (result.message.empty() ? "no response" : result.message));
            }
        }
        state->busyKind.store(0);
        state->busy.store(false);
    }).detach();
    Invalidate();
}

// ===========================================================================
// Script file I/O
// ===========================================================================

bool App::OpenScriptFromDialog() {
    if (!shared) return false;
    std::wstring path = ActiveIsScript() ? ActiveTab().path : std::wstring();
    if (!PickOpenFile(hwnd, FileKind::LuaScript, path)) return false;
    std::string text;
    std::string error;
    if (!ReadTextFileUtf8(path, text, error)) {
        shared->log.add(LogLevel::Error, "Could not open " + Narrow(path) + ": " + error);
        Toast(L"Could not open that file.");
        Invalidate();
        return false;
    }
    const std::wstring title = FileNameOf(path);
    NewScript(title, Widen(text), path);
    config.lastScriptPath = path;
    SaveConfig(config);
    shared->log.add(LogLevel::Info, "Opened " + Narrow(path) + " (" + std::to_string(text.size()) + " bytes)");
    if (text.size() > kMaxScriptBytes)
        shared->log.add(LogLevel::Warn, "This script is larger than the 64 MB instance limit and cannot be executed.");
    Toast(L"Opened " + title);
    Invalidate();
    return true;
}

bool App::SaveTab(size_t index, bool saveAs) {
    if (!shared || index >= tabs.size() || tabs[index].kind != TabKind::Script) return false;
    Tab& t = tabs[index];
    std::wstring path = t.path;
    if (saveAs || path.empty()) {
        const std::wstring suggested = path.empty() ? t.title + L".lua" : FileNameOf(path);
        if (!PickSaveFile(hwnd, FileKind::LuaScript, path, suggested)) return false;
    }
    const std::string text = Narrow(JoinLinesW(t.lines, L"\r\n"));
    std::string error;
    if (!WriteTextFileUtf8(path, text, error)) {
        shared->log.add(LogLevel::Error, "Could not save " + Narrow(path) + ": " + error);
        Toast(L"Could not save that file.");
        Invalidate();
        return false;
    }
    t.path = path;
    t.title = FileNameOf(path);
    t.dirty = false;
    t.autosaveSnapshot = text;
    t.lastAutosaveTick = GetTickCount64();
    {
        WIN32_FILE_ATTRIBUTE_DATA attrs{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attrs)) {
            t.autosaveMtime = (static_cast<ULONGLONG>(attrs.ftLastWriteTime.dwHighDateTime) << 32) |
                              attrs.ftLastWriteTime.dwLowDateTime;
            t.autosaveSize = (static_cast<ULONGLONG>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow;
        }
    }
    config.lastScriptPath = path;
    SaveConfig(config);
    AddRecent(t.title, path);
    shared->log.add(LogLevel::Success, "Saved " + Narrow(path) + " (" + std::to_string(text.size()) + " bytes)");
    Toast(L"Saved " + t.title);
    Invalidate();
    return true;
}

bool App::SaveActiveScript(bool saveAs) {
    if (!ActiveIsScript()) return false;
    return SaveTab(static_cast<size_t>(activeTab), saveAs);
}

bool App::AnyDirty() const {
    return std::any_of(tabs.begin(), tabs.end(),
                       [](const Tab& t) { return t.kind == TabKind::Script && t.dirty; });
}

bool App::AutosaveDirtyTabs(bool force) {
    bool changed = false;
    const ULONGLONG now = GetTickCount64();
    for (Tab& t : tabs) {
        if (t.kind != TabKind::Script || !t.dirty)
            continue;
        if (t.path.empty()) {
            // No file yet: the workspace session (tabs.json) is the target.
            t.dirty = false;
            changed = true;
            continue;
        }
        if (!force && t.lastAutosaveTick != 0 && now - t.lastAutosaveTick < 3000)
            continue;
        const std::string text = Narrow(JoinLinesW(t.lines, L"\r\n"));
        if (text == t.autosaveSnapshot) {
            t.dirty = false;
            changed = true;
            continue;
        }
        // External-change guard: if the file changed on disk since our last
        // write, don't clobber it; leave dirty so the quit prompt protects it.
        WIN32_FILE_ATTRIBUTE_DATA attrs{};
        ULONGLONG diskSize = ~0ULL;
        ULONGLONG diskMtime = 0;
        bool exists = false;
        if (GetFileAttributesExW(t.path.c_str(), GetFileExInfoStandard, &attrs)) {
            exists = true;
            diskSize = (static_cast<ULONGLONG>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow;
            diskMtime = (static_cast<ULONGLONG>(attrs.ftLastWriteTime.dwHighDateTime) << 32) |
                        attrs.ftLastWriteTime.dwLowDateTime;
        }
        if (exists && t.autosaveMtime != 0 && (diskMtime != t.autosaveMtime || diskSize != t.autosaveSize))
            continue;
        std::string error;
        if (WriteTextFileUtf8(t.path, text, error)) {
            t.dirty = false;
            t.autosaveSnapshot = text;
            t.lastAutosaveTick = now;
            WIN32_FILE_ATTRIBUTE_DATA after{};
            if (GetFileAttributesExW(t.path.c_str(), GetFileExInfoStandard, &after)) {
                t.autosaveMtime = (static_cast<ULONGLONG>(after.ftLastWriteTime.dwHighDateTime) << 32) |
                                  after.ftLastWriteTime.dwLowDateTime;
                t.autosaveSize = (static_cast<ULONGLONG>(after.nFileSizeHigh) << 32) | after.nFileSizeLow;
            }
            changed = true;
        }
    }
    if (changed)
        SaveTabSession();
    return changed;
}

bool App::SaveAllDirty() {
    for (size_t i = 0; i < tabs.size(); ++i) {
        if (tabs[i].kind != TabKind::Script || !tabs[i].dirty) continue;
        if (!SaveTab(i, false)) return false;
    }
    return true;
}

void App::ClearActiveScript() {
    if (!ActiveIsScript() || !shared) return;
    Tab& t = ActiveTab();
    PushUndo(t);
    t.lines.assign(1, L"");
    t.caretLine = 0;
    t.caretCol = 0;
    t.scrollLine = 0;
    t.hasSel = false;
    t.anchorLine = 0;
    t.anchorCol = 0;
    t.dirty = false;
    t.path.clear();
    t.title = L"untitled.lua";
    shared->log.add(LogLevel::Info, "Editor cleared.");
    Toast(L"Editor cleared.");
    Invalidate();
}

// ===========================================================================
// Confirm modal plumbing
// ===========================================================================

void App::PromptConfirm(ConfirmKind kind, int arg) {
    confirmKind = kind;
    confirmArg = arg;
    ClosePopups();
    focus = Focus::None;
    Invalidate();
}

void App::ResolveConfirm(int choice) {
    const ConfirmKind kind = confirmKind;
    const int arg = confirmArg;
    confirmKind = ConfirmKind::None;
    confirmArg = -1;
    Invalidate();
    if (kind == ConfirmKind::None) return;
    if (choice == 0) return; // cancel
    if (choice == 2) {       // save first
        if (kind == ConfirmKind::CloseTab) {
            if (arg >= 0 && arg < static_cast<int>(tabs.size()) && tabs[static_cast<size_t>(arg)].kind == TabKind::Script &&
                tabs[static_cast<size_t>(arg)].dirty) {
                if (!SaveTab(static_cast<size_t>(arg), false)) return;
            }
        } else if (kind == ConfirmKind::CloseAll || kind == ConfirmKind::CloseApp) {
            if (!SaveAllDirty()) return;
        } else if (ActiveIsScript() && ActiveTab().dirty) {
            if (!SaveTab(static_cast<size_t>(activeTab), false)) return;
        }
    }
    switch (kind) {
    case ConfirmKind::OpenFile: OpenScriptFromDialog(); break;
    case ConfirmKind::ClearScript: ClearActiveScript(); break;
    case ConfirmKind::CloseTab: CloseTabNow(arg); break;
    case ConfirmKind::CloseAll: CloseAllNow(); break;
    case ConfirmKind::CloseApp:
        if (hwnd) DestroyWindow(hwnd);
        break;
    default: break;
    }
}

void App::CloseTabNow(int index) {
    if (index < 0 || index >= static_cast<int>(tabs.size())) return;
    if (tabs.size() <= 1) return;
    tabs.erase(tabs.begin() + index);
    if (tabs.empty()) {
        NewScript();
        return;
    } else if (activeTab >= static_cast<int>(tabs.size())) {
        activeTab = static_cast<int>(tabs.size()) - 1;
    } else if (index < activeTab) {
        --activeTab;
    } else if (index == activeTab) {
        activeTab = std::min(activeTab, static_cast<int>(tabs.size()) - 1);
    }
    page = Page::Editor;
    focus = ActiveIsScript() ? Focus::Editor : Focus::None;
    ClosePopups();
    SaveTabSession();
    Invalidate();
}

void App::CloseAllNow() {
    tabs.erase(std::remove_if(tabs.begin() + (tabs.empty() ? 0 : 1), tabs.end(),
                              [](const Tab& t) { return t.kind == TabKind::Script; }),
               tabs.end());
    if (tabs.empty()) {
        NewScript();
        return;
    }
    activeTab = 0;
    page = Page::Editor;
    focus = Focus::None;
    ClosePopups();
    SaveTabSession();
    Invalidate();
}

void App::ToggleConsole() {
    showConsole = !showConsole;
    ClosePopups();
    Invalidate();
}

void App::ClearOutput() {
    if (!shared) return;
    shared->log.clear();
    logView.reset();
    logRevision = shared->log.revision();
    consoleScroll = 0.0f;
    Invalidate();
}

void App::AddRecentForPath(const std::wstring& title, const std::wstring& path) {
    AddRecent(title, path);
}
