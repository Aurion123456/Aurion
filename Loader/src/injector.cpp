#include "injector.hpp"

#include "text_util.hpp"

#include <TlHelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <vector>

namespace
{
constexpr size_t kMaxDllBytes = 256u * 1024u * 1024u;
constexpr DWORD kLoadLibraryTimeoutMs = 15000;
constexpr DWORD kAttachTimeoutMs = 10000;
constexpr int kModuleLookupAttempts = 15;
constexpr DWORD kModuleLookupDelayMs = 100;

LPTHREAD_START_ROUTINE ThreadStartFromAddress(uintptr_t address)
{
    // CreateRemoteThread wants a function pointer; the address is a raw remote
    // VA, so copy it through memcpy instead of a reinterpret_cast that trips C4191.
    LPTHREAD_START_ROUTINE entry = nullptr;
    static_assert(sizeof(entry) == sizeof(address), "function pointer size mismatch");
    std::memcpy(&entry, &address, sizeof(entry));
    return entry;
}

// ---------------------------------------------------------------------------
// Minimal bounds-checked PE32+ reader for the export table only.
// ---------------------------------------------------------------------------
class PeImage
{
  public:
    // Parses the image through an already-open handle so the bytes validated
    // here are the same bytes the pinned file cannot have replaced before the
    // remote LoadLibraryW runs.
    bool Load(HANDLE file, std::string& error)
    {
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file, &size))
        {
            error = "cannot size DLL: " + Win32ErrorText(GetLastError());
            return false;
        }
        if (size.QuadPart <= 0 || static_cast<uint64_t>(size.QuadPart) > kMaxDllBytes)
        {
            error = "DLL size is out of range";
            return false;
        }
        LARGE_INTEGER start{};
        if (!SetFilePointerEx(file, start, nullptr, FILE_BEGIN))
        {
            error = "cannot seek DLL: " + Win32ErrorText(GetLastError());
            return false;
        }
        data_.resize(static_cast<size_t>(size.QuadPart));
        size_t total = 0;
        while (total < data_.size())
        {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(data_.size() - total, 1u << 20));
            DWORD read = 0;
            if (!ReadFile(file, data_.data() + total, chunk, &read, nullptr) || read == 0)
            {
                error = "cannot read DLL: " + Win32ErrorText(GetLastError());
                return false;
            }
            total += read;
        }

        if (data_.size() < 0x40 || data_[0] != 'M' || data_[1] != 'Z')
        {
            error = "not a PE file (missing MZ header)";
            return false;
        }
        const uint32_t pe_offset = ReadU32(0x3C);
        if (!InBounds(pe_offset, 24) || ReadU32(pe_offset) != 0x00004550u) // "PE\0\0"
        {
            error = "not a PE file (missing PE signature)";
            return false;
        }
        const uint16_t machine = ReadU16(pe_offset + 4);
        if (machine != 0x8664)
        {
            error = "DLL is not x64 (machine 0x" + Hex(machine) + ")";
            return false;
        }
        const uint16_t section_count = ReadU16(pe_offset + 6);
        const uint16_t optional_size = ReadU16(pe_offset + 20);
        const size_t optional = static_cast<size_t>(pe_offset) + 24;
        // Export (offset 112) and import (offset 120) data-directory entries
        // together span 128 bytes; a shorter optional header would make the
        // import read draw from the section table.
        if (section_count == 0 || section_count > 96 || optional_size < 128 || !InBounds(optional, optional_size))
        {
            error = "corrupt PE optional header";
            return false;
        }
        if (ReadU16(optional) != 0x20Bu) // PE32+
        {
            error = "DLL is not PE32+";
            return false;
        }
        // DataDirectory[0] = export table, at offset 112 of the PE32+ optional header.
        exportRva_ = ReadU32(optional + 112);
        exportSize_ = ReadU32(optional + 116);
        importRva_ = ReadU32(optional + 120);
        importSize_ = ReadU32(optional + 124);
        if (exportRva_ == 0 || exportSize_ == 0)
        {
            error = "DLL has no export directory";
            return false;
        }
        const size_t section_table = optional + optional_size;
        if (!InBounds(section_table, static_cast<size_t>(section_count) * 40))
        {
            error = "corrupt PE section table";
            return false;
        }
        sections_.reserve(section_count);
        for (uint16_t i = 0; i < section_count; ++i)
        {
            const size_t entry = section_table + static_cast<size_t>(i) * 40;
            Section section{};
            section.virtualSize = ReadU32(entry + 8);
            section.virtualAddress = ReadU32(entry + 12);
            section.rawSize = ReadU32(entry + 16);
            section.rawPointer = ReadU32(entry + 20);
            sections_.push_back(section);
        }
        return true;
    }

    uint32_t ExportRva() const { return exportRva_; }
    uint32_t ExportSize() const { return exportSize_; }
    uint32_t ImportRva() const { return importRva_; }
    uint32_t ImportSize() const { return importSize_; }

    bool ReadRva(uint32_t rva, void* out, size_t size) const
    {
        size_t offset = 0;
        if (!RvaToOffset(rva, size, offset))
            return false;
        std::memcpy(out, data_.data() + offset, size);
        return true;
    }

    bool ReadCString(uint32_t rva, std::string& out, size_t max_length) const
    {
        size_t offset = 0;
        if (!RvaToOffset(rva, 1, offset))
            return false;
        out.clear();
        while (offset < data_.size() && out.size() < max_length)
        {
            const char c = static_cast<char>(data_[offset++]);
            if (c == '\0')
                return true;
            out.push_back(c);
        }
        return !out.empty();
    }

  private:
    struct Section
    {
        uint32_t virtualSize = 0;
        uint32_t virtualAddress = 0;
        uint32_t rawSize = 0;
        uint32_t rawPointer = 0;
    };

    bool InBounds(size_t offset, size_t size) const
    {
        return offset <= data_.size() && size <= data_.size() - offset;
    }

    uint16_t ReadU16(size_t offset) const
    {
        uint16_t value = 0;
        if (InBounds(offset, sizeof(value)))
            std::memcpy(&value, data_.data() + offset, sizeof(value));
        return value;
    }

    uint32_t ReadU32(size_t offset) const
    {
        uint32_t value = 0;
        if (InBounds(offset, sizeof(value)))
            std::memcpy(&value, data_.data() + offset, sizeof(value));
        return value;
    }

    bool RvaToOffset(uint32_t rva, size_t size, size_t& offset) const
    {
        for (const Section& section : sections_)
        {
            const uint64_t span = std::max(section.virtualSize, section.rawSize);
            const uint64_t start = section.virtualAddress;
            if (rva < start || static_cast<uint64_t>(rva) >= start + span)
                continue;
            const uint64_t delta = static_cast<uint64_t>(rva) - start;
            if (delta + size > section.rawSize)
                return false; // zero-filled tail of the section has no file bytes
            const uint64_t file_offset = static_cast<uint64_t>(section.rawPointer) + delta;
            if (file_offset + size > data_.size())
                return false;
            offset = static_cast<size_t>(file_offset);
            return true;
        }
        return false;
    }

    static std::string Hex(uint32_t value)
    {
        char buffer[16]{};
        snprintf(buffer, sizeof(buffer), "%X", value);
        return buffer;
    }

    std::vector<uint8_t> data_;
    std::vector<Section> sections_;
    uint32_t exportRva_ = 0;
    uint32_t exportSize_ = 0;
    uint32_t importRva_ = 0;
    uint32_t importSize_ = 0;
};

