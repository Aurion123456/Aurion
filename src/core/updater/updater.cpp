#include "core/updater/updater.hpp"

#include "core/diagnostics/health.hpp"
#include "core/diagnostics/log.hpp"
#include "core/features/feature_gates.hpp"
#include "core/globals.hpp"
#include "core/module_info.hpp"

#include <Windows.h>

#include <bcrypt.h>
#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace Updater
{
namespace
{
std::atomic<bool> g_Started{false};
std::atomic<bool> g_CheckRunning{false};
std::atomic<bool> g_Updating{false};
std::mutex g_StatusMutex;
std::string g_StatusMessage;

struct PendingUpdate
{
    bool available = false;
    std::string tagName;
    std::string dllUrl;
    std::string decompilerUrl;
    std::string expectedDllSha;
    std::string expectedDecSha;
    std::filesystem::path dllPath;
};

std::mutex g_PendingMutex;
PendingUpdate g_Pending;

void SetStatusMessage(std::string msg)
{
    std::lock_guard<std::mutex> lock(g_StatusMutex);
    g_StatusMessage = std::move(msg);
}

std::filesystem::path CurrentModulePath()
{
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&CurrentModulePath), &mod) ||
        !mod)
    {
        return {};
    }

    wchar_t buf[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};

    std::filesystem::path p(std::wstring(buf, len));
    std::error_code ec;
    if (!std::filesystem::exists(p, ec))
        return {};
    return p;
}

std::wstring PidSuffix()
{
    return L"." + std::to_wstring(GetCurrentProcessId());
}

