#include "payload.hpp"

#include "text_util.hpp"

#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace AurionPayload
{
namespace
{
// Pinned defaults: Aurion GitHub release v1.1.2 assets (Module.dll and
// decompiler.exe). Size + SHA-256 pins match SHA256SUMS.txt on that
// release; re-upload the archive and update these pins when the build
// changes. Runtime overrides AURION_PAYLOAD_CDN (https base) and
// AURION_RELEASE_REPO (owner/repo, resolved as
// .../releases/latest/download/<file>) are tried before these defaults;
// every candidate still has to match the size + SHA-256 pin.
constexpr wchar_t kModuleUrl[] =
    L"https://github.com/Aurion123456/Aurion/releases/download/v1.1.2/Module.dll";
constexpr uint64_t kModuleSize = 25534976;
constexpr char kModuleSha256[] = "55bd35ff3b70e6010a7e6a642e0e68e134c4ddb058dbf2268ca3de83149d321c";

constexpr wchar_t kDecompilerUrl[] =
    L"https://github.com/Aurion123456/Aurion/releases/download/v1.1.2/decompiler.exe";
constexpr uint64_t kDecompilerSize = 16327168;
constexpr char kDecompilerSha256[] = "3e425cde8709db1e28fdf7964e4fd8294e4002115f081384d4434e5363533e2a";

// Microsoft Visual C++ Redistributable 2015-2022 (x64): official installer
// from aka.ms, SHA-256 pinned and Authenticode-verified (Microsoft Corp)
// at pin time. Auto-installed at startup when missing (clean Windows
// installs lack VCRUNTIME140_1.dll, which breaks LoadLibrary for
// dynamically-linked payloads/decompiler builds).
constexpr wchar_t kVcRedistUrl[] = L"https://aka.ms/vs/17/release/vc_redist.x64.exe";
constexpr uint64_t kVcRedistSize = 25635768;
constexpr char kVcRedistSha256[] = "cc0ff0eb1dc3f5188ae6300faef32bf5beeba4bdd6e8e445a9184072096b713b";

// Hard ceiling before allocation; both pinned artifacts are far below this.
constexpr size_t kMaxPayloadBytes = 64u * 1024u * 1024u;
constexpr DWORD kResolveTimeoutMs = 15000;
constexpr DWORD kConnectTimeoutMs = 15000;
constexpr DWORD kSendTimeoutMs = 15000;
constexpr DWORD kReceiveTimeoutMs = 30000;

struct UrlParts
{
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
};

struct InternetHandle
{
    HINTERNET handle = nullptr;

    InternetHandle() = default;
    explicit InternetHandle(HINTERNET h) : handle(h) {}
    ~InternetHandle()
    {
        if (handle)
            WinHttpCloseHandle(handle);
    }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;

    explicit operator bool() const { return handle != nullptr; }
};

std::string WinHttpFailure(const char* step)
{
    return std::string(step) + " failed: " + Win32ErrorText(GetLastError());
}

std::wstring WindowsDirectory()
{
    wchar_t buffer[MAX_PATH]{};
    const UINT length = GetWindowsDirectoryW(buffer, static_cast<UINT>(std::size(buffer)));
    if (length > 0 && length < std::size(buffer))
        return std::wstring(buffer, length);

    wchar_t fallback[MAX_PATH]{};
    const DWORD fallbackLength =
        GetEnvironmentVariableW(L"SystemRoot", fallback, static_cast<DWORD>(std::size(fallback)));
    if (fallbackLength > 0 && fallbackLength < std::size(fallback))
        return std::wstring(fallback, fallbackLength);
    return L"C:\\Windows";
}

std::wstring JoinPath(const std::wstring& base, const std::wstring& leaf)
{
    std::wstring path = base;
    if (!path.empty() && path.back() != L'\\')
        path += L'\\';
    path += leaf;
    return path;
}

// Per-user temp (%TEMP%): %WINDIR%\Temp requires elevation, which made
// staging fail outright for standard-user loaders (inject never reached,
// no instance ever registered).
std::wstring SystemTempDirectory()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD len = GetTempPathW(static_cast<DWORD>(std::size(buffer)), buffer);
    if (len > 0 && len < std::size(buffer))
        return std::wstring(buffer, len);
    return JoinPath(WindowsDirectory(), L"Temp");
}

// Verified payload cache: auto-downloaded at loader startup, consumed at
// inject time only when size + SHA-256 match the pins exactly.
std::wstring LocalAppDataAurionDirectory()
{
    wchar_t localAppData[MAX_PATH]{};
    const DWORD len =
        GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, static_cast<DWORD>(std::size(localAppData)));
    const std::wstring base =
        (len > 0 && len < std::size(localAppData)) ? std::wstring(localAppData, len) : std::wstring(L".");
    return JoinPath(base, L"Aurion");
}

std::wstring CacheDirectory() { return JoinPath(LocalAppDataAurionDirectory(), L"payloads"); }

std::wstring CachePathFor(const wchar_t* fileName) { return JoinPath(CacheDirectory(), fileName); }

void EnsureCacheDirectory()
{
    std::error_code ec;
    std::filesystem::create_directories(CacheDirectory(), ec);
}

// Set once the payload cache is purged after a successful injection. The
// background prefetch thread checks it before every download/write so it
// cannot recreate %LOCALAPPDATA%\Aurion\payloads after cleanup removed it.
// g_cacheWriteMutex closes the check-then-write window against that purge.
std::atomic<bool> g_prefetchCancelled{false};
std::mutex g_cacheWriteMutex;

bool PrefetchCancelled() { return g_prefetchCancelled.load(std::memory_order_acquire); }

void Report(const ProgressFn& progress, const std::string& line)
{
    if (progress)
        progress(line);
}

