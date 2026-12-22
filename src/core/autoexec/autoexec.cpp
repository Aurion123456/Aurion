#include "core/autoexec/autoexec.hpp"

#include "core/diagnostics/log.hpp"
#include "core/features/feature_gates.hpp"
#include "core/globals.hpp"
#include "core/module_info.hpp"
#include "core/scheduler/scheduler.hpp"
#include "renderer/ui/ui.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace
{
constexpr size_t kMaxScriptBytes = 8 * 1024 * 1024;
constexpr size_t kMaxCollectedScripts = 512;
constexpr size_t kMaxAutoExecPerRun = 256;

std::atomic<uint64_t> g_SaveTempSequence{0};

bool IsScriptExtension(const std::string& extLower)
{
    return extLower == ".txt" || extLower == ".lua" || extLower == ".luau";
}

bool IsScriptFile(const std::filesystem::path& Path)
{
    std::string Extension = Path.extension().string();
    std::transform(Extension.begin(), Extension.end(), Extension.begin(),
                   [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
    return IsScriptExtension(Extension);
}

bool IsDisabledScriptFile(const std::filesystem::path& Path)
{
    std::string Extension = Path.extension().string();
    std::transform(Extension.begin(), Extension.end(), Extension.begin(),
                   [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
    if (Extension != ".disabled")
        return false;
    return IsScriptFile(Path.stem());
}

std::filesystem::path Utf8ToPath(const std::string& utf8)
{
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

void CollectScriptsInDir(const std::filesystem::path& dir, std::vector<std::filesystem::path>& out)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec) || ec)
        return;

    std::vector<std::filesystem::path> local;
    for (std::filesystem::directory_iterator It(dir, std::filesystem::directory_options::skip_permission_denied, ec),
         End;
         !ec && It != End; It.increment(ec))
    {
        std::error_code entryError;
        if (!It->is_regular_file(entryError) || entryError)
            continue;
        if (IsScriptFile(It->path()))
        {
            if (local.size() < kMaxCollectedScripts)
                local.push_back(It->path());
        }
    }
    std::sort(local.begin(), local.end(), [](const std::filesystem::path& A, const std::filesystem::path& B)
              { return A.filename().native() < B.filename().native(); });
    out.insert(out.end(), local.begin(), local.end());
}

bool ReadScriptFile(const std::filesystem::path& Path, std::string& OutSource)
{
    std::error_code sizeError;
    const uintmax_t FileSize = std::filesystem::file_size(Path, sizeError);
    if (sizeError || FileSize > kMaxScriptBytes)
        return false;

    std::ifstream File(Path, std::ios::binary);
    if (!File)
        return false;

    OutSource.clear();
    OutSource.reserve(static_cast<size_t>(FileSize));
    char Buffer[16384];
    while (File)
    {
        File.read(Buffer, sizeof(Buffer));
        const std::streamsize Count = File.gcount();
        if (Count > 0)
        {
            if (OutSource.size() + static_cast<size_t>(Count) > kMaxScriptBytes)
                return false;
            OutSource.append(Buffer, static_cast<size_t>(Count));
        }
    }
    if (!File.eof() || File.bad())
        return false;

    // Notepad and other Windows editors may save UTF-8 with a BOM; the Luau
    // lexer would treat it as part of the first token.
    if (OutSource.size() >= 3 && static_cast<unsigned char>(OutSource[0]) == 0xEF &&
        static_cast<unsigned char>(OutSource[1]) == 0xBB && static_cast<unsigned char>(OutSource[2]) == 0xBF)
        OutSource.erase(0, 3);

    return !OutSource.empty();
}

bool IsPathInsideDirectory(const std::filesystem::path& Root, const std::filesystem::path& Candidate)
{
    std::error_code ec;
    const std::filesystem::path CanonicalRoot = std::filesystem::weakly_canonical(Root, ec);
    if (ec || CanonicalRoot.empty())
        return false;
    const std::filesystem::path CanonicalCandidate = std::filesystem::weakly_canonical(Candidate, ec);
    if (ec || CanonicalCandidate.empty())
        return false;
    const std::filesystem::path Relative = std::filesystem::relative(CanonicalCandidate, CanonicalRoot, ec);
    if (ec || Relative.empty() || Relative.is_absolute() || Relative.has_root_name())
        return false;
    for (const auto& Part : Relative)
    {
        if (Part == L".." || Part == L".")
            return false;
    }
    return true;
}

bool IsReservedWindowsName(const std::string& name)
{
    size_t dot = name.find('.');
    std::string stem = (dot == std::string::npos) ? name : name.substr(0, dot);
    while (!stem.empty() && stem.back() == ' ')
        stem.pop_back();
    std::transform(stem.begin(), stem.end(), stem.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL")
        return true;
    if (stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) && stem[3] >= '1' && stem[3] <= '9')
        return true;
    return false;
}

std::string PathToUtf8(const std::filesystem::path& Path)
{
    const std::u8string Utf8 = Path.u8string();
    return std::string(reinterpret_cast<const char*>(Utf8.data()), Utf8.size());
}

std::string FileNameForLog(const std::filesystem::path& Path)
{
    return PathToUtf8(Path.filename());
}
} // namespace

void AutoExec::Initialize()
{
    if (Shared::workspace_folder.empty())
        return;

    // The autoexec folder lives next to the workspace folder, e.g.
    // %APPDATA%\Aurion\autoexec beside %APPDATA%\Aurion\workspace.
    Shared::autoexecute_folder = Shared::workspace_folder.parent_path() / ModuleInfo::AutoExecSubdir;

    std::error_code Ec;
    std::filesystem::create_directories(Shared::autoexecute_folder, Ec);
    if (Ec)
    {
        LOG_ERROR("AutoExec", "Failed to create %s: %s", PathToUtf8(Shared::autoexecute_folder).c_str(),
                  Ec.message().c_str());
        return;
    }

    LOGF("AutoExec", "Watching %s for .txt/.lua/.luau scripts", PathToUtf8(Shared::autoexecute_folder).c_str());
}

std::size_t AutoExec::RunForCurrentGame(uint64_t placeId)
{
    if (Shared::autoexecute_folder.empty() || !FeatureGates::AutoExecEnabled())
        return 0;

    try
    {
        std::error_code Ec;
        if (!std::filesystem::is_directory(Shared::autoexecute_folder, Ec))
        {
            std::filesystem::create_directories(Shared::autoexecute_folder, Ec);
            return 0;
        }

        std::vector<std::filesystem::path> Scripts;
        CollectScriptsInDir(Shared::autoexecute_folder, Scripts);
        if (placeId != 0)
            CollectScriptsInDir(Shared::autoexecute_folder / std::to_string(placeId), Scripts);

        std::size_t Queued = 0;
        for (const std::filesystem::path& ScriptPath : Scripts)
        {
            if (Queued >= kMaxAutoExecPerRun)
            {
                LOG_WARN("AutoExec", "Stopping after %zu scripts (too many auto-exec files)", Queued);
                break;
            }
            std::string Source;
            if (!ReadScriptFile(ScriptPath, Source))
            {
                LOG_WARN("AutoExec", "Skipping unreadable or empty script: %s", FileNameForLog(ScriptPath).c_str());
                continue;
            }

            task_scheduler::RequestExecutionSync(std::move(Source));
            ++Queued;
            LOGF("AutoExec", "Queued %s", FileNameForLog(ScriptPath).c_str());
        }

        if (Queued > 0)
        {
            LOGF("AutoExec", "Queued %zu auto-exec script(s) for this game (placeId=%llu)", Queued,
                 static_cast<unsigned long long>(placeId));
            module::core::graphics::ui::c_ui::queue_toast_typed(
                "AutoExec", std::to_string(Queued) + (Queued == 1 ? " script queued" : " scripts queued"),
                module::core::graphics::ui::c_ui::ToastType::Success);
        }

        return Queued;
    }
    catch (const std::exception& Exception)
    {
        LOG_ERROR("AutoExec", "Auto-exec failed: %s", Exception.what());
        return 0;
    }
}

std::vector<AutoExec::ScriptEntry> AutoExec::ListScripts(uint64_t currentPlaceId)
{
    std::vector<ScriptEntry> result;
    if (Shared::autoexecute_folder.empty())
        return result;

    try
    {
        auto scanDir = [&](const std::filesystem::path& dir, uint64_t pid)
        {
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec) || ec)
                return;

            std::vector<ScriptEntry> local;
            for (std::filesystem::directory_iterator
                     It(dir, std::filesystem::directory_options::skip_permission_denied, ec),
                 End;
                 !ec && It != End; It.increment(ec))
            {
                std::error_code entryErr;
                if (!It->is_regular_file(entryErr) || entryErr)
                    continue;
                const auto& p = It->path();
                if (IsScriptFile(p))
                {
                    local.push_back({FileNameForLog(p), PathToUtf8(p), pid, true});
                }
                else if (IsDisabledScriptFile(p))
                {
                    local.push_back({FileNameForLog(p.stem()), PathToUtf8(p), pid, false});
                }
            }
            std::sort(local.begin(), local.end(),
                      [](const ScriptEntry& a, const ScriptEntry& b) { return a.name < b.name; });
            result.insert(result.end(), local.begin(), local.end());
        };

        scanDir(Shared::autoexecute_folder, 0);
        if (currentPlaceId != 0)
            scanDir(Shared::autoexecute_folder / std::to_string(currentPlaceId), currentPlaceId);
    }
    catch (const std::exception& Exception)
    {
        LOG_ERROR("AutoExec", "Listing scripts failed: %s", Exception.what());
    }
    catch (...)
    {
        LOG_ERROR("AutoExec", "Listing scripts failed");
    }
    return result;
}