bool ProcessIsAlive(uint32_t pid)
{
    if (pid == 0)
        return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(process, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(process);
    return alive;
}

bool ParsePidSuffix(const std::wstring& text, uint32_t& outPid)
{
    if (text.empty() || text.size() > 10)
        return false;
    uint64_t value = 0;
    for (wchar_t c : text)
    {
        if (c < L'0' || c > L'9')
            return false;
        value = value * 10 + static_cast<uint64_t>(c - L'0');
        if (value > 0xFFFFFFFFull)
            return false;
    }
    if (value == 0)
        return false;
    outPid = static_cast<uint32_t>(value);
    return true;
}

void CleanupOldFiles(const std::filesystem::path& dir)
{
    // Own per-PID temp/backup files are always stale at startup; backups from
    // dead processes are safe too. Never touch a live peer's files: another
    // instance may be mid-swap with its own suffix.
    const uint32_t selfPid = GetCurrentProcessId();
    static const std::wstring prefixes[] = {L"Module.dll.old.", L"Module.dll.tmp.", L"decompiler.exe.old.",
                                            L"decompiler.exe.tmp."};
    std::error_code ec;
    std::filesystem::directory_iterator it(dir, ec);
    const std::filesystem::directory_iterator end;
    if (ec)
        return;
    while (it != end)
    {
        std::error_code entryError;
        if (it->is_regular_file(entryError))
        {
            const std::wstring name = it->path().filename().wstring();
            for (const std::wstring& prefix : prefixes)
            {
                if (name.size() <= prefix.size() || name.compare(0, prefix.size(), prefix) != 0)
                    continue;
                uint32_t pid = 0;
                if (ParsePidSuffix(name.substr(prefix.size()), pid) && (pid == selfPid || !ProcessIsAlive(pid)))
                    std::filesystem::remove(it->path(), entryError);
                break;
            }
        }
        it.increment(ec);
        if (ec)
            break;
    }
}

struct Semver
{
    int major = 0;
    int minor = 0;
    int patch = 0;
    bool valid = false;
};

bool ParseVersionComponent(const std::string& text, size_t& position, int& value)
{
    if (position >= text.size() || !std::isdigit(static_cast<unsigned char>(text[position])))
        return false;
    long long parsed = 0;
    while (position < text.size() && std::isdigit(static_cast<unsigned char>(text[position])))
    {
        parsed = parsed * 10 + (text[position] - '0');
        if (parsed > 100000000LL)
            return false;
        ++position;
    }
    value = static_cast<int>(parsed);
    return true;
}

Semver ParseSemver(const std::string& raw)
{
    size_t begin = 0;
    size_t end = raw.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(raw[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(raw[end - 1])))
        --end;
    std::string s = raw.substr(begin, end - begin);
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V'))
        s.erase(s.begin());

    Semver out{};
    size_t pos = 0;
    if (!ParseVersionComponent(s, pos, out.major) || pos >= s.size() || s[pos] != '.')
        return out;
    ++pos;
    if (!ParseVersionComponent(s, pos, out.minor))
        return out;
    if (pos < s.size() && s[pos] == '.')
    {
        ++pos;
        if (!ParseVersionComponent(s, pos, out.patch))
            return out;
    }
    else
    {
        // Project versions are also published as major.minor (e.g. "1.5").
        out.patch = 0;
    }
    if (pos < s.size() && s[pos] != '-' && s[pos] != '+')
        return out;
    out.valid = true;
    return out;
}

bool IsNewerVersion(const Semver& remote, const Semver& local)
{
    if (!remote.valid || !local.valid)
        return false;
    if (remote.major != local.major)
        return remote.major > local.major;
    if (remote.minor != local.minor)
        return remote.minor > local.minor;
    return remote.patch > local.patch;
}

bool IsSameVersion(const Semver& remote, const Semver& local)
{
    return remote.valid && local.valid && remote.major == local.major && remote.minor == local.minor &&
           remote.patch == local.patch;
}

struct Sha256Context
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD hashLen = 0;

    ~Sha256Context()
    {
        if (hash)
            BCryptDestroyHash(hash);
        if (alg)
            BCryptCloseAlgorithmProvider(alg, 0);
    }

    bool Init()
    {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        {
            alg = nullptr;
            return false;
        }
        DWORD cbData = 0;
        if (BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData,
                              0) != 0 ||
            hashLen != 32 || BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) != 0)
        {
            if (hash)
            {
                BCryptDestroyHash(hash);
                hash = nullptr;
            }
            BCryptCloseAlgorithmProvider(alg, 0);
            alg = nullptr;
            return false;
        }
        return true;
    }

    bool Update(const void* data, size_t size)
    {
        const auto* bytes = static_cast<const unsigned char*>(data);
        if (!bytes && size != 0)
            return false;
        while (size > 0)
        {
            const size_t chunk = std::min<size_t>(size, 0x40000000u);
            if (BCryptHashData(hash, const_cast<PUCHAR>(bytes), static_cast<ULONG>(chunk), 0) != 0)
                return false;
            bytes += chunk;
            size -= chunk;
        }
        return true;
    }

    bool FinishHex(std::string& out)
    {
        std::array<unsigned char, 32> digest{};
        if (BCryptFinishHash(hash, digest.data(), hashLen, 0) != 0)
            return false;
        static constexpr char kHex[] = "0123456789abcdef";
        out.clear();
        out.reserve(64);
        for (unsigned char b : digest)
        {
            out.push_back(kHex[(b >> 4) & 0xF]);
            out.push_back(kHex[b & 0xF]);
        }
        return true;
    }
};

std::string Sha256Hex(const void* data, size_t size)
{
    Sha256Context context;
    if (!context.Init() || !context.Update(data, size))
        return {};
    std::string result;
    return context.FinishHex(result) ? result : std::string{};
}

std::string FileSha256Hex(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};

    Sha256Context context;
    if (!context.Init())
        return {};

    std::array<char, 65536> buffer{};
    bool anyBytes = false;
    while (in)
    {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = in.gcount();
        if (count > 0)
        {
            anyBytes = true;
            if (!context.Update(buffer.data(), static_cast<size_t>(count)))
                return {};
        }
    }
    if (!in.eof() || in.bad() || !anyBytes)
        return {};

    std::string result;
    return context.FinishHex(result) ? result : std::string{};
}

bool IsHexSha256(const std::string& value)
{
    if (value.size() != 64)
        return false;
    for (unsigned char c : value)
    {
        if (!std::isxdigit(c))
            return false;
    }
    return true;
}