bool RandomHex(size_t byteCount, std::wstring& out)
{
    out.clear();
    std::vector<UCHAR> buffer(byteCount);
    const NTSTATUS status = BCryptGenRandom(nullptr, buffer.data(), static_cast<ULONG>(buffer.size()),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (!BCRYPT_SUCCESS(status))
        return false;
    static constexpr wchar_t kDigits[] = L"0123456789abcdef";
    out.reserve(byteCount * 2);
    for (UCHAR value : buffer)
    {
        out.push_back(kDigits[value >> 4]);
        out.push_back(kDigits[value & 0x0F]);
    }
    return true;
}

bool EnsureDirectory(const std::wstring& directory, bool rejectReparsePoint, std::string& error)
{
    if (!CreateDirectoryW(directory.c_str(), nullptr))
    {
        const DWORD createError = GetLastError();
        if (createError != ERROR_ALREADY_EXISTS)
        {
            error = "CreateDirectoryW(" + Utf8FromWide(directory) + ") failed: " + Win32ErrorText(createError);
            return false;
        }
    }
    const DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
    {
        error = "staging path is not a directory: " + Utf8FromWide(directory);
        return false;
    }
    if (rejectReparsePoint && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        error = "staging directory is a reparse point: " + Utf8FromWide(directory);
        return false;
    }
    return true;
}

bool ParseHttpsUrl(const wchar_t* url, UrlParts& parts, std::string& error)
{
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

    if (!WinHttpCrackUrl(url, 0, 0, &components))
    {
        error = WinHttpFailure("WinHttpCrackUrl");
        return false;
    }
    if (components.nScheme != INTERNET_SCHEME_HTTPS)
    {
        error = "refusing a non-HTTPS payload URL";
        return false;
    }
    parts.host.assign(host, components.dwHostNameLength);
    parts.path.assign(path, components.dwUrlPathLength);
    if (components.dwExtraInfoLength != 0)
        parts.path.append(extra, components.dwExtraInfoLength);
    parts.port = components.nPort;
    if (parts.host.empty() || parts.path.empty())
    {
        error = "payload URL has no host or path";
        return false;
    }
    return true;
}

bool HttpGetBytes(const wchar_t* url, std::vector<uint8_t>& bytes, std::string& error)
{
    bytes.clear();

    UrlParts parts;
    if (!ParseHttpsUrl(url, parts, error))
        return false;

    InternetHandle session(
        WinHttpOpen(L"AurionV1Loader/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                    WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session)
    {
        error = WinHttpFailure("WinHttpOpen");
        return false;
    }
    WinHttpSetTimeouts(session.handle, kResolveTimeoutMs, kConnectTimeoutMs, kSendTimeoutMs, kReceiveTimeoutMs);

    InternetHandle connection(WinHttpConnect(session.handle, parts.host.c_str(), parts.port, 0));
    if (!connection)
    {
        error = WinHttpFailure("WinHttpConnect");
        return false;
    }

    InternetHandle request(WinHttpOpenRequest(connection.handle, L"GET", parts.path.c_str(), nullptr,
                                              WINHTTP_NO_REFERER, nullptr, WINHTTP_FLAG_SECURE));
    if (!request)
    {
        error = WinHttpFailure("WinHttpOpenRequest");
        return false;
    }

    // Follow same-scheme redirects only (Discord CDN can hand off to a media edge),
    // and never downgrade HTTPS to plain HTTP.
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    constexpr wchar_t kHeaders[] = L"User-Agent: AurionV1Loader/1.0\r\nAccept: */*\r\n";
    if (!WinHttpAddRequestHeaders(request.handle, kHeaders, static_cast<DWORD>(-1),
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE))
    {
        error = WinHttpFailure("WinHttpAddRequestHeaders");
        return false;
    }
    if (!WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
    {
        error = WinHttpFailure("WinHttpSendRequest");
        return false;
    }
    if (!WinHttpReceiveResponse(request.handle, nullptr))
    {
        error = WinHttpFailure("WinHttpReceiveResponse");
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX))
    {
        error = WinHttpFailure("WinHttpQueryHeaders(status)");
        return false;
    }
    if (status != HTTP_STATUS_OK)
    {
        error = "CDN returned HTTP " + std::to_string(status);
        return false;
    }

    DWORD contentLength = 0;
    DWORD contentLengthSize = sizeof(contentLength);
    if (WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &contentLength, &contentLengthSize, WINHTTP_NO_HEADER_INDEX))
    {
        if (contentLength > kMaxPayloadBytes)
        {
            error = "CDN Content-Length exceeds the payload ceiling";
            return false;
        }
        bytes.reserve(contentLength);
    }

    for (;;)
    {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.handle, &available))
        {
            error = WinHttpFailure("WinHttpQueryDataAvailable");
            return false;
        }
        if (available == 0)
            break;
        if (available > kMaxPayloadBytes - bytes.size())
        {
            error = "payload exceeded the 64 MB ceiling";
            return false;
        }

        const size_t oldSize = bytes.size();
        bytes.resize(oldSize + available);
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, bytes.data() + oldSize, available, &read))
        {
            error = WinHttpFailure("WinHttpReadData");
            bytes.clear();
            return false;
        }
        bytes.resize(oldSize + read);
        if (read == 0)
            break;
    }
    return true;
}

bool Sha256Hex(const std::vector<uint8_t>& bytes, std::string& hex, std::string& error)
{
    hex.clear();
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (!BCRYPT_SUCCESS(status))
    {
        error = "BCryptOpenAlgorithmProvider failed (" + std::to_string(status) + ")";
        return false;
    }

    DWORD objectLength = 0;
    DWORD resultLength = 0;
    status = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectLength),
                               sizeof(objectLength), &resultLength, 0);
    if (!BCRYPT_SUCCESS(status))
    {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        error = "BCryptGetProperty failed (" + std::to_string(status) + ")";
        return false;
    }

    std::vector<uint8_t> hashObject(objectLength);
    BCRYPT_HASH_HANDLE hash = nullptr;
    status = BCryptCreateHash(algorithm, &hash, hashObject.data(), objectLength, nullptr, 0, 0);
    if (!BCRYPT_SUCCESS(status))
    {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        error = "BCryptCreateHash failed (" + std::to_string(status) + ")";
        return false;
    }

    std::array<uint8_t, 32> digest{};
    const ULONG inputBytes = static_cast<ULONG>(bytes.size());
    status = BCryptHashData(hash, const_cast<PUCHAR>(bytes.data()), inputBytes, 0);
    if (BCRYPT_SUCCESS(status))
        status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!BCRYPT_SUCCESS(status))
    {
        error = "BCrypt hashing failed (" + std::to_string(status) + ")";
        return false;
    }

    char buffer[3]{};
    for (uint8_t value : digest)
    {
        std::snprintf(buffer, sizeof(buffer), "%02x", static_cast<unsigned>(value));
        hex += buffer;
    }
    return true;
}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& bytes, std::string& error)
{
    bytes.clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        error = "CreateFileW(" + Utf8FromWide(path) + ") failed: " + Win32ErrorText(GetLastError());
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0)
    {
        const std::string message = "GetFileSizeEx(" + Utf8FromWide(path) + ") failed: " + Win32ErrorText(GetLastError());
        CloseHandle(file);
        error = message;
        return false;
    }
    if (static_cast<uint64_t>(size.QuadPart) > kMaxPayloadBytes)
    {
        CloseHandle(file);
        error = "local file exceeds the 64 MB ceiling: " + Utf8FromWide(path);
        return false;
    }
    bytes.resize(static_cast<size_t>(size.QuadPart));
    size_t offset = 0;
    while (offset < bytes.size())
    {
        DWORD read = 0;
        if (!ReadFile(file, bytes.data() + offset, static_cast<DWORD>(bytes.size() - offset), &read, nullptr) ||
            read == 0)
        {
            const std::string message = "ReadFile(" + Utf8FromWide(path) + ") failed: " + Win32ErrorText(GetLastError());
            CloseHandle(file);
            error = message;
            return false;
        }
        offset += read;
    }
    CloseHandle(file);
    return true;
}

