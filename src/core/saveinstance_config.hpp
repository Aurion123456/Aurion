#pragma once

#include "core/globals.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

// Persistent, user-editable defaults for saveinstance(). Stored next to
// tabs.json (workspace parent) as saveinstance.json so the internal UI and
// the Lua-facing saveinstance() always see the same configuration.
namespace SaveInstanceSettings
{
struct Config
{
    // Output / naming
    bool useGameName = true;
    bool addTimestamp = true;
    bool uniqueFileNames = false;
    bool copyToClipboard = false;
    bool openFolderAfterSave = false;
    std::string customFileName;
    std::string outputSubfolder;
    // "rbxl" (place) or "rbxmx" (model). Explicit, so the extension and the
    // file the serializer writes never disagree.
    std::string outputFormat = "rbxl";
    // Persist a resumable checkpoint next to the target and continue from the
    // last completed root when the same target is saved again.
    bool resume = true;

    // What to save
    bool skipSaveInstance = false;
    bool decompileScripts = false;
    int decompileLimit = 32;
    std::string decompilerFlags;
    bool savePlayers = false;
    bool savePlayerCharacters = false;
    bool saveNilInstances = false;
    bool ignoreArchivable = false;
    bool noscripts = false;

    // Filters
    bool skipDerivedProps = true;
    bool skipPartNoise = true;
    bool skipLegacyNoise = true;
    bool skipUiNoise = true;
    bool skipVisualExtras = false;
    std::string ignoreNames;
    std::string ignoreClasses;
    std::string skipProperties;

