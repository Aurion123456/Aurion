// EmuTest: standalone emulator-host test for Module.dll.
//
// Plays the role of the RobloxPlayerBeta emulator side of the emu ABI
// (src/core/emulator/emu_api.hpp): loads Module.dll, hands it a static
// Api table through the Aurion_emu_attach export, exercises every
// callback (flags, seed, console, module_status, status snapshot) and
// prints the emulator status report. All counters in the report are
// measured from the callbacks actually invoked during the test.
//
// Usage: EmuTest.exe [path-to-Module.dll]
//   default: Module.dll beside this exe.

#include "core/emulator/emu_api.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{

using Aurion::emu_api::Api;
using Aurion::emu_api::Effect;
using Aurion::emu_api::FlagInfo;

struct Counters
{
    std::atomic<long long> total{0};
    std::atomic<long long> dbg{0};
    std::atomic<long long> mod{0};
    std::atomic<long long> timeProbes{0};
    std::atomic<long long> hwid{0};
    std::atomic<long long> svcHits{0};
    std::atomic<long long> rejections{0};
};

Counters g_counters;
std::atomic<bool> g_moduleLoaded{false};
std::atomic<bool> g_attached{false};
std::atomic<bool> g_crashed{false};
std::atomic<unsigned> g_crashCode{0};

uint32_t g_seed = 0;
bool g_seedProfiled = false;
int g_consoleState = 1;
std::string g_configName = "default";
std::chrono::steady_clock::time_point g_start;

FlagInfo kFlags[] = {
    {"debug_log", 0x0001, Effect::Live, "verbose emulator logging"},
    {"rotate_hwid", 0x0004, Effect::NextAttach, "new HWID seed per boot profile"},
    {"tls", 0x0010, Effect::Live, "TLS identity spoofing"},
    {"violation", 0x0040, Effect::Live, "violation reporting"},
    {"stealth", 0x0080, Effect::Live, "PE header / LDR hiding"},
};
std::unordered_map<std::string, int> g_flagValues;

const FlagInfo* find_flag(const char* name)
{
    for (const FlagInfo& flag : kFlags)
    {
        if (std::strcmp(flag.name, name) == 0)
            return &flag;
    }
    return nullptr;
}

uint32_t fnv1a(const char* s, size_t len)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i)
    {
        h ^= static_cast<unsigned char>(s[i]);
        h *= 16777619u;
    }
    return h;
}

int emu_flag_get(const char* name)
{
    g_counters.total.fetch_add(1, std::memory_order_relaxed);
    g_counters.mod.fetch_add(1, std::memory_order_relaxed);
    g_counters.svcHits.fetch_add(1, std::memory_order_relaxed);
    auto it = g_flagValues.find(name);
    if (it == g_flagValues.end())
    {
        g_counters.rejections.fetch_add(1, std::memory_order_relaxed);
        return -1;
    }
    return it->second;
}

int emu_flag_set(const char* name, int value)
{
    g_counters.total.fetch_add(1, std::memory_order_relaxed);
    g_counters.mod.fetch_add(1, std::memory_order_relaxed);
    g_counters.svcHits.fetch_add(1, std::memory_order_relaxed);
    const FlagInfo* flag = find_flag(name);
    if (!flag)
    {
        g_counters.rejections.fetch_add(1, std::memory_order_relaxed);
        return Aurion::emu_api::FLAG_UNKNOWN;
    }
    g_flagValues[name] = value != 0 ? 1 : 0;
    return flag->effect == Effect::NextAttach ? Aurion::emu_api::FLAG_NEXT_ATTACH
                                              : Aurion::emu_api::FLAG_LIVE;
}

uint32_t emu_seed()
{
    g_counters.total.fetch_add(1, std::memory_order_relaxed);
    g_counters.hwid.fetch_add(1, std::memory_order_relaxed);
    return g_seed;
}