// True when the buffer is a complete PE32+ (x64) image whose header says DLL
// or EXE as requested. Used only for local-build overrides; anything fetched
// from cache or CDN is still checked against the size + SHA-256 pin.
bool LooksLikePe64(const std::vector<uint8_t>& bytes, bool wantDll)
{
    if (bytes.size() < sizeof(IMAGE_DOS_HEADER))
        return false;
    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, bytes.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0)
        return false;
    const std::size_t ntOffset = static_cast<std::size_t>(dos.e_lfanew);
    if (ntOffset > bytes.size() || bytes.size() - ntOffset < sizeof(IMAGE_NT_HEADERS64))
        return false;
    IMAGE_NT_HEADERS64 nt{};
    std::memcpy(&nt, bytes.data() + ntOffset, sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE)
        return false;
    if (nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        return false;
    if (nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return false;
    if (nt.OptionalHeader.SizeOfImage == 0)
        return false;
    const bool isDll = (nt.FileHeader.Characteristics & IMAGE_FILE_DLL) != 0;
    return isDll == wantDll;
}

// Bounds-checked export-name lookup over the local buffer. Only the local
// override path needs it: a stale Module.dll beside the loader (for example an
// older build exporting another attach symbol) must be rejected before staging so
// the loader falls back to the cached or CDN build that matches the pin.
bool PeHasExport(const std::vector<uint8_t>& bytes, const char* exportName)
{
    auto inBounds = [&](size_t offset, size_t size) {
        return offset <= bytes.size() && size <= bytes.size() - offset;
    };
    auto readU16 = [&](size_t offset) -> uint16_t {
        uint16_t value = 0;
        if (inBounds(offset, sizeof(value)))
            std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    };
    auto readU32 = [&](size_t offset) -> uint32_t {
        uint32_t value = 0;
        if (inBounds(offset, sizeof(value)))
            std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    };
    if (bytes.size() < 0x40 || bytes[0] != 'M' || bytes[1] != 'Z')
        return false;
    const size_t peOffset = readU32(0x3C);
    if (peOffset > bytes.size() || bytes.size() - peOffset < 24 || readU32(peOffset) != 0x00004550u)
        return false;
    const uint16_t sectionCount = readU16(peOffset + 6);
    const uint16_t optionalSize = readU16(peOffset + 20);
    const size_t optional = peOffset + 24;
    if (sectionCount == 0 || sectionCount > 96 || optionalSize < 120 || !inBounds(optional, optionalSize))
        return false;
    if (readU16(optional) != 0x20Bu)
        return false;
    const uint32_t exportRva = readU32(optional + 112);
    const uint32_t exportSize = readU32(optional + 116);
    if (exportRva == 0 || exportSize == 0)
        return false;
    const size_t sectionTable = optional + optionalSize;
    if (!inBounds(sectionTable, static_cast<size_t>(sectionCount) * 40))
        return false;

    struct Section
    {
        uint32_t virtualSize;
        uint32_t virtualAddress;
        uint32_t rawSize;
        uint32_t rawPointer;
    };
    std::vector<Section> sections;
    sections.reserve(sectionCount);
    for (uint16_t i = 0; i < sectionCount; ++i)
    {
        const size_t entry = sectionTable + static_cast<size_t>(i) * 40;
        sections.push_back(Section{readU32(entry + 8), readU32(entry + 12), readU32(entry + 16),
                                   readU32(entry + 20)});
    }
    auto rvaToOffset = [&](uint32_t rva, size_t size, size_t& out) {
        for (const Section& section : sections)
        {
            const uint64_t span = std::max(section.virtualSize, section.rawSize);
            const uint64_t start = section.virtualAddress;
            if (rva < start || static_cast<uint64_t>(rva) >= start + span)
                continue;
            const uint64_t delta = static_cast<uint64_t>(rva) - start;
            if (delta + size > section.rawSize)
                return false;
            const uint64_t fileOffset = static_cast<uint64_t>(section.rawPointer) + delta;
            if (fileOffset + size > bytes.size())
                return false;
            out = static_cast<size_t>(fileOffset);
            return true;
        }
        return false;
    };

    size_t exportOffset = 0;
    if (!rvaToOffset(exportRva, 40, exportOffset))
        return false;
    const uint32_t nameCount = readU32(exportOffset + 24);
    const uint32_t namesRva = readU32(exportOffset + 32);
    if (nameCount == 0 || nameCount > 65536)
        return false;
    size_t namesOffset = 0;
    if (!rvaToOffset(namesRva, static_cast<size_t>(nameCount) * 4, namesOffset))
        return false;
    const size_t wantedLength = std::strlen(exportName);
    for (uint32_t i = 0; i < nameCount; ++i)
    {
        const uint32_t nameRva = readU32(namesOffset + static_cast<size_t>(i) * 4);
        size_t nameOffset = 0;
        if (!rvaToOffset(nameRva, 1, nameOffset))
            continue;
        const size_t available = bytes.size() - nameOffset;
        if (available <= wantedLength || bytes[nameOffset + wantedLength] != 0)
            continue;
        if (std::memcmp(bytes.data() + nameOffset, exportName, wantedLength) == 0)
            return true;
    }
    return false;
}

struct LocalPayloadCacheEntry
{
    uint64_t writeTime = 0;
    uint64_t size = 0;
    std::vector<uint8_t> bytes;
    std::string detail;
};

// Successful local-payload reads keyed by full path, validated against the
// file's (write-time, size) stamp. Prefetch (startup) and StageAll (inject)
// both call TryReadLocalPayload, so without this the loader re-read and
// re-hashed the whole Module.dll on every inject.
std::mutex g_localPayloadCacheMutex;
std::unordered_map<std::wstring, LocalPayloadCacheEntry> g_localPayloadCache;

bool LocalPayloadStamp(const std::wstring& path, uint64_t& writeTime, uint64_t& size)
{
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        return false;
    ULARGE_INTEGER stamp{};
    stamp.LowPart = data.ftLastWriteTime.dwLowDateTime;
    stamp.HighPart = data.ftLastWriteTime.dwHighDateTime;
    writeTime = stamp.QuadPart;
    size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    return true;
}

// Local-mode override: a Module.dll / decompiler.exe dropped next to the
// loader executable wins over cache and CDN so a freshly rebuilt DLL can be
// tested without touching the CDN pins. Local files are NOT hash-pinned (their
// hash cannot match a pin for a new build); they are only accepted when they
// parse as the right kind of PE32+ x64 image, and the SHA-256 is reported so
// the log shows exactly which local build was staged. `present` is set when a
// file exists at the path even if it was rejected, so the caller can explain
// why it fell through to the cache/CDN.
bool TryReadLocalPayload(const wchar_t* fileName, bool wantDll, const char* requiredExport,
                         std::vector<uint8_t>& bytes, bool& present, std::string& detail)
{
    present = false;
    detail.clear();
    const std::wstring directory = ExeDirectory();
    if (directory.empty())
        return false;
    const std::wstring path = JoinPath(directory, fileName);
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        const DWORD lookup = GetLastError();
        // Not having a local file is the normal case; only report real lookup
        // errors such as access denied.
        if (lookup != ERROR_FILE_NOT_FOUND && lookup != ERROR_PATH_NOT_FOUND)
            detail = Utf8FromWide(path) + ": " + Win32ErrorText(lookup);
        return false;
    }
    present = true;
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        detail = Utf8FromWide(path) + " is a directory, not a payload file";
        return false;
    }
    uint64_t stampTime = 0;
    uint64_t stampSize = 0;
    const bool stamped = LocalPayloadStamp(path, stampTime, stampSize);
    if (stamped)
    {
        std::lock_guard<std::mutex> lock(g_localPayloadCacheMutex);
        const auto cached = g_localPayloadCache.find(path);
        if (cached != g_localPayloadCache.end() && cached->second.writeTime == stampTime &&
            cached->second.size == stampSize)
        {
            bytes = cached->second.bytes;
            detail = cached->second.detail;
            return true;
        }
    }
    std::string readError;
    if (!ReadFileBytes(path, bytes, readError))
    {
        detail = readError;
        bytes.clear();
        return false;
    }
    if (!LooksLikePe64(bytes, wantDll))
    {
        detail = Utf8FromWide(path) + " is not an x64 " + (wantDll ? "DLL" : "EXE") + " image";
        bytes.clear();
        return false;
    }
    if (requiredExport && !PeHasExport(bytes, requiredExport) &&
        !(std::strcmp(requiredExport, "Aurion_emu_attach") == 0 && PeHasExport(bytes, "orion_emu_attach")))
    {
        detail = Utf8FromWide(path) + " is missing the " + requiredExport + " export (stale local build)";
        bytes.clear();
        return false;
    }
    std::string sha256;
    std::string hashError;
    if (!Sha256Hex(bytes, sha256, hashError))
    {
        detail = Utf8FromWide(path) + ": " + hashError;
        bytes.clear();
        return false;
    }
    std::string sizeText;
    FormatByteSize(bytes.size(), sizeText);
    detail = Utf8FromWide(path) + " (" + sizeText + ", SHA-256 " + sha256 + ", not pin-checked)";
    if (stamped)
    {
        std::lock_guard<std::mutex> lock(g_localPayloadCacheMutex);
        g_localPayloadCache[path] = LocalPayloadCacheEntry{stampTime, stampSize, bytes, detail};
    }
    return true;
}

