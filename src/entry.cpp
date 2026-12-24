#include "client/env/libs/emu/emu.hpp"
#include "core/autoexec/autoexec.hpp"
#include "core/communication/communication.hpp"
#include "core/diagnostics/crash_handler.hpp"
#include "core/diagnostics/health.hpp"
#include "core/diagnostics/log.hpp"
#include "core/emulator/emu_api.hpp"
#include "core/emulator/emu_bridge.hpp"
#include "core/globals.hpp"
#include "core/instances/instance_manager.hpp"
#include "core/mcp/mcp_server.hpp"
#include "core/module_info.hpp"
#include "core/roblox/offsets/client.hpp"
#include "core/trust/build_identity.hpp"
#include "core/trust/pe_marker.hpp"
#include "core/trust/signature.hpp"
#include "core/updater/updater.hpp"
#include "handler/tp_handler.hpp"
#include "renderer/anti_afk.hpp"
#include "renderer/graphics.hpp"
#include "renderer/ui/ui.hpp"
#include "utils/utils.hpp"

#include <windows.h>

#include <wchar.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <thread>

// /MT static-CRT shim: vcpkg mbedTLS objects were built against the
// dynamic CRT and call setbuf/rand through MSVC import pointers
// (__imp_*). With the static CRT there is no import library providing
// them (linking ucrt.lib instead duplicates the whole static CRT), so
// provide the import-pointer variables ourselves, bound to the static
// CRT functions. Keeps the binary free of MSVCP140/VCRUNTIME140_1
// dependencies (absent on clean Windows 11 installs -> LoadLibrary
// fails at inject time there while working on Win10 with the redist).
extern "C" void (*__imp_setbuf)(std::FILE*, char*) = &std::setbuf;
extern "C" int (*__imp_rand)(void) = &std::rand;

namespace
{
enum class LuauPatchResult : int
{
    Applied = 0,
    AlreadyApplied,
    ModuleMissing,
    UnexpectedOpcode,
    PatchFailed,
};

std::atomic<HMODULE> g_module{nullptr};
std::atomic<bool> g_mainStarted{false};
std::atomic<LuauPatchResult> g_luauPatchResult{LuauPatchResult::ModuleMissing};
} // namespace

bool patch(void* address, const void* bytes, size_t length)
{
    if (!address || !bytes || length == 0)
        return false;

    DWORD old = 0;

    // PAGE_EXECUTE_WRITECOPY (not plain PAGE_WRITECOPY) so the page stays
    // executable while patched: another thread can execute this page at
    // any moment, and a non-exec intermediate state NX-faults it.
    if (!VirtualProtect(address, length, PAGE_EXECUTE_WRITECOPY, &old))
        return false;

    memcpy(address, bytes, length);
    FlushInstructionCache(GetCurrentProcess(), address, length);

    // Best effort: the patch is already live, so a failed restore must not be
    // reported as PatchFailed — it only leaves the page writable.
    DWORD restored = 0;
    VirtualProtect(address, length, old, &restored);
    return true;
}