bool AutoExec::SetScriptEnabled(const std::string& fullPath, bool enabled)
{
    if (fullPath.empty() || Shared::autoexecute_folder.empty())
        return false;
    try
    {
        std::filesystem::path src = Utf8ToPath(fullPath);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(src, ec) || ec)
            return false;
        if (!IsScriptFile(src) && !IsDisabledScriptFile(src))
            return false;
        if (!IsPathInsideDirectory(Shared::autoexecute_folder, src))
            return false;

        std::filesystem::path dst = src;
        if (enabled)
        {
            if (!IsDisabledScriptFile(src))
                return true;
            dst = src.parent_path() / src.stem();
        }
        else
        {
            if (IsDisabledScriptFile(src))
                return true;
            dst = src;
            dst += ".disabled";
        }
        if (dst == src)
            return false;
        // Non-replacing move: fails atomically if dst appeared after the
        // IsPathInsideDirectory check, so a racing file is never overwritten.
        if (!MoveFileExW(src.c_str(), dst.c_str(), 0))
            return false;
        return true;
    }
    catch (const std::exception& Exception)
    {
        LOG_ERROR("AutoExec", "Renaming script failed: %s", Exception.what());
        return false;
    }
    catch (...)
    {
        LOG_ERROR("AutoExec", "Renaming script failed");
        return false;
    }
}