// True only when the cached file exists AND matches the pin exactly
// (size + SHA-256); anything else is treated as a cache miss.
bool TryReadCachedVerified(const std::wstring& path, uint64_t expectedSize, const char* expectedSha256,
                           std::vector<uint8_t>& bytes)
{
    std::string error;
    if (!ReadFileBytes(path, bytes, error))
        return false;
    if (bytes.size() != expectedSize)
    {
        bytes.clear();
        return false;
    }
    std::string actualSha256;
    if (!Sha256Hex(bytes, actualSha256, error) ||
        !EqualsIgnoreCase(WideFromUtf8(actualSha256), WideFromUtf8(expectedSha256)))
    {
        bytes.clear();
        return false;
    }
    return true;
}

bool DownloadVerified(const wchar_t* url, const char* label, uint64_t expectedSize, const char* expectedSha256,
                      const ProgressFn& progress, std::vector<uint8_t>& bytes, std::string& error)
{
    Report(progress, "Downloading " + std::string(label) + " from the CDN...");
    if (!HttpGetBytes(url, bytes, error))
    {
        error = std::string(label) + ": " + error;
        return false;
    }
    if (bytes.size() != expectedSize)
    {
        error = std::string(label) + ": unexpected size " + std::to_string(bytes.size()) + " (expected " +
                std::to_string(expectedSize) + ")";
        return false;
    }
    std::string actualSha256;
    if (!Sha256Hex(bytes, actualSha256, error))
    {
        error = std::string(label) + ": " + error;
        return false;
    }
    if (!EqualsIgnoreCase(WideFromUtf8(actualSha256), WideFromUtf8(expectedSha256)))
    {
        error = std::string(label) + ": SHA-256 mismatch (got " + actualSha256 + ")";
        return false;
    }
    std::string sizeText;
    FormatByteSize(bytes.size(), sizeText);
    Report(progress, std::string(label) + " verified (" + sizeText + ", SHA-256 matched).");
    return true;
}

std::wstring ReadEnvWide(const wchar_t* name)
{
    wchar_t buffer[2048]{};
    const DWORD len = GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer)));
    if (len == 0 || len >= std::size(buffer))
        return {};
    return std::wstring(buffer, len);
}

std::wstring WithoutTrailingSlash(std::wstring value)
{
    while (!value.empty() && value.back() == L'/')
        value.pop_back();
    return value;
}

// Ordered download sources for one payload:
//   1. AURION_PAYLOAD_CDN=<https base>  -> <base>/<file>          (stable host)
//   2. AURION_RELEASE_REPO=<owner/repo> -> github.com/<repo>/releases/latest/download/<file>
//   3. the pinned GitHub release v1.1.2 URL (kModuleUrl / kDecompilerUrl)
// Every source goes through DownloadVerified, so whichever answers must still
// match the size + SHA-256 pin. Duplicates are collapsed.
std::vector<std::wstring> PayloadCandidates(const wchar_t* fileName, const wchar_t* pinnedDefaultUrl)
{
    std::vector<std::wstring> urls;
    auto add = [&urls](std::wstring url) {
        if (url.empty())
            return;
        if (std::find(urls.begin(), urls.end(), url) == urls.end())
            urls.push_back(std::move(url));
    };

    const std::wstring base = WithoutTrailingSlash(ReadEnvWide(L"AURION_PAYLOAD_CDN"));
    if (!base.empty())
        add(base + L"/" + fileName);

    const std::wstring repo = WithoutTrailingSlash(ReadEnvWide(L"AURION_RELEASE_REPO"));
    if (!repo.empty())
        add(L"https://github.com/" + repo + L"/releases/latest/download/" + fileName);

    if (pinnedDefaultUrl && *pinnedDefaultUrl)
        add(pinnedDefaultUrl);
    return urls;
}

// Tries each candidate in order; only a candidate that downloads and passes
// the size + SHA-256 check wins. On total failure the last per-source error
// is returned so the log names what actually went wrong.
bool DownloadVerifiedAny(const wchar_t* fileName, const wchar_t* pinnedDefaultUrl, const char* label,
                         uint64_t expectedSize, const char* expectedSha256, const ProgressFn& progress,
                         std::vector<uint8_t>& bytes, std::string& error)
{
    const std::vector<std::wstring> candidates = PayloadCandidates(fileName, pinnedDefaultUrl);
    std::string lastError;
    for (const std::wstring& url : candidates)
    {
        if (DownloadVerified(url.c_str(), label, expectedSize, expectedSha256, progress, bytes, error))
            return true;
        lastError = error;
        bytes.clear();
    }
    error = lastError.empty() ? std::string(label) + ": no download source configured" : lastError;
    return false;
}

bool WriteAtomic(const std::wstring& finalPath, const std::vector<uint8_t>& bytes, std::string& error)
{
    const std::wstring tempPath =
        finalPath + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) +
        L".tmp";

    HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        error = "CreateFileW(" + Utf8FromWide(tempPath) + ") failed: " + Win32ErrorText(GetLastError());
        return false;
    }

    bool ok = true;
    size_t offset = 0;
    while (offset < bytes.size())
    {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 1024u * 1024u));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + offset, chunk, &written, nullptr) || written == 0)
        {
            error = "WriteFile(" + Utf8FromWide(finalPath) + ") failed: " + Win32ErrorText(GetLastError());
            ok = false;
            break;
        }
        offset += written;
    }
    if (ok && !FlushFileBuffers(file))
    {
        error = "FlushFileBuffers(" + Utf8FromWide(finalPath) + ") failed: " + Win32ErrorText(GetLastError());
        ok = false;
    }
    CloseHandle(file);
    if (!ok)
    {
        DeleteFileW(tempPath.c_str());
        return false;
    }

    if (!MoveFileExW(tempPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        error = "MoveFileExW(" + Utf8FromWide(finalPath) + ") failed: " + Win32ErrorText(GetLastError());
        DeleteFileW(tempPath.c_str());
        return false;
    }
    return true;
}