struct WindowTitleQuery
{
    DWORD pid = 0;
    bool visible_only = true;
    std::wstring title;
};

BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM param)
{
    auto* query = reinterpret_cast<WindowTitleQuery*>(param);
    DWORD window_pid = 0;
    GetWindowThreadProcessId(hwnd, &window_pid);
    if (window_pid != query->pid)
        return TRUE;
    if (query->visible_only && !IsWindowVisible(hwnd))
        return TRUE;
    const LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex_style & WS_EX_TOOLWINDOW) != 0)
        return TRUE;
    wchar_t buffer[256]{};
    const int length = GetWindowTextW(hwnd, buffer, static_cast<int>(std::size(buffer)));
    if (length <= 0)
        return TRUE;
    query->title.assign(buffer, static_cast<size_t>(length));
    return FALSE;
}

std::wstring FindWindowTitle(DWORD pid)
{
    WindowTitleQuery visible{pid, true, {}};
    EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(&visible));
    if (!visible.title.empty())
        return visible.title;
    WindowTitleQuery any{pid, false, {}};
    EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(&any));
    return any.title;
}

// error is empty when the snapshot worked and the module simply is not mapped.
bool FindRemoteModuleBase(DWORD pid, const std::wstring& module_file_name, uintptr_t& base, std::string& error)
{
    error.clear();
    HANDLE snapshot = INVALID_HANDLE_VALUE;
    DWORD last_error = 0;
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snapshot != INVALID_HANDLE_VALUE)
            break;
        last_error = GetLastError();
        if (last_error != ERROR_BAD_LENGTH)
            break;
        Sleep(25); // the loader list was changing underneath the snapshot
    }
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        error = "module enumeration failed: " + Win32ErrorText(last_error);
        return false;
    }

    bool found = false;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Module32FirstW(snapshot, &entry))
    {
        do
        {
            if (EqualsIgnoreCase(entry.szModule, module_file_name))
            {
                base = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
                found = true;
                break;
            }
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}
} // namespace