std::unordered_map<std::string, std::string> ParseSha256Sums(const std::string& body)
{
    std::unordered_map<std::string, std::string> map;
    std::istringstream iss(body);
    std::string line;
    while (std::getline(iss, line))
    {
        std::istringstream ls(line);
        std::string hash, name;
        if (ls >> hash >> name)
        {
            std::transform(hash.begin(), hash.end(), hash.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (IsHexSha256(hash))
                map[name] = hash;
        }
    }
    return map;
}

struct StagedSwap
{
    std::filesystem::path target;
    std::filesystem::path temp;
    std::filesystem::path backup;
    bool hadExisting = false;
    bool backedUp = false;
    bool installed = false;
};

void RemoveQuietly(const std::filesystem::path& path)
{
    if (path.empty())
        return;
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

bool StageVerifiedFile(const std::filesystem::path& targetPath, const std::string& url, const std::string& expectedSha,
                       std::filesystem::path& outTempPath)
{
    outTempPath.clear();
    if (targetPath.empty() || url.empty())
    {
        LOGF("Updater", "Refusing to stage binary with a missing path or URL");
        return false;
    }
    if (!IsHexSha256(expectedSha))
    {
        // Fail closed: never swap in a binary whose hash was not published.
        LOGF("Updater", "Refusing to swap unverified binary (no valid SHA-256 published) for %s", url.c_str());
        return false;
    }

    const cpr::Response res =
        cpr::Get(cpr::Url{url}, cpr::Header{{"User-Agent", ModuleInfo::UpdaterUserAgent}}, cpr::Timeout{60000});
    if (res.status_code != 200 || res.text.empty())
    {
        LOGF("Updater", "Download failed for %s (status=%ld)", url.c_str(), res.status_code);
        return false;
    }

    const std::string actualSha = Sha256Hex(res.text.data(), res.text.size());
    if (actualSha != expectedSha)
    {
        LOGF("Updater", "SHA-256 mismatch for %s (expected=%s actual=%s)", url.c_str(), expectedSha.c_str(),
             actualSha.c_str());
        return false;
    }

    const std::filesystem::path tmpPath = std::filesystem::path(targetPath.wstring() + L".tmp" + PidSuffix());
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            LOGF("Updater", "Failed to open temp file for writing");
            return false;
        }
        out.write(res.text.data(), static_cast<std::streamsize>(res.text.size()));
        out.flush();
        if (!out)
        {
            out.close();
            RemoveQuietly(tmpPath);
            LOGF("Updater", "Failed to write temp file");
            return false;
        }
        out.close();
        if (out.fail())
        {
            RemoveQuietly(tmpPath);
            LOGF("Updater", "Failed to close temp file");
            return false;
        }
    }

    // Re-verify the bytes that actually landed on disk before swapping.
    if (FileSha256Hex(tmpPath) != expectedSha)
    {
        LOGF("Updater", "SHA-256 mismatch on temp file for %s; refusing to swap", url.c_str());
        RemoveQuietly(tmpPath);
        return false;
    }

    outTempPath = tmpPath;
    return true;
}