bool AutoExec::SaveScript(const std::string& name, const std::string& content, uint64_t placeId)
{
    if (Shared::autoexecute_folder.empty() || name.empty() || content.size() > kMaxScriptBytes)
        return false;

    std::filesystem::path tempPath;
    std::error_code ec;
    try
    {
        std::string safeName;
        safeName.reserve(name.size());
        for (unsigned char c : name)
        {
            if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
                c == '|' || c < 0x20 || c == 0x7F)
                safeName.push_back('_');
            else
                safeName.push_back(static_cast<char>(c));
        }
        while (!safeName.empty() && (safeName.back() == ' ' || safeName.back() == '.'))
            safeName.pop_back();
        while (!safeName.empty() && (safeName.front() == ' ' || safeName.front() == '.'))
            safeName.erase(safeName.begin());
        if (safeName.empty())
            safeName = "script.lua";
        if (safeName.size() > 200)
        {
            size_t cut = 200;
            // Never cut inside a multi-byte UTF-8 sequence: back up to the
            // sequence lead byte and drop the whole character.
            while (cut > 0 && (static_cast<unsigned char>(safeName[cut]) & 0xC0) == 0x80)
                --cut;
            safeName.resize(cut);
            while (!safeName.empty() && (safeName.back() == ' ' || safeName.back() == '.'))
                safeName.pop_back();
            if (safeName.empty())
                safeName = "script.lua";
        }
        if (IsReservedWindowsName(safeName))
            safeName.insert(0, "_");

        std::filesystem::path targetDir =
            (placeId != 0) ? (Shared::autoexecute_folder / std::to_string(placeId)) : Shared::autoexecute_folder;
        std::filesystem::create_directories(targetDir, ec);
        if (ec)
            return false;

        std::filesystem::path filePath = targetDir / Utf8ToPath(safeName);
        if (!IsScriptFile(filePath))
            filePath += ".lua";
        if (!IsPathInsideDirectory(targetDir, filePath) || filePath.filename().empty())
            return false;

        tempPath = filePath;
        const uint64_t sequence = g_SaveTempSequence.fetch_add(1, std::memory_order_relaxed);
        tempPath += L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) +
                    L"." + std::to_wstring(sequence);
        {
            std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
            if (!out)
            {
                tempPath.clear();
                return false;
            }
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
            out.flush();
            if (!out)
            {
                out.close();
                std::filesystem::remove(tempPath, ec);
                tempPath.clear();
                return false;
            }
            out.close();
            if (out.fail())
            {
                std::filesystem::remove(tempPath, ec);
                tempPath.clear();
                return false;
            }
        }
        if (!MoveFileExW(tempPath.c_str(), filePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            std::filesystem::remove(tempPath, ec);
            return false;
        }
        return true;
    }
    catch (const std::exception& Exception)
    {
        if (!tempPath.empty())
            std::filesystem::remove(tempPath, ec);
        LOG_ERROR("AutoExec", "Saving script failed: %s", Exception.what());
        return false;
    }
    catch (...)
    {
        if (!tempPath.empty())
            std::filesystem::remove(tempPath, ec);
        LOG_ERROR("AutoExec", "Saving script failed");
        return false;
    }
}

bool AutoExec::ReadScript(const std::string& fullPath, std::string& outSource)
{
    if (fullPath.empty())
        return false;
    try
    {
        return ReadScriptFile(Utf8ToPath(fullPath), outSource);
    }
    catch (const std::exception& Exception)
    {
        LOG_ERROR("AutoExec", "Reading script failed: %s", Exception.what());
        return false;
    }
    catch (...)
    {
        LOG_ERROR("AutoExec", "Reading script failed");
        return false;
    }
}