bool IsProcessElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    const bool elevated =
        GetTokenInformation(token, TokenElevation, &elevation, size, &size) && elevation.TokenIsElevated != 0;
    CloseHandle(token);
    return elevated;
}

std::vector<RobloxProcess> EnumerateRobloxProcesses()
{
    std::vector<RobloxProcess> result;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return result;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry))
    {
        do
        {
            if (!EqualsIgnoreCase(entry.szExeFile, L"RobloxPlayerBeta.exe"))
                continue;
            if (entry.th32ProcessID == 0 || entry.th32ProcessID == GetCurrentProcessId())
                continue;

            RobloxProcess process;
            process.pid = entry.th32ProcessID;

            HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process.pid);
            if (handle)
            {
                wchar_t path[MAX_PATH * 4]{};
                DWORD path_length = static_cast<DWORD>(std::size(path));
                if (QueryFullProcessImageNameW(handle, 0, path, &path_length))
                {
                    process.exePath.assign(path, path_length);
                    const size_t slash = process.exePath.find_last_of(L"\\/");
                    std::wstring folder;
                    if (slash != std::wstring::npos)
                    {
                        const size_t previous = process.exePath.find_last_of(L"\\/", slash - 1);
                        if (previous != std::wstring::npos)
                            folder = process.exePath.substr(previous + 1, slash - previous - 1);
                    }
                    if (folder.size() > 8 && EqualsIgnoreCase(folder.substr(0, 8), L"version-"))
                        process.versionHash = folder.substr(8);
                    else
                        process.versionHash = folder;
                }
                CloseHandle(handle);
            }
            process.windowTitle = FindWindowTitle(process.pid);
            result.push_back(std::move(process));
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);

    std::sort(result.begin(), result.end(),
              [](const RobloxProcess& lhs, const RobloxProcess& rhs) { return lhs.pid < rhs.pid; });
    return result;
}