bool VcRedistInstalled()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\VisualStudio\\14.0\\VC\\Redistributables\\x64", 0,
                      KEY_QUERY_VALUE, &key) == ERROR_SUCCESS)
    {
        DWORD installed = 0;
        DWORD type = 0;
        DWORD bytes = sizeof(installed);
        const LSTATUS status =
            RegQueryValueExW(key, L"Installed", nullptr, &type, reinterpret_cast<LPBYTE>(&installed), &bytes);
        RegCloseKey(key);
        if (status == ERROR_SUCCESS && type == REG_DWORD && installed != 0)
            return true;
    }
    wchar_t systemDir[MAX_PATH]{};
    if (GetSystemDirectoryW(systemDir, static_cast<UINT>(std::size(systemDir))))
    {
        const std::wstring marker = std::wstring(systemDir) + L"\\VCRUNTIME140_1.dll";
        if (GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES)
            return true;
    }
    return false;
}

// Downloads (SHA-pinned) and silently installs the VC++ Redistributable
// when missing. Runs on the prefetch thread; elevation goes through the
// standard UAC prompt (ShellExecuteEx "runas") when not already elevated.
void EnsureVcRedistributable(const ProgressFn& progress)
{
    if (VcRedistInstalled())
    {
        return;
    }

    Report(progress, "Microsoft Visual C++ Redistributable (x64) missing — downloading...");
    // Once the payload cache has been purged after an injection, stage the
    // installer under Windows\Temp instead so %LOCALAPPDATA%\Aurion\payloads
    // is never recreated behind the cleanup.
    std::wstring installerPath;
    std::wstring tempInstallerDirectory;
    auto useTempInstaller = [&]() {
        tempInstallerDirectory = JoinPath(SystemTempDirectory(), L"AurionV1Loader-vcredist");
        std::error_code ec;
        std::filesystem::create_directories(tempInstallerDirectory, ec);
        installerPath = JoinPath(tempInstallerDirectory, L"vc_redist.x64.exe");
    };
    {
        std::lock_guard<std::mutex> lock(g_cacheWriteMutex);
        if (PrefetchCancelled())
        {
            useTempInstaller();
        }
        else
        {
            EnsureCacheDirectory();
            installerPath = CachePathFor(L"vc_redist.x64.exe");
        }
    }

    std::vector<uint8_t> bytes;
    std::string error;
    if (!TryReadCachedVerified(installerPath, kVcRedistSize, kVcRedistSha256, bytes))
    {
        if (!DownloadVerified(kVcRedistUrl, "VC++ Redistributable", kVcRedistSize, kVcRedistSha256, progress, bytes,
                              error))
        {
            Report(progress, "VC++ Redistributable download failed (" + error +
                                 "); install it manually from https://aka.ms/vs/17/release/vc_redist.x64.exe");
            return;
        }
        std::string writeError;
        bool wrote = false;
        {
            std::lock_guard<std::mutex> lock(g_cacheWriteMutex);
            if (PrefetchCancelled() && tempInstallerDirectory.empty())
                useTempInstaller();
            wrote = WriteAtomic(installerPath, bytes, writeError);
        }
        if (!wrote)
        {
            Report(progress, "VC++ Redistributable: cannot write installer (" + writeError + ").");
            return;
        }
    }
    bytes.clear();

    Report(progress, "Installing Microsoft Visual C++ Redistributable (x64) — accept the UAC prompt if shown...");

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = 0x00000200; // SEE_MASK_NOINHERIT (macro not exposed in this include order)
    sei.lpVerb = L"runas";
    sei.lpFile = installerPath.c_str();
    sei.lpParameters = L"/install /passive /norestart";
    sei.nShow = SW_SHOW;
    if (!ShellExecuteExW(&sei))
    {
        Report(progress, "VC++ Redistributable install launch failed: " + Win32ErrorText(GetLastError()) +
                             " (UAC declined?). Install manually from https://aka.ms/vs/17/release/vc_redist.x64.exe");
        return;
    }
    if (sei.hProcess)
    {
        WaitForSingleObject(sei.hProcess, 5 * 60 * 1000);
        DWORD exitCode = 0;
        GetExitCodeProcess(sei.hProcess, &exitCode);
        CloseHandle(sei.hProcess);
        if (exitCode == ERROR_SUCCESS || exitCode == 3010)
            Report(progress, "Microsoft Visual C++ Redistributable installed.");
        else
            Report(progress, "VC++ Redistributable installer exited with code " + std::to_string(exitCode) + ".");
    }

    DeleteFileW(installerPath.c_str());
    if (!tempInstallerDirectory.empty())
        RemoveDirectoryW(tempInstallerDirectory.c_str());
    if (VcRedistInstalled())
        Report(progress, "VC++ Redistributable ready.");
    else
        Report(progress, "Warning: VC++ Redistributable still not detected after the install attempt.");
}

bool DeleteWithRetries(const std::wstring& path, DWORD& lastError)
{
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        if (DeleteFileW(path.c_str()))
        {
            lastError = ERROR_SUCCESS;
            return true;
        }
        lastError = GetLastError();
        if (lastError == ERROR_FILE_NOT_FOUND || lastError == ERROR_PATH_NOT_FOUND)
            return true;
        if (lastError != ERROR_SHARING_VIOLATION && lastError != ERROR_ACCESS_DENIED &&
            lastError != ERROR_LOCK_VIOLATION)
            return false;
        Sleep(50);
    }
    return false;
}

bool WriteRuntimeOwnerMarker(const std::wstring& directory, std::string& error);

bool CreateRuntimeDirectory(std::wstring& directory, std::string& error)
{
    directory.clear();
    const std::wstring temp = SystemTempDirectory();
    if (!EnsureDirectory(temp, true, error))
        return false;

    for (int attempt = 0; attempt < 5; ++attempt)
    {
        std::wstring token;
        if (!RandomHex(16, token))
        {
            error = "BCryptGenRandom failed while naming the runtime directory";
            return false;
        }
        const std::wstring candidate = JoinPath(temp, L"AurionV1Loader-" + token);
        if (CreateDirectoryW(candidate.c_str(), nullptr))
        {
            const DWORD attributes = GetFileAttributesW(candidate.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            {
                RemoveDirectoryW(candidate.c_str());
                error = "runtime directory is not a plain directory: " + Utf8FromWide(candidate);
                return false;
            }
            if (!WriteRuntimeOwnerMarker(candidate, error))
            {
                RemoveDirectoryW(candidate.c_str());
                return false;
            }
            directory = candidate;
            return true;
        }
        const DWORD createError = GetLastError();
        if (createError != ERROR_ALREADY_EXISTS)
        {
            error = "CreateDirectoryW(" + Utf8FromWide(candidate) + ") failed: " + Win32ErrorText(createError);
            return false;
        }
    }
    error = "could not allocate a unique runtime directory";
    return false;
}

constexpr wchar_t kRuntimeOwnerMarker[] = L".aurion-owner";
constexpr auto kUnmarkedRuntimeExpiry = std::chrono::hours(1);

std::wstring RuntimeOwnerMarkerPath(const std::wstring& directory)
{
    return JoinPath(directory, kRuntimeOwnerMarker);
}

uint64_t FileTimeToUint64(const FILETIME& time)
{
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return value.QuadPart;
}

bool CurrentProcessCreationTime(uint64_t& created)
{
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user))
        return false;
    created = FileTimeToUint64(creation);
    return true;
}