int emu_seed_set(const char* profile)
{
    g_counters.total.fetch_add(1, std::memory_order_relaxed);
    g_counters.hwid.fetch_add(1, std::memory_order_relaxed);
    if (!profile)
        return -1;
    const size_t len = std::strlen(profile);
    if (len == 0 || len > 255)
        return -1;
    g_seed = fnv1a(profile, len);
    g_seedProfiled = true;
    return 1;
}

int emu_console(int open)
{
    g_counters.total.fetch_add(1, std::memory_order_relaxed);
    g_counters.dbg.fetch_add(1, std::memory_order_relaxed);
    if (open == 1)
        g_consoleState = 1;
    else if (open == 0)
        g_consoleState = 0;
    return g_consoleState;
}

const char* emu_module_status()
{
    return g_attached.load(std::memory_order_acquire) ? "loaded" : "not_attached";
}

std::string flag_word(const char* name)
{
    auto it = g_flagValues.find(name);
    return (it != g_flagValues.end() && it->second != 0) ? "on" : "off";
}

int emu_status(char* out, uint32_t cap)
{
    g_counters.total.fetch_add(1, std::memory_order_relaxed);
    g_counters.timeProbes.fetch_add(1, std::memory_order_relaxed);
    if (!out || cap == 0)
        return -1;

    const bool loaded = g_moduleLoaded.load(std::memory_order_acquire);
    const bool attached = g_attached.load(std::memory_order_acquire);
    const bool ok = loaded && attached && !g_crashed.load(std::memory_order_acquire);

    char timeBuf[32]{};
    {
        const std::time_t t = std::time(nullptr);
        std::tm tmv{};
        localtime_s(&tmv, &t);
        std::snprintf(timeBuf, sizeof(timeBuf), "%04d-%02d-%02d %02d:%02d:%02d", tmv.tm_year + 1900,
                      tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    }

    const long long bootMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - g_start)
                                 .count();

    uint32_t mask = 0;
    for (const FlagInfo& flag : kFlags)
    {
        auto it = g_flagValues.find(flag.name);
        if (it != g_flagValues.end() && it->second != 0)
            mask |= flag.mask;
    }

    char buf[2048]{};
    const int n = std::snprintf(
        buf, sizeof(buf),
        "RobloxPlayerBeta Emulator Status\n"
        "================================\n"
        "Time     : %s\n"
        "Status   : %s (code=0x%08X) - %s\n"
        "Build    : %s\n"
        "PID      : %lu\n"
        "BootTime : %lld ms\n"
        "Config   : emu.ini=%s debug_log=%s rotate_hwid=%s tls=%s violation=%s stealth=%s\n"
        "HWIDSeed : 0x%08X (%s)\n"
        "Module   : module.dll (%s, err=%u)\n"
        "Checker  : stat=%s heat=0 susp=%lld conf=0 svc_hits=%lld (mask=0x%X)\n"
        "Luau     : ctx=%s req_bypass=0 mode=0x0 ping_mask=0x0 flags=[0x00000000, 0x00000000] fixes=0\n"
        "Probes   : total=%lld self=0 dbg=%lld mem=0 mod=%lld thr=0 time=%lld hwid=%lld\n",
        timeBuf, ok ? "OK" : "FAIL", ok ? 0u : g_crashCode.load(std::memory_order_acquire),
        ok ? "module loaded" : (g_crashed.load(std::memory_order_acquire) ? "module crashed on load" : "module not loaded"),
        "EmuTest/1.0 (ABI v1)", static_cast<unsigned long>(GetCurrentProcessId()), bootMs,
        g_configName.c_str(), flag_word("debug_log").c_str(), flag_word("rotate_hwid").c_str(),
        flag_word("tls").c_str(), flag_word("violation").c_str(), flag_word("stealth").c_str(), g_seed,
        g_seedProfiled ? "profile" : "random", loaded ? "loaded" : "not_found",
        loaded ? 0u : g_crashCode.load(std::memory_order_acquire), ok ? "CLEAN" : "FAIL",
        g_counters.rejections.load(std::memory_order_relaxed),
        g_counters.svcHits.load(std::memory_order_relaxed), mask, attached ? "active" : "none",
        g_counters.total.load(std::memory_order_relaxed), g_counters.dbg.load(std::memory_order_relaxed),
        g_counters.mod.load(std::memory_order_relaxed), g_counters.timeProbes.load(std::memory_order_relaxed),
        g_counters.hwid.load(std::memory_order_relaxed));

    if (n < 0 || static_cast<uint32_t>(n) >= cap)
        return -1;
    std::memcpy(out, buf, static_cast<size_t>(n) + 1);
    return n;
}