bool CommitStagedSwaps(std::vector<StagedSwap>& items)
{
    auto rollback = [&items]()
    {
        for (auto it = items.rbegin(); it != items.rend(); ++it)
        {
            StagedSwap& item = *it;
            if (item.installed)
            {
                if (item.hadExisting)
                {
                    if (!MoveFileExW(item.backup.c_str(), item.target.c_str(), MOVEFILE_REPLACE_EXISTING))
                        LOGF("Updater", "Rollback failed for %s (err=%lu)", item.target.string().c_str(), GetLastError());
                }
                else
                {
                    DeleteFileW(item.target.c_str());
                }
                item.installed = false;
                item.backedUp = false;
            }
            else if (item.backedUp)
            {
                if (!MoveFileExW(item.backup.c_str(), item.target.c_str(), MOVEFILE_REPLACE_EXISTING))
                    LOGF("Updater", "Rollback failed for %s (err=%lu)", item.target.string().c_str(), GetLastError());
                item.backedUp = false;
            }
            RemoveQuietly(item.temp);
        }
    };

    std::error_code ec;
    for (StagedSwap& item : items)
    {
        item.hadExisting = std::filesystem::exists(item.target, ec);
        if (ec)
        {
            LOGF("Updater", "Failed to inspect target %s: %s", item.target.string().c_str(), ec.message().c_str());
            rollback();
            return false;
        }
        item.backup = std::filesystem::path(item.target.wstring() + L".old" + PidSuffix());
        if (item.hadExisting)
        {
            if (!MoveFileExW(item.target.c_str(), item.backup.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                LOGF("Updater", "Failed to rename active binary %s to .old (err=%lu)", item.target.string().c_str(),
                     GetLastError());
                rollback();
                return false;
            }
            item.backedUp = true;
        }
    }

    for (StagedSwap& item : items)
    {
        if (!MoveFileExW(item.temp.c_str(), item.target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            LOGF("Updater", "Failed to move new binary %s into place (err=%lu)", item.target.string().c_str(),
                 GetLastError());
            rollback();
            return false;
        }
        item.installed = true;
    }
    return true;
}

bool ApplyPendingUpdate()
{
    PendingUpdate pending;
    {
        std::lock_guard<std::mutex> lock(g_PendingMutex);
        if (!g_Pending.available)
            return false;
        pending = g_Pending;
    }

    if (g_Updating.exchange(true))
        return false;
    struct UpdatingGuard
    {
        ~UpdatingGuard() { g_Updating.store(false); }
    } updatingGuard;

    // Serialize swaps across processes: several injected clients can share
    // one Module.dll path in a multi-instance setup.
    HANDLE updateMutex = CreateMutexW(nullptr, FALSE, L"Global\\AurionV1UpdaterMutex");
    if (!updateMutex)
        updateMutex = CreateMutexW(nullptr, FALSE, L"Local\\AurionV1UpdaterMutex");
    if (updateMutex)
    {
        const DWORD waitResult = WaitForSingleObject(updateMutex, 30000);
        if (waitResult != WAIT_OBJECT_0 && waitResult != WAIT_ABANDONED)
        {
            LOGF("Updater", "Timed out waiting for the cross-process update lock (err=%lu)", GetLastError());
            SetStatusMessage("Update " + pending.tagName + " failed");
            CloseHandle(updateMutex);
            return false;
        }
    }
    struct UpdateMutexGuard
    {
        HANDLE handle;
        ~UpdateMutexGuard()
        {
            if (handle)
            {
                ReleaseMutex(handle);
                CloseHandle(handle);
            }
        }
    } updateMutexGuard{updateMutex};

    SetStatusMessage("Updating " + pending.tagName + "...");

    if (pending.dllPath.empty() || !IsHexSha256(pending.expectedDllSha) ||
        (!pending.decompilerUrl.empty() && !IsHexSha256(pending.expectedDecSha)))
    {
        LOGF("Updater", "Refusing update %s: required URL or published SHA-256 is missing", pending.tagName.c_str());
        SetStatusMessage("Update " + pending.tagName + " failed");
        return false;
    }

    const std::filesystem::path decPath = pending.dllPath.parent_path() / ModuleInfo::DecompilerFileNameW;
    const bool needDll = FileSha256Hex(pending.dllPath) != pending.expectedDllSha;
    const bool needDec = !pending.decompilerUrl.empty() && FileSha256Hex(decPath) != pending.expectedDecSha;

    if (!needDll && !needDec)
    {
        {
            std::lock_guard<std::mutex> lock(g_PendingMutex);
            g_Pending.available = false;
        }
        LOGF("Updater", "Update %s already in place; restart Roblox to apply", pending.tagName.c_str());
        SetStatusMessage("Update " + pending.tagName + " ready (restart)");
        EventLog::Emit("Update", "status=applied tag=" + pending.tagName);
        return true;
    }

    std::vector<StagedSwap> swaps;
    std::filesystem::path dllTemp;
    std::filesystem::path decTemp;
    if (needDll)
    {
        if (!StageVerifiedFile(pending.dllPath, pending.dllUrl, pending.expectedDllSha, dllTemp))
        {
            SetStatusMessage("Update " + pending.tagName + " failed");
            return false;
        }
        swaps.push_back(StagedSwap{pending.dllPath, dllTemp, {}});
    }
    if (needDec)
    {
        if (!StageVerifiedFile(decPath, pending.decompilerUrl, pending.expectedDecSha, decTemp))
        {
            RemoveQuietly(dllTemp);
            SetStatusMessage("Update " + pending.tagName + " failed");
            return false;
        }
        swaps.push_back(StagedSwap{decPath, decTemp, {}});
    }

    // Both binaries are fully downloaded and verified before any target is
    // touched; the commit rolls back every target if either rename fails.
    if (!CommitStagedSwaps(swaps))
    {
        SetStatusMessage("Update " + pending.tagName + " failed");
        EventLog::Emit("Update", "status=apply_failed tag=" + pending.tagName);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_PendingMutex);
        g_Pending.available = false;
    }
    LOGF("Updater", "Updated Aurion V1 to %s; restart Roblox to apply", pending.tagName.c_str());
    SetStatusMessage("Update " + pending.tagName + " ready (restart)");
    return true;
}

bool RunUpdateCheck(bool applyIfEnabled)
{
    const std::filesystem::path dllPath = CurrentModulePath();
    if (dllPath.empty())
    {
        LOGF("Updater", "Skipping auto-update: module path unavailable on disk");
        EventLog::Emit("Update", "status=skipped reason=module_path_unavailable");
        return false;
    }

    const std::filesystem::path dir = dllPath.parent_path();
    CleanupOldFiles(dir);

    const Semver localVer = ParseSemver(ModuleInfo::Version);
    if (!localVer.valid)
    {
        LOGF("Updater", "Skipping auto-update: local version '%s' is not a valid version", ModuleInfo::Version);
        return false;
    }
    const cpr::Response apiRes =
        cpr::Get(cpr::Url{ModuleInfo::AutoUpdateUrl},
                 cpr::Header{{"User-Agent", ModuleInfo::UpdaterUserAgent}, {"Accept", "application/vnd.github+json"}},
                 cpr::Timeout{10000});

    if (apiRes.status_code != 200 || apiRes.text.empty())
    {
        LOGF("Updater", "Release check failed (status=%ld)", apiRes.status_code);
        EventLog::Emit("Update", "status=check_failed http_status=" + std::to_string(apiRes.status_code));
        return false;
    }

    nlohmann::json release;
    try
    {
        release = nlohmann::json::parse(apiRes.text);
    }
    catch (...)
    {
        LOGF("Updater", "Failed to parse GitHub release JSON");
        EventLog::Emit("Update", "status=parse_failed");
        return false;
    }
    if (!release.is_object())
    {
        LOGF("Updater", "GitHub release payload is not an object");
        EventLog::Emit("Update", "status=parse_failed");
        return false;
    }

    auto jsonString = [](const nlohmann::json& object, const char* key) -> std::string
    {
        const auto it = object.find(key);
        if (it != object.end() && it->is_string())
            return it->get<std::string>();
        return {};
    };

    const std::string tagName = jsonString(release, "tag_name");
    if (tagName.empty())
    {
        LOGF("Updater", "GitHub release has no tag_name");
        return false;
    }
    const Semver remoteVer = ParseSemver(tagName);
    if (!remoteVer.valid)
    {
        LOGF("Updater", "Release tag '%s' is not a valid version", tagName.c_str());
        return false;
    }
    const bool newerVersion = IsNewerVersion(remoteVer, localVer);
    const bool sameVersion = IsSameVersion(remoteVer, localVer);
    if (!newerVersion && !sameVersion)
    {
        LOGF("Updater", "Up to date (local=%s latest=%s)", ModuleInfo::Version, tagName.c_str());
        EventLog::Emit("Update", std::string("status=up_to_date local=") + ModuleInfo::Version + " latest=" + tagName);
        return true;
    }

    std::string dllUrl;
    std::string decompilerUrl;
    std::string sumsUrl;
    const auto assetsIt = release.find("assets");
    if (assetsIt != release.end() && assetsIt->is_array())
    {
        for (const auto& asset : *assetsIt)
        {
            if (!asset.is_object())
                continue;
            const std::string name = jsonString(asset, "name");
            const std::string url = jsonString(asset, "browser_download_url");
            if (name == ModuleInfo::ModuleAssetName)
                dllUrl = url;
            else if (name == ModuleInfo::DecompilerAssetName)
                decompilerUrl = url;
            else if (name == ModuleInfo::ChecksumsAssetName)
                sumsUrl = url;
        }
    }

    if (dllUrl.empty())
    {
        LOGF("Updater", "Release %s has no %s asset", tagName.c_str(), ModuleInfo::ModuleAssetName);
        EventLog::Emit("Update", "status=missing_asset tag=" + tagName);
        return false;
    }

    std::unordered_map<std::string, std::string> sums;
    if (!sumsUrl.empty())
    {
        const cpr::Response sumsRes =
            cpr::Get(cpr::Url{sumsUrl}, cpr::Header{{"User-Agent", ModuleInfo::UpdaterUserAgent}}, cpr::Timeout{10000});
        if (sumsRes.status_code == 200)
            sums = ParseSha256Sums(sumsRes.text);
        else
            LOGF("Updater", "Checksum download failed (status=%ld)", sumsRes.status_code);
    }

    const std::string expectedDllSha =
        sums.count(ModuleInfo::ModuleAssetName) ? sums[ModuleInfo::ModuleAssetName] : std::string{};
    const std::string expectedDecSha =
        sums.count(ModuleInfo::DecompilerAssetName) ? sums[ModuleInfo::DecompilerAssetName] : std::string{};

    if (sameVersion)
    {
        const std::string currentDllSha = FileSha256Hex(dllPath);
        const bool dllComparable = IsHexSha256(expectedDllSha) && !currentDllSha.empty();
        const bool dllNeeds = dllComparable && currentDllSha != expectedDllSha;
        bool decNeeds = false;
        if (!decompilerUrl.empty() && IsHexSha256(expectedDecSha))
        {
            const std::filesystem::path decPath = dllPath.parent_path() / ModuleInfo::DecompilerFileNameW;
            decNeeds = FileSha256Hex(decPath) != expectedDecSha;
        }
        if (!dllNeeds && !decNeeds)
        {
            LOGF("Updater", "Up to date (local=%s latest=%s sha=%s)", ModuleInfo::Version, tagName.c_str(),
                 currentDllSha.c_str());
            EventLog::Emit("Update",
                           std::string("status=up_to_date local=") + ModuleInfo::Version + " latest=" + tagName);
            return true;
        }
        LOGF("Updater", "Newer build detected for %s (local_sha=%s remote_sha=%s dec=%d)", tagName.c_str(),
             currentDllSha.c_str(), expectedDllSha.c_str(), decNeeds ? 1 : 0);
    }

    if (!IsHexSha256(expectedDllSha) || (!decompilerUrl.empty() && !IsHexSha256(expectedDecSha)))
    {
        // Fail closed before exposing a pending update that could never be applied.
        LOGF("Updater", "Release %s is missing a valid SHA-256 for a required asset", tagName.c_str());
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_PendingMutex);
        g_Pending.available = true;
        g_Pending.tagName = tagName;
        g_Pending.dllUrl = dllUrl;
        g_Pending.decompilerUrl = decompilerUrl;
        g_Pending.expectedDllSha = expectedDllSha;
        g_Pending.expectedDecSha = expectedDecSha;
        g_Pending.dllPath = dllPath;
    }

    if (applyIfEnabled && FeatureGates::AutoUpdateEnabled())
    {
        EventLog::Emit("Update", "status=available tag=" + tagName + " auto_update=true");
        return ApplyPendingUpdate();
    }

    LOGF("Updater", "Update %s available (auto-update disabled)", tagName.c_str());
    SetStatusMessage("Update " + tagName + " available");
    EventLog::Emit("Update", "status=available tag=" + tagName + " auto_update=false");
    return true;
}
} // namespace