bool WriteRuntimeOwnerMarker(const std::wstring& directory, std::string& error)
{
    uint64_t created = 0;
    if (!CurrentProcessCreationTime(created))
    {
        error = "GetProcessTimes failed while claiming the runtime directory: " + Win32ErrorText(GetLastError());
        return false;
    }
    std::ostringstream text;
    text << "aurion-runtime-owner 1\n"
         << static_cast<unsigned long>(GetCurrentProcessId()) << "\n"
         << created << "\n";
    const std::string bytes = text.str();
    const std::wstring path = RuntimeOwnerMarkerPath(directory);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
    {
        error = "CreateFileW(" + Utf8FromWide(path) + ") failed: " + Win32ErrorText(GetLastError());
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != 0 &&
                    written == bytes.size();
    const DWORD writeError = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (!ok)
    {
        DeleteFileW(path.c_str());
        error = "WriteFile(" + Utf8FromWide(path) + ") failed: " + Win32ErrorText(writeError);
        return false;
    }
    return true;
}

bool ReadRuntimeOwnerMarker(const std::wstring& directory, uint32_t& pid, uint64_t& created)
{
    const std::wstring path = RuntimeOwnerMarkerPath(directory);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    char buffer[128]{};
    DWORD read = 0;
    const bool ok = ReadFile(file, buffer, static_cast<DWORD>(sizeof(buffer) - 1), &read, nullptr) != 0;
    CloseHandle(file);
    if (!ok || read == 0 || read >= sizeof(buffer))
        return false;
    buffer[read] = '\0';
    std::istringstream stream(buffer);
    std::string header;
    unsigned long long rawPid = 0;
    unsigned long long rawCreated = 0;
    if (!(stream >> header >> rawPid >> rawCreated) || header != "aurion-runtime-owner")
        return false;
    if (rawPid == 0 || rawPid > 0xFFFFFFFFull)
        return false;
    pid = static_cast<uint32_t>(rawPid);
    created = static_cast<uint64_t>(rawCreated);
    return true;
}

bool IsRuntimeOwnerLive(uint32_t pid, uint64_t created)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
    {
        // Access denied means the process exists but belongs to another user;
        // never delete a directory we cannot prove is orphaned.
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    DWORD exitCode = 0;
    const bool active = GetExitCodeProcess(process, &exitCode) != 0 && exitCode == STILL_ACTIVE;
    FILETIME creationTime{}, exitTime{}, kernelTime{}, userTime{};
    const bool haveTimes = GetProcessTimes(process, &creationTime, &exitTime, &kernelTime, &userTime) != 0;
    CloseHandle(process);
    if (!active)
        return false;
    if (haveTimes)
        return FileTimeToUint64(creationTime) == created; // PID reuse changes creation time
    return true;
}

bool RuntimeDirectoryExpired(const std::wstring& directory)
{
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(directory, ec);
    if (ec)
        return false;
    const auto age = std::filesystem::file_time_type::clock::now() - stamp;
    return age > kUnmarkedRuntimeExpiry;
}

// Best-effort sweep of runtime dirs left behind by earlier sessions (their
// sweeper threads die with the loader process, so orphaned AurionV1Loader-*
// folders under Temp otherwise accumulate forever). Each directory carries an
// owner marker written at creation with the loader PID + process creation time.
// Live owners are skipped (and vcredist scratch is never touched); only dead or
// expired unmarked directories are removed. Locked dirs fail removal and are
// retried on the next StageAll.
void SweepOrphanedRuntimeDirectories()
{
    std::error_code ec;
    const std::wstring temp = SystemTempDirectory();
    for (std::filesystem::directory_iterator it(temp, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::wstring name = it->path().filename().wstring();
        if (name.rfind(L"AurionV1Loader-", 0) != 0 || name == L"AurionV1Loader-vcredist")
            continue;
        std::error_code typeEc;
        if (!it->is_directory(typeEc) || typeEc)
            continue;
        const DWORD attributes = GetFileAttributesW(it->path().c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            continue;

        uint32_t ownerPid = 0;
        uint64_t ownerCreated = 0;
        if (ReadRuntimeOwnerMarker(it->path().wstring(), ownerPid, ownerCreated))
        {
            if (IsRuntimeOwnerLive(ownerPid, ownerCreated))
                continue;
        }
        else if (!RuntimeDirectoryExpired(it->path().wstring()))
        {
            // A fresh directory without a readable marker may be mid-creation
            // or have a transient sharing violation; leave it for next sweep.
            continue;
        }
        std::error_code removeEc;
        std::filesystem::remove_all(it->path(), removeEc);
    }
}

void RemoveRuntimeOwnerMarker(const std::wstring& directory)
{
    if (directory.empty())
        return;
    DeleteFileW(RuntimeOwnerMarkerPath(directory).c_str());
}
} // namespace

// Per-user staging next to the payload cache: %WINDIR%\System needs
// elevation, so standard-user loaders failed staging before any inject.
std::wstring StagingDirectory() { return JoinPath(LocalAppDataAurionDirectory(), L"staging"); }

std::wstring StagedPath(const wchar_t* fileName) { return JoinPath(StagingDirectory(), fileName); }

bool ClearSystemStaging(const ProgressFn& progress, std::string& error)
{
    error.clear();
    constexpr const wchar_t* kFiles[] = { L"Module.dll", L"decompiler.exe" };

    for (const wchar_t* fileName : kFiles)
    {
        const std::wstring path = StagedPath(fileName);
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD lookupError = GetLastError();
            if (lookupError == ERROR_FILE_NOT_FOUND || lookupError == ERROR_PATH_NOT_FOUND)
                continue;
            error = "GetFileAttributesW(" + Utf8FromWide(path) + ") failed: " + Win32ErrorText(lookupError);
            return false;
        }
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        {
            error = "staging path is a directory: " + Utf8FromWide(path);
            return false;
        }
        if ((attributes & FILE_ATTRIBUTE_READONLY) != 0)
            SetFileAttributesW(path.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY);

        DWORD deleteError = ERROR_SUCCESS;
        if (DeleteWithRetries(path, deleteError))
        {
            Report(progress, "Cleared stale payload: " + Utf8FromWide(path) + ".");
            continue;
        }

        // An older injected build may still have Module.dll mapped from this
        // directory. Windows permits renaming a mapped image even though it
        // refuses deletion; move it out so the system path is free at once.
        std::wstring token;
        if (!RandomHex(6, token))
        {
            error = "BCryptGenRandom failed while naming an orphan payload";
            return false;
        }
        const std::wstring orphan =
            JoinPath(SystemTempDirectory(), L"AurionV1Loader-stale-" + token + L"-" + fileName);
        if (!MoveFileExW(path.c_str(), orphan.c_str(), MOVEFILE_WRITE_THROUGH))
        {
            error = "locked stale payload " + Utf8FromWide(path) + " could not be moved: " +
                    Win32ErrorText(GetLastError());
            return false;
        }
        if (!MoveFileExW(orphan.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT))
        {
            error = "stale payload " + Utf8FromWide(orphan) + " could not be scheduled for deletion: " +
                    Win32ErrorText(GetLastError());
            return false;
        }
        Report(progress, "Relocated locked stale payload " + Utf8FromWide(path) +
                             " and scheduled its deletion on reboot.");
    }
    return true;
}

bool StageAll(const ProgressFn& progress, RuntimePayloads& out, std::string& error)
{
    out = {};
    error.clear();

    // Clear leftovers from earlier sessions first (locked ones from a
    // still-running session fail silently and are retried next time).
    SweepOrphanedRuntimeDirectories();

    std::vector<uint8_t> moduleBytes;
    std::vector<uint8_t> decompilerBytes;
    bool hasDecompiler = false;

    // Source order: a local file beside the loader wins (dev builds, not
    // pin-checked), then the SHA-verified startup cache, then a download
    // from the pinned release (the retry of the background prefetch).
    bool moduleReady = false;
    bool localModulePresent = false;
    std::string localModuleDetail;
    if (TryReadLocalPayload(L"Module.dll", true, "Aurion_emu_attach", moduleBytes, localModulePresent,
                               localModuleDetail))
    {
        moduleReady = true;
        Report(progress, "Using local Module.dll beside loader: " + localModuleDetail);
    }
    else
    {
        if (localModulePresent)
            Report(progress, "Ignoring local Module.dll beside loader: " + localModuleDetail);
        if (TryReadCachedVerified(CachePathFor(L"Module.dll"), kModuleSize, kModuleSha256, moduleBytes))
        {
            moduleReady = true;
            Report(progress, "Using cached Module.dll (SHA-256 pin matched).");
        }
        else if (DownloadVerifiedAny(L"Module.dll", kModuleUrl, "Module.dll", kModuleSize, kModuleSha256, progress,
                                      moduleBytes, error))
        {
            moduleReady = true;
            Report(progress, "Using downloaded Module.dll (SHA-256 pin matched).");
        }
        else
        {
            Report(progress, "No usable Module.dll: " + error);
            error = "Module.dll: no usable local file, cache miss and download failed (" + error + ")";
        }
    }
    if (!moduleReady)
        return false;

    bool localDecompilerPresent = false;
    std::string localDecompilerDetail;
    if (TryReadLocalPayload(L"decompiler.exe", false, nullptr, decompilerBytes, localDecompilerPresent,
                                localDecompilerDetail))
    {
        hasDecompiler = true;
        Report(progress, "Using local decompiler.exe beside loader: " + localDecompilerDetail);
    }
    else
    {
        // Optional payload, same fallback chain as Module.dll; a failure
        // is non-fatal (in-process decompile still works without it).
        if (localDecompilerPresent)
            Report(progress, "Ignoring local decompiler.exe beside loader: " + localDecompilerDetail);
        std::string downloadError;
        if (TryReadCachedVerified(CachePathFor(L"decompiler.exe"), kDecompilerSize, kDecompilerSha256,
                                   decompilerBytes))
        {
            hasDecompiler = true;
            Report(progress, "Using cached decompiler.exe (SHA-256 pin matched).");
        }
        else if (DownloadVerifiedAny(L"decompiler.exe", kDecompilerUrl, "decompiler.exe", kDecompilerSize,
                                      kDecompilerSha256, progress, decompilerBytes, downloadError))
        {
            hasDecompiler = true;
            Report(progress, "Using downloaded decompiler.exe (SHA-256 pin matched).");
        }
        else
        {
            Report(progress, "decompiler.exe unavailable (" + downloadError + "); continuing without it.");
        }
    }

    if (!ClearSystemStaging(progress, error))
        return false;
    if (!EnsureDirectory(StagingDirectory(), true, error))
        return false;

    const std::wstring systemModule = StagedPath(L"Module.dll");
    const std::wstring systemDecompiler = StagedPath(L"decompiler.exe");
    Report(progress, "Staging payloads in " + Utf8FromWide(StagingDirectory()) + "...");
    if (!WriteAtomic(systemModule, moduleBytes, error))
        return false;
    if (hasDecompiler && !WriteAtomic(systemDecompiler, decompilerBytes, error))
    {
        DeleteFileW(systemModule.c_str());
        return false;
    }

    // Move both verified files into a random per-run folder under Windows\Temp.
    // The system directory is left clean immediately, and Module.dll's
    // workspace/autoexec files never scatter into C:\Windows\System.
    std::wstring runtimeDirectory;
    if (!CreateRuntimeDirectory(runtimeDirectory, error))
    {
        DeleteFileW(systemModule.c_str());
        DeleteFileW(systemDecompiler.c_str());
        return false;
    }
    const std::wstring runtimeModule = JoinPath(runtimeDirectory, L"Module.dll");
    const std::wstring runtimeDecompiler = JoinPath(runtimeDirectory, L"decompiler.exe");
    bool movedModule = false;
    if (MoveFileExW(systemModule.c_str(), runtimeModule.c_str(), MOVEFILE_WRITE_THROUGH))
    {
        movedModule = true;
    }
    else
    {
        error = "MoveFileExW(" + Utf8FromWide(runtimeModule) + ") failed: " + Win32ErrorText(GetLastError());
    }
    if (movedModule && hasDecompiler)
    {
        if (!MoveFileExW(systemDecompiler.c_str(), runtimeDecompiler.c_str(), MOVEFILE_WRITE_THROUGH))
            error = "MoveFileExW(" + Utf8FromWide(runtimeDecompiler) + ") failed: " + Win32ErrorText(GetLastError());
    }
    if (!error.empty())
    {
        if (movedModule)
            DeleteFileW(runtimeModule.c_str());
        DeleteFileW(systemModule.c_str());
        DeleteFileW(systemDecompiler.c_str());
        RemoveDirectoryW(runtimeDirectory.c_str());
        return false;
    }

    out.runtimeDirectory = runtimeDirectory;
    out.modulePath = runtimeModule;
    out.decompilerPath = hasDecompiler ? runtimeDecompiler : std::wstring{};
    Report(progress, "Payloads staged in " + Utf8FromWide(StagingDirectory()) +
                         " and moved into a private runtime folder.");
    return true;
}

void PrefetchPayloads(const ProgressFn& progress)
{
    if (PrefetchCancelled())
        return;
    EnsureVcRedistributable(progress);
    if (PrefetchCancelled())
        return;

    std::vector<uint8_t> bytes;
    std::string error;

    // Writes a prefetched artifact into the cache unless a purge already ran;
    // g_cacheWriteMutex keeps the check and the write atomic against cleanup.
    auto writeCacheFile = [&progress](const std::wstring& path, const std::vector<uint8_t>& data) {
        std::lock_guard<std::mutex> lock(g_cacheWriteMutex);
        if (PrefetchCancelled())
            return;
        EnsureCacheDirectory();
        std::string cacheError;
        if (!WriteAtomic(path, data, cacheError))
            Report(progress, "Auto-download: cannot cache " + Utf8FromWide(path) + " (" + cacheError + ").");
    };

    const std::wstring cacheModule = CachePathFor(L"Module.dll");
    {
        std::vector<uint8_t> localBytes;
        bool localPresent = false;
        std::string localDetail;
        if (TryReadLocalPayload(L"Module.dll", true, "Aurion_emu_attach", localBytes, localPresent, localDetail))
        {
        }
        else
        {
            if (localPresent)
                Report(progress, "Ignoring local Module.dll beside loader: " + localDetail);
            if (!TryReadCachedVerified(cacheModule, kModuleSize, kModuleSha256, bytes))
            {
                if (GetFileAttributesW(cacheModule.c_str()) != INVALID_FILE_ATTRIBUTES)
                {
                    // Stale cache from an earlier pin: remove it so inject
                    // re-downloads the pinned artifact instead of re-reading
                    // this file and rejecting it again.
                    if (DeleteFileW(cacheModule.c_str()))
                        Report(progress, "Discarded stale cached Module.dll (SHA-256 does not match the pinned build).");
                }
                Report(progress, "Auto-download: fetching Module.dll in background...");
                if (DownloadVerifiedAny(L"Module.dll", kModuleUrl, "Module.dll", kModuleSize, kModuleSha256, progress,
                                        bytes, error))
                    writeCacheFile(cacheModule, bytes);
                else
                {
                    Report(progress, "Auto-download Module.dll failed (" + error + "); will retry at inject.");
                    error.clear();
                }
                bytes.clear();
                if (PrefetchCancelled())
                    return;
            }
        }
    }

    const std::wstring cacheDecompiler = CachePathFor(L"decompiler.exe");
    {
        std::vector<uint8_t> localBytes;
        bool localPresent = false;
        std::string localDetail;
        if (TryReadLocalPayload(L"decompiler.exe", false, nullptr, localBytes, localPresent, localDetail))
        {
        }
        else
        {
            if (localPresent)
                Report(progress, "Ignoring local decompiler.exe beside loader: " + localDetail);
            if (!TryReadCachedVerified(cacheDecompiler, kDecompilerSize, kDecompilerSha256, bytes))
            {
                if (DownloadVerifiedAny(L"decompiler.exe", kDecompilerUrl, "decompiler.exe", kDecompilerSize,
                                        kDecompilerSha256, progress, bytes, error))
                    writeCacheFile(cacheDecompiler, bytes);
                else
                {
                    Report(progress, "Auto-download decompiler.exe failed (" + error + "); will retry at inject.");
                    error.clear();
                }
                bytes.clear();
            }
        }
    }

}

std::vector<Removal> RemoveAll(const RuntimePayloads& payloads)
{
    std::vector<std::wstring> targets;
    if (!payloads.modulePath.empty())
        targets.push_back(payloads.modulePath);
    if (!payloads.decompilerPath.empty())
        targets.push_back(payloads.decompilerPath);

    std::vector<Removal> results;
    results.reserve(targets.size());
    for (const std::wstring& path : targets)
    {
        Removal removal;
        removal.path = path;

        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD lookupError = GetLastError();
            if (lookupError == ERROR_FILE_NOT_FOUND || lookupError == ERROR_PATH_NOT_FOUND)
                removal.state = Removal::State::Absent;
            else
            {
                removal.state = Removal::State::Failed;
                removal.error = lookupError;
            }
            results.push_back(std::move(removal));
            continue;
        }
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        {
            removal.state = Removal::State::Failed;
            removal.error = ERROR_DIRECTORY;
            results.push_back(std::move(removal));
            continue;
        }
        if ((attributes & FILE_ATTRIBUTE_READONLY) != 0)
            SetFileAttributesW(path.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY);

        DWORD deleteError = ERROR_SUCCESS;
        if (DeleteWithRetries(path, deleteError))
        {
            removal.state = Removal::State::Deleted;
        }
        else
        {
            // Locked (mapped Module.dll / running decompiler.exe): leave
            // the file in place for the PID-exit sweeper, which deletes
            // it once the target process exits. Do NOT schedule a reboot
            // deletion here — that made the file undeletable until reboot
            // and stranded the whole runtime directory in Temp.
            removal.state = Removal::State::Failed;
            removal.error = deleteError != ERROR_SUCCESS ? deleteError : GetLastError();
        }
        results.push_back(std::move(removal));
    }

    bool payloadStillLocked = false;
    for (const Removal& removal : results)
    {
        if (removal.state == Removal::State::ScheduledForReboot || removal.state == Removal::State::Failed)
        {
            payloadStillLocked = true;
            break;
        }
    }
    if (!payloadStillLocked && !payloads.runtimeDirectory.empty())
    {
        RemoveRuntimeOwnerMarker(payloads.runtimeDirectory);
        std::error_code ec;
        std::filesystem::remove_all(payloads.runtimeDirectory, ec);
        if (ec)
            RemoveDirectoryW(payloads.runtimeDirectory.c_str());
    }
    return results;
}