    // Performance / progress window
    int chunkStartMs = 10;
    int chunkStepMs = 2;
    int chunkMaxMs = 56;
    int instanceTimeoutMs = 1000;
    bool showProgressWindow = true;
};

inline Config Defaults()
{
    return Config{};
}

inline void Normalize(Config& c)
{
    if (c.outputFormat != "rbxl" && c.outputFormat != "rbxmx")
        c.outputFormat = "rbxl";
    c.chunkStartMs = std::clamp(c.chunkStartMs, 4, 200);
    c.chunkStepMs = std::clamp(c.chunkStepMs, 0, 32);
    c.chunkMaxMs = std::clamp(c.chunkMaxMs, 8, 300);
    // A budget smaller than the initial slice makes the scheduler overshoot
    // on the first pass; keep the ceiling at least as large as the start slice.
    if (c.chunkMaxMs < c.chunkStartMs)
        c.chunkMaxMs = c.chunkStartMs;
    c.instanceTimeoutMs = std::clamp(c.instanceTimeoutMs, 50, 30000);
    c.decompileLimit = std::clamp(c.decompileLimit, 0, 1000);
}

inline std::vector<std::string> SplitList(const std::string& text)
{
    std::vector<std::string> out;
    std::string current;
    auto flush = [&]()
    {
        const size_t first = current.find_first_not_of(" \t\r\n");
        if (first != std::string::npos)
        {
            const size_t last = current.find_last_not_of(" \t\r\n");
            out.push_back(current.substr(first, last - first + 1));
        }
        current.clear();
    };
    for (char ch : text)
    {
        if (ch == ',' || ch == '\n' || ch == '\r')
            flush();
        else
            current.push_back(ch);
    }
    flush();
    return out;
}

inline std::unordered_set<std::string> SplitListSet(const std::string& text)
{
    std::unordered_set<std::string> out;
    for (auto& item : SplitList(text))
        out.insert(std::move(item));
    return out;
}

inline std::filesystem::path ConfigPath()
{
    if (!Shared::workspace_folder.empty())
        return Shared::workspace_folder.parent_path() / "saveinstance.json";
    return {};
}

namespace Detail
{
inline std::mutex g_mutex;
inline Config g_config;
inline bool g_loaded = false;
inline std::filesystem::path g_loadedPath;
inline std::atomic<uint64_t> g_saveSequence{0};
constexpr size_t kMaxConfigBytes = 256 * 1024;

inline bool ReadBool(const nlohmann::json& j, const char* key, bool& target)
{
    const auto it = j.find(key);
    if (it == j.end() || !it->is_boolean())
        return false;
    target = it->get<bool>();
    return true;
}

inline bool ReadInt(const nlohmann::json& j, const char* key, int& target)
{
    const auto it = j.find(key);
    if (it == j.end())
        return false;
    if (it->is_number_unsigned())
    {
        const uint64_t value = it->get<uint64_t>();
        if (value > static_cast<uint64_t>(INT_MAX))
            return false;
        target = static_cast<int>(value);
        return true;
    }
    if (!it->is_number_integer())
        return false;
    const int64_t value = it->get<int64_t>();
    if (value < INT_MIN || value > INT_MAX)
        return false;
    target = static_cast<int>(value);
    return true;
}

inline bool ReadString(const nlohmann::json& j, const char* key, std::string& target)
{
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string())
        return false;
    target = it->get<std::string>();
    return true;
}

inline void LoadLocked(const std::filesystem::path& path)
{
    try
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return;
        // Bound the read before parsing: a corrupt or hostile config file must
        // not be able to balloon memory through unbounded stream parsing.
        std::string content;
        content.reserve(4096);
        char chunk[4096];
        while (in)
        {
            in.read(chunk, sizeof(chunk));
            const std::streamsize count = in.gcount();
            if (count > 0)
            {
                const size_t bytes = static_cast<size_t>(count);
                if (content.size() + bytes > kMaxConfigBytes)
                    return;
                content.append(chunk, bytes);
            }
        }
        if (in.bad() || !in.eof())
            return;
        const nlohmann::json j = nlohmann::json::parse(content);
        if (!j.is_object())
            return;
        // Parse into a scratch config and commit only on full success, so a
        // throwing field cannot leave a partially-loaded, unnormalized
        // config active for the session.
        Config parsed;
        Config& c = parsed;
        ReadBool(j, "useGameName", c.useGameName);
        ReadBool(j, "addTimestamp", c.addTimestamp);
        ReadBool(j, "uniqueFileNames", c.uniqueFileNames);
        ReadBool(j, "copyToClipboard", c.copyToClipboard);
        ReadBool(j, "openFolderAfterSave", c.openFolderAfterSave);
        ReadString(j, "customFileName", c.customFileName);
        ReadString(j, "outputSubfolder", c.outputSubfolder);
        ReadString(j, "outputFormat", c.outputFormat);
        ReadBool(j, "resume", c.resume);

        ReadBool(j, "skipSaveInstance", c.skipSaveInstance);
        ReadBool(j, "decompileScripts", c.decompileScripts);
        ReadInt(j, "decompileLimit", c.decompileLimit);
        ReadString(j, "decompilerFlags", c.decompilerFlags);
        ReadBool(j, "savePlayers", c.savePlayers);
        ReadBool(j, "savePlayerCharacters", c.savePlayerCharacters);
        ReadBool(j, "saveNilInstances", c.saveNilInstances);
        ReadBool(j, "ignoreArchivable", c.ignoreArchivable);
        ReadBool(j, "noscripts", c.noscripts);

        ReadBool(j, "skipDerivedProps", c.skipDerivedProps);
        ReadBool(j, "skipPartNoise", c.skipPartNoise);
        ReadBool(j, "skipLegacyNoise", c.skipLegacyNoise);
        ReadBool(j, "skipUiNoise", c.skipUiNoise);
        ReadBool(j, "skipVisualExtras", c.skipVisualExtras);
        ReadString(j, "ignoreNames", c.ignoreNames);
        ReadString(j, "ignoreClasses", c.ignoreClasses);
        ReadString(j, "skipProperties", c.skipProperties);

        ReadInt(j, "chunkStartMs", c.chunkStartMs);
        ReadInt(j, "chunkStepMs", c.chunkStepMs);
        ReadInt(j, "chunkMaxMs", c.chunkMaxMs);
        ReadInt(j, "instanceTimeoutMs", c.instanceTimeoutMs);
        ReadBool(j, "showProgressWindow", c.showProgressWindow);
        Normalize(c);
        g_config = std::move(parsed);
    }
    catch (...)
    {
    }
}