void StartBackgroundCheck()
{
    if (g_Started.exchange(true))
        return;
    if (g_CheckRunning.exchange(true))
    {
        g_Started.store(false);
        return;
    }

    try
    {
        std::thread(
            []()
            {
                struct CheckGuard
                {
                    ~CheckGuard() { g_CheckRunning.store(false); }
                } guard;
                try
                {
                    if (Shared::ModuleUnloading.load(std::memory_order_acquire))
                        return;
                    Health::SetComponent("Updater", true, "checking for updates");
                    const bool checked = RunUpdateCheck(true);
                    if (Shared::ModuleUnloading.load(std::memory_order_acquire))
                        return;
                    Health::SetComponent("Updater", checked, checked ? "update check complete" : "update check failed");
                }
                catch (...)
                {
                    LOGF("Updater", "Unhandled exception during update check");
                    EventLog::Emit("Update", "status=exception");
                    Health::SetComponent("Updater", false, "update check exception");
                }
            })
            .detach();
    }
    catch (...)
    {
        g_CheckRunning.store(false);
        g_Started.store(false);
        Health::SetComponent("Updater", false, "update check thread failed to start");
        LOGF("Updater", "Failed to start background update check thread");
    }
}

std::string GetStatusMessage()
{
    std::lock_guard<std::mutex> lock(g_StatusMutex);
    return g_StatusMessage;
}