void SweepRuntimeDirectory(const RuntimePayloads& payloads)
{
    if (payloads.runtimeDirectory.empty())
        return;
    std::error_code ec;
    for (int attempt = 0; attempt < 60; ++attempt)
    {
        RemoveRuntimeOwnerMarker(payloads.runtimeDirectory);
        ec.clear();
        std::filesystem::remove_all(payloads.runtimeDirectory, ec);
        if (!ec || !std::filesystem::exists(payloads.runtimeDirectory, ec))
            return;
        Sleep(200);
    }
}

bool PurgePayloadCache(const ProgressFn& progress)
{
    // Stop any background prefetch from refilling the folder, then remove the
    // whole cache tree. g_cacheWriteMutex serializes against an in-flight
    // prefetch download/write so the directory cannot reappear after cleanup.
    g_prefetchCancelled.store(true, std::memory_order_release);

    const std::wstring directory = CacheDirectory();
    std::error_code ec;
    {
        std::lock_guard<std::mutex> lock(g_cacheWriteMutex);
        if (!std::filesystem::exists(directory, ec))
        {
            Report(progress, "Payload cache already absent.");
            return true;
        }
        for (int attempt = 0; attempt < 10; ++attempt)
        {
            ec.clear();
            std::filesystem::remove_all(directory, ec);
            if (!ec && !std::filesystem::exists(directory, ec))
            {
                Report(progress, "Removed payload cache: " + Utf8FromWide(directory));
                return true;
            }
            Sleep(100);
        }
        for (const wchar_t* name : { L"Module.dll", L"decompiler.exe", L"vc_redist.x64.exe" })
        {
            const std::wstring file = JoinPath(directory, name);
            const DWORD attributes = GetFileAttributesW(file.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY) != 0)
                SetFileAttributesW(file.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY);
            DeleteFileW(file.c_str());
        }
        ec.clear();
        std::filesystem::remove_all(directory, ec);
    }
    ec.clear();
    if (!std::filesystem::exists(directory, ec))
    {
        Report(progress, "Removed payload cache: " + Utf8FromWide(directory));
        return true;
    }
    Report(progress, "Payload cache could not be fully removed (" + Win32ErrorText(GetLastError()) + "): " +
                         Utf8FromWide(directory));
    return false;
}
} // namespace AurionPayload