inline void SaveLocked(const std::filesystem::path& path)
{
    if (path.empty())
        return;
    try
    {
        const Config& c = g_config;
        nlohmann::json j;
        j["useGameName"] = c.useGameName;
        j["addTimestamp"] = c.addTimestamp;
        j["uniqueFileNames"] = c.uniqueFileNames;
        j["copyToClipboard"] = c.copyToClipboard;
        j["openFolderAfterSave"] = c.openFolderAfterSave;
        j["customFileName"] = c.customFileName;
        j["outputSubfolder"] = c.outputSubfolder;
        j["outputFormat"] = c.outputFormat;
        j["resume"] = c.resume;

        j["skipSaveInstance"] = c.skipSaveInstance;
        j["decompileScripts"] = c.decompileScripts;
        j["decompileLimit"] = c.decompileLimit;
        j["decompilerFlags"] = c.decompilerFlags;
        j["savePlayers"] = c.savePlayers;
        j["savePlayerCharacters"] = c.savePlayerCharacters;
        j["saveNilInstances"] = c.saveNilInstances;
        j["ignoreArchivable"] = c.ignoreArchivable;
        j["noscripts"] = c.noscripts;

        j["skipDerivedProps"] = c.skipDerivedProps;
        j["skipPartNoise"] = c.skipPartNoise;
        j["skipLegacyNoise"] = c.skipLegacyNoise;
        j["skipUiNoise"] = c.skipUiNoise;
        j["skipVisualExtras"] = c.skipVisualExtras;
        j["ignoreNames"] = c.ignoreNames;
        j["ignoreClasses"] = c.ignoreClasses;
        j["skipProperties"] = c.skipProperties;

        j["chunkStartMs"] = c.chunkStartMs;
        j["chunkStepMs"] = c.chunkStepMs;
        j["chunkMaxMs"] = c.chunkMaxMs;
        j["instanceTimeoutMs"] = c.instanceTimeoutMs;
        j["showProgressWindow"] = c.showProgressWindow;

        std::error_code ec;
        if (!path.parent_path().empty())
        {
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec)
                return;
        }
        const std::string dumped = j.dump(2);
        const uint64_t sequence = g_saveSequence.fetch_add(1, std::memory_order_relaxed);
        std::filesystem::path tempPath = path;
        tempPath += L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) +
                    L"." + std::to_wstring(sequence);
        bool written = false;
        {
            std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
            if (out)
            {
                out.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
                out.flush();
                if (out)
                {
                    out.close();
                    written = !out.fail();
                }
            }
        }
        if (!written || !MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            std::filesystem::remove(tempPath, ec);
    }
    catch (...)
    {
    }
}
} // namespace Detail

inline Config Get()
{
    std::lock_guard<std::mutex> lock(Detail::g_mutex);
    const std::filesystem::path path = ConfigPath();
    if (!Detail::g_loaded || Detail::g_loadedPath != path)
    {
        Detail::g_config = Defaults();
        if (!path.empty())
            Detail::LoadLocked(path);
        Detail::g_loaded = true;
        Detail::g_loadedPath = path;
    }
    return Detail::g_config;
}

inline void Store(const Config& config)
{
    std::lock_guard<std::mutex> lock(Detail::g_mutex);
    Detail::g_config = config;
    Normalize(Detail::g_config);
    const std::filesystem::path path = ConfigPath();
    Detail::g_loaded = true;
    Detail::g_loadedPath = path;
    Detail::SaveLocked(path);
}

inline void Reset()
{
    Store(Defaults());
}
} // namespace SaveInstanceSettings