Api g_api{};

std::wstring exe_dir()
{
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dir(path, len);
    const size_t slash = dir.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring(L".") : dir.substr(0, slash);
}

void parse_emu_ini(const std::wstring& dir)
{
    const std::wstring path = dir + L"\\emu.ini";
    std::ifstream in(path);
    if (!in)
        return;
    g_configName = "emu.ini";
    std::string line;
    while (std::getline(in, line))
    {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        auto trim = [](std::string& s) {
            const size_t b = s.find_first_not_of(" \t\r\n");
            const size_t e = s.find_last_not_of(" \t\r\n");
            s = (b == std::string::npos) ? std::string() : s.substr(b, e - b + 1);
        };
        std::string k = key, v = val;
        trim(k);
        trim(v);
        for (char& c : v)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (find_flag(k.c_str()))
            g_flagValues[k] = (v == "on" || v == "true" || v == "1") ? 1 : 0;
    }
}

// SEH-isolated wrappers: Module.dll's DllMain assumes a Roblox process;
// loading it in this test host must never take the report down with it.
HMODULE LoadModuleSeq(const wchar_t* path, DWORD& errOut)
{
    __try
    {
        HMODULE h = LoadLibraryW(path);
        errOut = h ? ERROR_SUCCESS : GetLastError();
        return h;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        g_crashed.store(true, std::memory_order_release);
        g_crashCode.store(GetExceptionCode(), std::memory_order_release);
        errOut = GetLastError();
        return nullptr;
    }
}

bool CallAttachSeq(const Aurion::emu_api::AttachFn fn, const Api* api)
{
    __try
    {
        fn(api);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        g_crashed.store(true, std::memory_order_release);
        g_crashCode.store(GetExceptionCode(), std::memory_order_release);
        return false;
    }
}