static bool TryReadModuleByte(const unsigned char* addr, uint8_t& out)
{
    __try
    {
        out = *addr;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static bool ModuleImageRangeValid(const unsigned char* base, size_t offset)
{
    __try
    {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000)
            return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return false;
        return offset < nt->OptionalHeader.SizeOfImage;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

LuauPatchResult LuauLoadDtc()
{
    HMODULE exe = GetModuleHandleA("RobloxPlayerBeta.exe");
    if (!exe)
        return LuauPatchResult::ModuleMissing;

    constexpr size_t kPatchOffset = static_cast<size_t>(ClientOffsets::Security::LuauLoadDtcPatch);
    if (!ModuleImageRangeValid(reinterpret_cast<const unsigned char*>(exe), kPatchOffset))
        return LuauPatchResult::PatchFailed;

    auto* target = reinterpret_cast<unsigned char*>(exe) + kPatchOffset;
    uint8_t original = 0;
    if (!TryReadModuleByte(target, original))
        return LuauPatchResult::PatchFailed;
    if (original == 0xEB)
        return LuauPatchResult::AlreadyApplied;
    // The one-byte patch turns a short conditional jump (0x70..0x7F) into a
    // short unconditional jump and reuses the existing displacement byte.
    if (original < 0x70 || original > 0x7F)
        return LuauPatchResult::UnexpectedOpcode;

    const uint8_t hi[] = {0xEB}; // jmp
    if (!patch(target, hi, sizeof(hi)))
        return LuauPatchResult::PatchFailed;
    return LuauPatchResult::Applied;
}

void MainThread(HMODULE hModule)
try
{
    g_luauPatchResult.store(LuauLoadDtc(), std::memory_order_release);
    LogFile::Init();
    Health::Initialize();
    Health::RegisterComponent("Communication", true, 15000);
    Health::RegisterComponent("Instances", true, 10000);
    Health::RegisterComponent("Scheduler", true, 30000);
    Health::RegisterComponent("MCP", true, 15000);
    Health::RegisterComponent("Signature", false, 0);
    Health::RegisterComponent("Updater", false, 0);
    Health::RegisterComponent("Trust", false, 0);

    BuildIdentity::Initialize();
    PeMarker::Touch();
    const bool watermarkIntact = BuildIdentity::IsIntact();
    Health::SetComponent("Trust", watermarkIntact, BuildIdentity::Details());
    if (!watermarkIntact)
    {
        LOG_ERROR("Module", "Build watermark invariant failed");
        Health::SetState(Health::State::Degraded, "build watermark invariant failed");
    }
    else
    {
        LOGF("Module", "Build identity: %s", BuildIdentity::Details().c_str());
    }
    Health::SetComponent("MCP", true, "disabled");
    Health::SetComponent("Signature", true, "verification pending");
    Health::SetComponent("Updater", true, "update check queued");

    LOGF("Module", "Execution diagnostics build started; pid=%lu", GetCurrentProcessId());
    {
        char loadedDetail[192]{};
        snprintf(loadedDetail, sizeof(loadedDetail), "version=%s client=%s pid=%lu", ModuleInfo::Version,
                 ModuleInfo::SupportedClientVersion, GetCurrentProcessId());
        EventLog::Emit("Loaded", loadedDetail);
    }

    switch (g_luauPatchResult.load(std::memory_order_acquire))
    {
    case LuauPatchResult::Applied:
        LOGF("Module", "LuauLoadDtc patch applied");
        break;
    case LuauPatchResult::AlreadyApplied:
        LOGF("Module", "LuauLoadDtc patch already present");
        break;
    case LuauPatchResult::ModuleMissing:
        LOG_ERROR("Module", "LuauLoadDtc skipped: RobloxPlayerBeta.exe is not loaded");
        break;
    case LuauPatchResult::UnexpectedOpcode:
        LOG_ERROR("Module", "LuauLoadDtc skipped: unexpected opcode at target");
        break;
    case LuauPatchResult::PatchFailed:
        LOG_ERROR("Module", "LuauLoadDtc failed: could not change page protection or write patch");
        break;
    }

    // STEALTH: Use generic Roblox-looking path instead of branded executor name
    // Anti-cheat fingerprints executors by scanning for unique workspace folder patterns.
    // This path blends with normal Roblox version directories.
    std::filesystem::path aurionRoot;
    wchar_t modulePath[MAX_PATH] = {};
    const DWORD moduleLen = GetModuleFileNameW(hModule, modulePath, MAX_PATH);
    if (moduleLen > 0 && moduleLen < MAX_PATH)
    {
        // Only trust the module-relative root when the DLL actually sits in
        // a Versions\<version> folder; anywhere else (Downloads, Desktop)
        // would silently root data in the wrong place.
        const std::filesystem::path moduleDir = std::filesystem::path(modulePath).parent_path();
        const std::filesystem::path parentDir = moduleDir.parent_path();
        if (!parentDir.empty() && _wcsicmp(parentDir.filename().c_str(), L"Versions") == 0)
            aurionRoot = parentDir / L"RobloxStudioBetadata"; // Generic system-looking name
    }
    if (aurionRoot.empty())
    {
        char localAppData[MAX_PATH] = {};
        if (GetEnvironmentVariableA("LOCALAPPDATA", localAppData, MAX_PATH) && localAppData[0] != '\0')
            aurionRoot = std::filesystem::path(localAppData) / "Roblox" / "Versions" / "RobloxStudioBetadata";
        else
            aurionRoot = std::filesystem::path("RobloxStudioBetadata");
    }
    Shared::workspace_folder = aurionRoot / "Workspace";
    Shared::scripts_folder = aurionRoot / "Scripts";

    {
        std::error_code ec;
        std::filesystem::create_directories(Shared::workspace_folder, ec);
        if (ec)
            LOG_ERROR("Module", "Failed to create Workspace folder %s: %s", Shared::workspace_folder.string().c_str(),
                      ec.message().c_str());
        ec.clear();
        std::filesystem::create_directories(Shared::scripts_folder, ec);
        if (ec)
            LOG_ERROR("Module", "Failed to create Scripts folder %s: %s", Shared::scripts_folder.string().c_str(),
                      ec.message().c_str());
    }
    AutoExec::Initialize();
    Health::SetComponent("AutoExec", true, "watcher ready");

    Communication::Initialize();
    Instances::Initialize();

    TpHandler::Initialize();
    Health::SetComponent("Scheduler", true, "teleport handler started");

    module::core::graphics::graphics->initialize();
    Health::SetComponent("Graphics", module::core::graphics::graphics->is_initialized,
                         module::core::graphics::graphics->is_initialized ? "initialized" : "swapchain not ready");
    Mcp::Initialize();
    Signature::StartBackgroundVerify();
    Updater::StartBackgroundCheck();
    module::core::graphics::ui::c_ui::queue_toast("Aurion V1", "Welcome to Aurion V1");
}
catch (const std::exception& e)
{
    LOG_ERROR("Module", "Main thread failed: %s", e.what());
    Health::SetState(Health::State::Failed, e.what());
}
catch (...)
{
    LOG_ERROR("Module", "Main thread failed with an unknown exception");
    Health::SetState(Health::State::Failed, "unknown exception");
}

// Called by the emulator (see Aurion::emu_api::ATTACH_EXPORT) on its loader
// thread right after LoadLibraryW. Attach stores the table, then the module
// thread starts, so the table is in place before the first environment build.
extern "C" __declspec(dllexport) void Aurion_emu_attach(const Aurion::emu_api::Api* api)
{
    EmuBridge::Attach(api);

    HMODULE module = g_module.load(std::memory_order_acquire);
    if (!module)
        return;
    if (!g_mainStarted.exchange(true, std::memory_order_acq_rel))
    {
        try
        {
            std::thread(MainThread, module).detach();
        }
        catch (const std::exception& e)
        {
            g_mainStarted.store(false, std::memory_order_release);
            LOG_ERROR("Module", "Failed to start main thread: %s", e.what());
        }
        catch (...)
        {
            g_mainStarted.store(false, std::memory_order_release);
            LOG_ERROR("Module", "Failed to start main thread");
        }
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
    if (ul_reason_for_call == DLL_PROCESS_ATTACH)
    {
        g_module.store(hModule, std::memory_order_release);
        DisableThreadLibraryCalls(hModule);

#ifdef _DEBUG
        CrashHandler::Initialize();
#endif
    }
    else if (ul_reason_for_call == DLL_PROCESS_DETACH)
    {
        // Signal the long-running loops to wind down. Threads stay detached
        // (joining under the loader lock can deadlock); each loop, including
        // the MCP watcher/listener and the signature/updater workers, checks
        // this flag and exits on its own.
        Shared::ModuleUnloading.store(true, std::memory_order_release);
        // Signal only: joining a worker that may be inside LOGF/CRT while the
        // loader lock is held can deadlock process shutdown. Mcp::Shutdown()
        // exists for callers outside the loader lock.
        antiafk::RequestStop();
    }

    return TRUE;
}