bool IsUpdateAvailable()
{
    std::lock_guard<std::mutex> lock(g_PendingMutex);
    return g_Pending.available;
}

bool IsUpdating()
{
    return g_Updating.load();
}

std::string GetAvailableVersion()
{
    std::lock_guard<std::mutex> lock(g_PendingMutex);
    return g_Pending.available ? g_Pending.tagName : std::string{};
}

void TriggerUpdate(bool applyIfFound)
{
    if (g_Updating.load())
        return;
    if (g_CheckRunning.exchange(true))
        return;

    try
    {
        std::thread(
            [applyIfFound]()
            {
                struct CheckGuard
                {
                    ~CheckGuard() { g_CheckRunning.store(false); }
                } guard;
                try
                {
                    if (Shared::ModuleUnloading.load(std::memory_order_acquire))
                        return;
                    if (IsUpdateAvailable())
                    {
                        if (applyIfFound)
                            ApplyPendingUpdate();
                        else
                            SetStatusMessage("Update " + GetAvailableVersion() + " available");
                        return;
                    }
                    SetStatusMessage("Checking for updates...");
                    const bool checked = RunUpdateCheck(false);
                    if (Shared::ModuleUnloading.load(std::memory_order_acquire))
                        return;
                    if (applyIfFound && IsUpdateAvailable())
                    {
                        ApplyPendingUpdate();
                        Health::SetComponent("Updater", true, "update check complete");
                    }
                    else
                    {
                        if (!IsUpdateAvailable() && GetStatusMessage() == "Checking for updates...")
                            SetStatusMessage(checked ? "Up to date" : "Update check failed");
                        Health::SetComponent("Updater", checked, checked ? "update check complete" : "update check failed");
                    }
                }
                catch (...)
                {
                    LOGF("Updater", "Unhandled exception during manual update");
                    if (GetStatusMessage() == "Checking for updates...")
                        SetStatusMessage("Update check failed");
                    Health::SetComponent("Updater", false, "update check exception");
                }
            })
            .detach();
    }
    catch (...)
    {
        g_CheckRunning.store(false);
        Health::SetComponent("Updater", false, "update check thread failed to start");
        LOGF("Updater", "Failed to start manual update thread");
        if (GetStatusMessage() == "Checking for updates...")
            SetStatusMessage("Update check failed");
    }
}
} // namespace Updater