bool ParseExportRva(const PeImage& image, const char* exportName, uint32_t& outRva, std::string& error)
{
    uint8_t directory[40]{};
    if (!image.ReadRva(image.ExportRva(), directory, sizeof(directory)))
    {
        error = "export directory is outside the file";
        return false;
    }
    auto rd32 = [&directory](size_t offset) -> uint32_t
    {
        uint32_t value = 0;
        std::memcpy(&value, directory + offset, sizeof(value));
        return value;
    };

    const uint32_t name_count = rd32(24);
    const uint32_t function_count = rd32(20);
    const uint32_t functions_rva = rd32(28);
    const uint32_t names_rva = rd32(32);
    const uint32_t ordinals_rva = rd32(36);
    if (name_count == 0 || name_count > 65536 || function_count == 0 || function_count > (1u << 20))
    {
        error = "corrupt export table";
        return false;
    }

    for (uint32_t i = 0; i < name_count; ++i)
    {
        uint32_t name_rva = 0;
        if (!image.ReadRva(names_rva + i * 4, &name_rva, sizeof(name_rva)))
            break;
        std::string name;
        if (!image.ReadCString(name_rva, name, 256))
            continue;
        if (name != exportName)
            continue;

        uint16_t ordinal = 0;
        if (!image.ReadRva(ordinals_rva + i * 2, &ordinal, sizeof(ordinal)))
        {
            error = "export ordinal is outside the file";
            return false;
        }
        if (ordinal >= function_count)
        {
            error = "export ordinal is out of range";
            return false;
        }
        uint32_t function_rva = 0;
        if (!image.ReadRva(functions_rva + static_cast<uint32_t>(ordinal) * 4, &function_rva, sizeof(function_rva)) ||
            function_rva == 0)
        {
            error = "export address is outside the file";
            return false;
        }
        const uint64_t export_begin = image.ExportRva();
        const uint64_t export_end = export_begin + image.ExportSize();
        if (function_rva >= export_begin && function_rva < export_end)
        {
            error = "export is forwarded to another DLL";
            return false;
        }
        outRva = function_rva;
        return true;
    }

    error = std::string("export '") + exportName + "' not found";
    return false;
}

// Preflight dependency check: walk the PE import directory and name every
// imported DLL that cannot be found in the DLL's own folder or System32.
// Remote LoadLibraryW then fails with a bare NULL (thread exit code 0),
// which told users only "did not map" — on machines without the VC++
// redistributable (older builds) the missing name is the whole diagnosis.
static void ReportMissingDependencies(const PeImage& image, const std::wstring& dllPath, const ProgressFn& progress)
{
    auto report = [&progress](const std::string& line)
    {
        if (progress)
            progress(line);
    };

    if (image.ImportRva() == 0)
        return;

    wchar_t systemDir[MAX_PATH]{};
    const UINT sysLen = GetSystemDirectoryW(systemDir, static_cast<UINT>(std::size(systemDir)));
    const std::wstring systemPath(systemDir, sysLen);

    const size_t slash = dllPath.find_last_of(L"\\/");
    const std::wstring dllDir = slash == std::wstring::npos ? std::wstring() : dllPath.substr(0, slash);

    for (uint32_t i = 0; i < 128; ++i)
    {
        uint8_t descriptor[20]{};
        if (!image.ReadRva(image.ImportRva() + i * 20, descriptor, sizeof(descriptor)))
            return;
        uint32_t nameRva = 0;
        std::memcpy(&nameRva, descriptor + 12, sizeof(nameRva));
        uint32_t originalFirstThunk = 0;
        uint32_t firstThunk = 0;
        std::memcpy(&originalFirstThunk, descriptor, sizeof(originalFirstThunk));
        std::memcpy(&firstThunk, descriptor + 16, sizeof(firstThunk));
        if (originalFirstThunk == 0 && firstThunk == 0 && nameRva == 0)
            break; // null descriptor terminates the table
        if (nameRva == 0)
            continue;
        std::string name;
        if (!image.ReadCString(nameRva, name, 260) || name.empty())
            continue;
        const std::wstring wideName(name.begin(), name.end());
        const auto existsIn = [](const std::wstring& dir, const std::wstring& file) {
            return !dir.empty() && GetFileAttributesW((dir + L"\\" + file).c_str()) != INVALID_FILE_ATTRIBUTES;
        };
        if (!existsIn(systemPath, wideName) && !existsIn(dllDir, wideName))
        {
            report("Dependency missing: " + name +
                   " — install the Microsoft Visual C++ Redistributable 2015-2022 (x64) or update Windows, then retry.");
        }
    }
}