// On LoadLibrary err=126, name the imported DLLs that are not present in
// System32 or next to Module.dll, so a locked-down Windows install can be
// diagnosed from the report alone.
void ReportMissingImports(const std::wstring& dllPath)
{
    HANDLE file = CreateFileW(dllPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart <= 0x40 || fileSize.QuadPart > 256ll * 1024 * 1024)
    {
        CloseHandle(file);
        return;
    }
    std::vector<uint8_t> data(static_cast<size_t>(fileSize.QuadPart));
    DWORD read = 0;
    const bool readOk = ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) != 0 &&
                        read == static_cast<DWORD>(data.size());
    CloseHandle(file);
    if (!readOk || data[0] != 'M' || data[1] != 'Z')
        return;

    auto rd16 = [&data](size_t off, uint16_t& v) {
        if (off > data.size() || data.size() - off < sizeof(v))
            return false;
        std::memcpy(&v, data.data() + off, sizeof(v));
        return true;
    };
    auto rd32 = [&data](size_t off, uint32_t& v) {
        if (off > data.size() || data.size() - off < sizeof(v))
            return false;
        std::memcpy(&v, data.data() + off, sizeof(v));
        return true;
    };
    uint32_t pe = 0, signature = 0;
    uint16_t machine = 0, sections = 0, optSize = 0;
    if (!rd32(0x3C, pe) || !rd32(pe, signature) || signature != 0x4550) // PE\0\0
        return;
    const size_t peOff = pe;
    if (!rd16(peOff + 4, machine) || machine != 0x8664 || !rd16(peOff + 6, sections) || sections == 0 || sections > 96 ||
        !rd16(peOff + 20, optSize) || optSize < 120)
        return;
    const size_t opt = peOff + 24;
    uint16_t magic = 0;
    uint32_t importRva = 0, importSize = 0;
    if (!rd16(opt, magic) || magic != 0x20B || !rd32(opt + 120, importRva) || !rd32(opt + 124, importSize) ||
        importRva == 0 || importSize == 0)
        return;
    const size_t sectionTable = opt + optSize;
    struct Section
    {
        uint32_t virtualSize, virtualAddress, rawSize, rawPointer;
    };
    std::vector<Section> table;
    for (uint16_t i = 0; i < sections; ++i)
    {
        const size_t entry = sectionTable + static_cast<size_t>(i) * 40;
        Section s{};
        if (!rd32(entry + 8, s.virtualSize) || !rd32(entry + 12, s.virtualAddress) || !rd32(entry + 16, s.rawSize) ||
            !rd32(entry + 20, s.rawPointer))
            return;
        table.push_back(s);
    }
    auto rvaToOffset = [&data, &table](uint32_t rva, size_t& out) {
        for (const Section& s : table)
        {
            const uint64_t span = s.virtualSize > s.rawSize ? s.virtualSize : s.rawSize;
            if (rva < s.virtualAddress || static_cast<uint64_t>(rva) >= s.virtualAddress + span)
                continue;
            const uint64_t delta = static_cast<uint64_t>(rva) - s.virtualAddress;
            if (delta >= s.rawSize)
                return false;
            const uint64_t off = static_cast<uint64_t>(s.rawPointer) + delta;
            if (off >= data.size())
                return false;
            out = static_cast<size_t>(off);
            return true;
        }
        return false;
    };

    wchar_t sysDir[MAX_PATH]{};
    const UINT sysLen = GetSystemDirectoryW(sysDir, MAX_PATH);
    const std::wstring systemPath(sysDir, sysLen);
    const size_t slash = dllPath.find_last_of(L"\\/");
    const std::wstring dllDir = slash == std::wstring::npos ? std::wstring() : dllPath.substr(0, slash);
    auto existsIn = [](const std::wstring& dir, const std::wstring& name) {
        return !dir.empty() && GetFileAttributesW((dir + L"\\" + name).c_str()) != INVALID_FILE_ATTRIBUTES;
    };

    for (uint32_t i = 0; i < 128; ++i)
    {
        size_t desc = 0;
        if (!rvaToOffset(importRva + i * 20, desc) || data.size() - desc < 20)
            return;
        uint32_t nameRva = 0, firstThunk = 0, origFirstThunk = 0;
        if (!rd32(desc, origFirstThunk) || !rd32(desc + 12, nameRva) || !rd32(desc + 16, firstThunk))
            return;
        if (nameRva == 0 && firstThunk == 0 && origFirstThunk == 0)
            break;
        if (nameRva == 0)
            continue;
        size_t nameOff = 0;
        if (!rvaToOffset(nameRva, nameOff))
            continue;
        std::string name;
        while (nameOff < data.size() && name.size() < 260 && data[nameOff] != 0)
            name.push_back(static_cast<char>(data[nameOff++]));
        if (name.empty())
            continue;
        const std::wstring wideName(name.begin(), name.end());
        if (!existsIn(systemPath, wideName) && !existsIn(dllDir, wideName))
            std::printf("[EmuTest] Missing import: %s\n", name.c_str());
    }
}

} // namespace

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    g_start = std::chrono::steady_clock::now();

    g_flagValues = {{"debug_log", 0}, {"rotate_hwid", 1}, {"tls", 1}, {"violation", 1}, {"stealth", 1}};
    parse_emu_ini(exe_dir());

    {
        unsigned char bytes[4]{};
        if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0)
            std::memcpy(&g_seed, bytes, sizeof(g_seed));
        else
            g_seed = fnv1a("emu-test", 8) ^ GetCurrentProcessId();
        if (g_seed == 0)
            g_seed = 1;
    }

    bool waitOnExit = true;
    std::wstring modulePath;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--no-pause")
        {
            waitOnExit = false;
            continue;
        }
        if (arg == "--pause")
        {
            waitOnExit = true;
            continue;
        }
        if (modulePath.empty())
            modulePath.assign(arg.begin(), arg.end());
    }
    if (modulePath.empty())
    {
        modulePath = exe_dir() + L"\\Module.dll";
        if (GetFileAttributesW(modulePath.c_str()) == INVALID_FILE_ATTRIBUTES)
            modulePath = exe_dir() + L"\\module.dll";
    }
    // Only pause on a real interactive console: a redirected/piped/NUL stdin
    // has no keypress to wait for and must never hang an automated run.
    DWORD stdinMode = 0;
    if (!GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &stdinMode))
        waitOnExit = false;

    g_api.version = Aurion::emu_api::VERSION;
    g_api.flag_count = static_cast<uint32_t>(sizeof(kFlags) / sizeof(kFlags[0]));
    g_api.flags = kFlags;
    g_api.flag_get = emu_flag_get;
    g_api.flag_set = emu_flag_set;
    g_api.seed = emu_seed;
    g_api.seed_set = emu_seed_set;
    g_api.console = emu_console;
    g_api.status = emu_status;
    g_api.build = "EmuTest/1.0 (ABI v1)";
    g_api.module_status = emu_module_status;

    int failures = 0;

    DWORD loadErr = ERROR_SUCCESS;
    HMODULE module = LoadModuleSeq(modulePath.c_str(), loadErr);
    if (module)
        g_moduleLoaded.store(true, std::memory_order_release);
    else if (!g_crashed.load(std::memory_order_acquire))
        g_crashCode.store(loadErr, std::memory_order_release);

    bool attached = false;
    if (module)
    {
        const auto attachFn = reinterpret_cast<Aurion::emu_api::AttachFn>(
            reinterpret_cast<void*>(GetProcAddress(module, Aurion::emu_api::ATTACH_EXPORT)));
        if (attachFn)
        {
            // Only mark attached once the export returned: a fail-fast or AV
            // inside attach must report "module crashed on load", not loaded.
            attached = CallAttachSeq(attachFn, &g_api);
            if (attached)
                g_attached.store(true, std::memory_order_release);
            else
                failures++;
        }
        else
        {
            std::printf("[EmuTest] export %s not found in %ls\n", Aurion::emu_api::ATTACH_EXPORT,
                        modulePath.c_str());
            failures++;
        }
    }
    else
    {
        std::printf("[EmuTest] LoadLibrary failed for %ls (err=%lu)\n", modulePath.c_str(),
                    static_cast<unsigned long>(loadErr));
        ReportMissingImports(modulePath);
        failures++;
    }

    // Exercise the ABI exactly like the in-module emu Lua lib would.
    for (const FlagInfo& flag : kFlags)
    {
        if (g_api.flag_get(flag.name) < 0)
            failures++;
    }
    {
        const int cur = g_api.flag_get("debug_log");
        if (g_api.flag_set("debug_log", cur == 0 ? 1 : 0) < 0)
            failures++;
        if (g_api.flag_set("debug_log", cur) < 0)
            failures++;
        if (g_api.flag_get("no_such_flag") != -1)
            failures++;
    }
    if (g_api.seed() == 0)
        failures++;
    if (g_api.seed_set("") != -1)
        failures++;
    if (g_api.seed_set("emu-test") != 1)
        failures++;
    (void)g_api.seed();
    (void)g_api.console(-1);
    if (module && attached && std::strcmp(g_api.module_status(), "loaded") != 0)
        failures++;

    char statusBuf[4096]{};
    const int statusLen = g_api.status(statusBuf, sizeof(statusBuf));
    if (statusLen <= 0)
    {
        std::printf("[EmuTest] status snapshot failed\n");
        failures++;
    }
    else
    {
        std::printf("%s", statusBuf);
    }

    std::printf("[EmuTest] %s (failures=%d)\n", failures == 0 ? "PASS" : "FAIL", failures);
    if (waitOnExit)
    {
        std::printf("\nAppuyez sur Entrée pour quitter...");
        std::fflush(stdout);
        std::getchar();
    }
    return failures == 0 ? 0 : 1;
}