InjectResult InjectModule(uint32_t pid, const std::wstring& dllPath, const ProgressFn& progress)
{
    InjectResult result;
    auto report = [&progress](const std::string& line)
    {
        if (progress)
            progress(line);
    };

    if (pid == 0)
    {
        result.error = "No process selected";
        return result;
    }

    wchar_t full_path[MAX_PATH * 4]{};
    const DWORD full_length = GetFullPathNameW(dllPath.c_str(), static_cast<DWORD>(std::size(full_path)), full_path, nullptr);
    if (full_length == 0 || full_length >= std::size(full_path))
    {
        result.error = "DLL path is invalid: " + Utf8FromWide(dllPath);
        return result;
    }
    const std::wstring absolute_path(full_path, full_length);
    if (!FileExistsW(absolute_path))
    {
        result.error = "DLL not found: " + Utf8FromWide(absolute_path);
        return result;
    }

    // Pin the DLL for the whole parse -> remote LoadLibraryW window. Opening
    // with FILE_SHARE_READ only denies write/delete sharing, so the file at
    // absolute_path cannot be replaced between the preflight PE parse and the
    // loader reading it.
    struct DllPin
    {
        HANDLE handle = INVALID_HANDLE_VALUE;
        ~DllPin()
        {
            if (handle != INVALID_HANDLE_VALUE)
                CloseHandle(handle);
        }
    } dll_pin;
    dll_pin.handle = CreateFileW(absolute_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dll_pin.handle == INVALID_HANDLE_VALUE)
    {
        result.error = "DLL cannot be opened for injection: " + Win32ErrorText(GetLastError());
        return result;
    }

    PeImage pe_image;
    {
        std::string load_error;
        if (!pe_image.Load(dll_pin.handle, load_error))
        {
            result.error = "DLL cannot be parsed: " + load_error;
            return result;
        }
    }

    uint32_t export_rva = 0;
    std::string export_error;
    if (!ParseExportRva(pe_image, "Aurion_emu_attach", export_rva, export_error))
    {
        result.error = "Module.dll cannot be attached: " + export_error;
        return result;
    }
    {
        char line[96]{};
        snprintf(line, sizeof(line), "Aurion_emu_attach resolved at RVA 0x%X", export_rva);
        report(line);
    }

    ReportMissingDependencies(pe_image, absolute_path, progress);

    const std::wstring module_file_name = FileNameOf(absolute_path);
    {
        // A mapped Module.dll from a previous inject stays mapped (and stale)
        // until the Roblox process exits; LoadLibraryW on the same path would
        // silently keep running the old build. Refuse and tell the user to
        // restart Roblox so the fresh build actually loads.
        uintptr_t existingBase = 0;
        std::string lookupError;
        if (FindRemoteModuleBase(pid, module_file_name, existingBase, lookupError))
        {
            result.error = "Aurion is already loaded in PID " + std::to_string(pid) +
                           " (old build still mapped). Use Close Roblox, then Launch + Inject again.";
            report(result.error);
            return result;
        }
    }

    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                     PROCESS_VM_WRITE | PROCESS_VM_READ | SYNCHRONIZE,
                                 FALSE, pid);
    if (!process)
    {
        result.error = "OpenProcess(PID " + std::to_string(pid) + ") failed: " + Win32ErrorText(GetLastError()) +
                       ". Run the loader elevated and use a Roblox build the module supports.";
        return result;
    }
    report("Process handle opened for PID " + std::to_string(pid));

    const size_t path_bytes = (absolute_path.size() + 1) * sizeof(wchar_t);
    void* remote_path = VirtualAllocEx(process, nullptr, path_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_path)
    {
        result.error = "VirtualAllocEx failed: " + Win32ErrorText(GetLastError());
        CloseHandle(process);
        return result;
    }
    SIZE_T written = 0;
    if (!WriteProcessMemory(process, remote_path, absolute_path.c_str(), path_bytes, &written) ||
        written != path_bytes)
    {
        result.error = "WriteProcessMemory failed: " + Win32ErrorText(GetLastError());
        VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
        CloseHandle(process);
        return result;
    }

    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    const FARPROC load_library = kernel ? GetProcAddress(kernel, "LoadLibraryW") : nullptr;
    if (!load_library)
    {
        result.error = "LoadLibraryW is not resolvable in kernel32.dll";
        VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
        CloseHandle(process);
        return result;
    }

    report("Calling LoadLibraryW in the remote process...");
    HANDLE load_thread = CreateRemoteThread(
        process, nullptr, 0, ThreadStartFromAddress(reinterpret_cast<uintptr_t>(load_library)), remote_path, 0, nullptr);
    if (!load_thread)
    {
        result.error = "CreateRemoteThread(LoadLibraryW) failed: " + Win32ErrorText(GetLastError());
        VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
        CloseHandle(process);
        return result;
    }
    const DWORD load_wait = WaitForSingleObject(load_thread, kLoadLibraryTimeoutMs);
    DWORD load_exit = 0;
    GetExitCodeThread(load_thread, &load_exit);
    CloseHandle(load_thread);
    result.loadThreadExit = load_exit;

    if (load_wait != WAIT_OBJECT_0)
    {
        // The remote LoadLibraryW thread may still be reading remote_path;
        // freeing it now would be a UAF in the target process. Leave the one
        // small allocation until the process exits.
        result.error = "Timed out waiting for LoadLibraryW inside PID " + std::to_string(pid) +
                       " (the loader thread may still be running).";
        CloseHandle(process);
        return result;
    }
    VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
    remote_path = nullptr;

    // The thread exit code is only the low 32 bits of the remote HMODULE, so it
    // cannot prove the load succeeded. Ask the module list for the mapped image
    // instead; a missing entry means DllMain never mapped the DLL (or the load failed).
    uintptr_t module_base = 0;
    std::string lookup_error;
    bool found = false;
    for (int attempt = 0; attempt < kModuleLookupAttempts; ++attempt)
    {
        if (FindRemoteModuleBase(pid, module_file_name, module_base, lookup_error))
        {
            found = true;
            break;
        }
        if (!lookup_error.empty())
            break;
        Sleep(kModuleLookupDelayMs);
    }
    if (!found)
    {
        if (!lookup_error.empty())
        {
            result.error = "Module.dll was handed to the target but could not be enumerated: " + lookup_error;
        }
        else
        {
            char code[32]{};
            snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(load_exit));
            result.error = "LoadLibraryW did not map " + Utf8FromWide(module_file_name) + " (thread exit code " + code +
                           "). The DLL may be built for another Roblox version or blocked by the target process.";
        }
        CloseHandle(process);
        return result;
    }
    result.moduleLoaded = true;
    result.moduleBase = module_base;
    {
        char line[128]{};
        snprintf(line, sizeof(line), "%s mapped at 0x%llX", Utf8FromWide(module_file_name).c_str(),
                 static_cast<unsigned long long>(module_base));
        report(line);
    }

    report("Calling Aurion_emu_attach in the remote process...");
    HANDLE attach_thread = CreateRemoteThread(process, nullptr, 0,
                                              ThreadStartFromAddress(module_base + export_rva), nullptr, 0, nullptr);
    if (!attach_thread)
    {
        result.error = "Module.dll is loaded but CreateRemoteThread(Aurion_emu_attach) failed: " +
                       Win32ErrorText(GetLastError());
        CloseHandle(process);
        return result;
    }
    const DWORD attach_wait = WaitForSingleObject(attach_thread, kAttachTimeoutMs);
    DWORD attach_exit = 0;
    GetExitCodeThread(attach_thread, &attach_exit);
    CloseHandle(attach_thread);
    result.attachThreadExit = attach_exit;

    if (attach_wait != WAIT_OBJECT_0)
    {
        result.error = "Module.dll is loaded but Aurion_emu_attach did not return within 10 seconds.";
        CloseHandle(process);
        return result;
    }
    if (attach_exit != 0)
    {
        char code[32]{};
        snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(attach_exit));
        result.error = std::string("Module.dll is loaded but Aurion_emu_attach exited with code ") + code +
                       " (exception or early failure). Check Logs.log next to Module.dll.";
        CloseHandle(process);
        return result;
    }

    CloseHandle(process);
    result.ok = true;
    report("Aurion_emu_attach returned; module services are starting.");
    return result;
}
