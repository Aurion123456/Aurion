#include "injector.hpp"

#include "text_util.hpp"

#include <TlHelp32.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <iterator>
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


    LPTHREAD_START_ROUTINE entry = nullptr;
    static_assert(sizeof(entry) == sizeof(address), "function pointer size mismatch");
    std::memcpy(&entry, &address, sizeof(entry));
    return entry;
}




class PeImage
{
  public:
    struct Section
    {
        uint32_t virtualSize = 0;
        uint32_t virtualAddress = 0;
        uint32_t rawSize = 0;
        uint32_t rawPointer = 0;
        uint32_t characteristics = 0;
    };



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
        if (!InBounds(pe_offset, 24) || ReadU32(pe_offset) != 0x00004550u)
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



        if (section_count == 0 || section_count > 96 || optional_size < 128 || !InBounds(optional, optional_size))
        {
            error = "corrupt PE optional header";
            return false;
        }
        if (ReadU16(optional) != 0x20Bu)
        {
            error = "DLL is not PE32+";
            return false;
        }

        exportRva_ = ReadU32(optional + 112);
        exportSize_ = ReadU32(optional + 116);
        importRva_ = ReadU32(optional + 120);
        importSize_ = ReadU32(optional + 124);
        relocRva_ = ReadU32(optional + 152);
        relocSize_ = ReadU32(optional + 156);
        if (optional_size >= 192)
        {
            tlsRva_ = ReadU32(optional + 184);
            tlsSize_ = ReadU32(optional + 188);
        }
        entryRva_ = ReadU32(optional + 16);
        imageBase_ = ReadU64(optional + 24);
        sizeOfImage_ = ReadU32(optional + 56);
        sizeOfHeaders_ = ReadU32(optional + 60);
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
            section.characteristics = ReadU32(entry + 36);
            sections_.push_back(section);
        }
        return true;
    }

    uint32_t ExportRva() const { return exportRva_; }
    uint32_t ExportSize() const { return exportSize_; }
    uint32_t ImportRva() const { return importRva_; }
    uint32_t ImportSize() const { return importSize_; }
    uint32_t RelocRva() const { return relocRva_; }
    uint32_t RelocSize() const { return relocSize_; }
    uint32_t TlsRva() const { return tlsRva_; }
    uint32_t TlsSize() const { return tlsSize_; }
    uint32_t EntryRva() const { return entryRva_; }
    uint64_t ImageBase() const { return imageBase_; }
    uint32_t SizeOfImage() const { return sizeOfImage_; }
    uint32_t SizeOfHeaders() const { return sizeOfHeaders_; }
    const std::vector<uint8_t>& Data() const { return data_; }
    const std::vector<Section>& Sections() const { return sections_; }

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

    uint64_t ReadU64(size_t offset) const
    {
        uint64_t value = 0;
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
                return false;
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
    uint32_t relocRva_ = 0;
    uint32_t relocSize_ = 0;
    uint32_t tlsRva_ = 0;
    uint32_t tlsSize_ = 0;
    uint32_t entryRva_ = 0;
    uint64_t imageBase_ = 0;
    uint32_t sizeOfImage_ = 0;
    uint32_t sizeOfHeaders_ = 0;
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


    DWORD_PTR lengthResult = 0;
    const LRESULT copied = SendMessageTimeoutW(hwnd, WM_GETTEXT, static_cast<WPARAM>(std::size(buffer)),
                                                reinterpret_cast<LPARAM>(buffer),
                                                SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, &lengthResult);
    const int length = copied ? static_cast<int>(lengthResult) : 0;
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
        Sleep(25);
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













struct RemoteCallOutcome
{
    bool started = false;
    bool completed = false;
    uint64_t returnValue = 0;
    uint32_t lastError = 0;
    DWORD threadId = 0;
    std::string error;
};

constexpr size_t kHijackStackBytes = 0x10000;
constexpr size_t kHijackStubBytes = 0x1000;
constexpr size_t kHijackFlagOffset = 0x40;
constexpr size_t kHijackErrorOffset = 0x48;
constexpr uint32_t kHijackFlagMagic = 0x5A5AA5A5u;
constexpr DWORD kHijackPollMs = 20;
constexpr int kHijackMaxThreads = 4;




bool ForceThreadHijack()
{
    wchar_t value[8]{};
    const DWORD length =
        GetEnvironmentVariableW(L"AURION_FORCE_THREAD_HIJACK", value, static_cast<DWORD>(std::size(value)));
    return length > 0 && value[0] == L'1';
}



bool ForceManualMap()
{
    wchar_t value[8]{};
    const DWORD length =
        GetEnvironmentVariableW(L"AURION_FORCE_MANUAL_MAP", value, static_cast<DWORD>(std::size(value)));
    return length > 0 && value[0] == L'1';
}




int ScoreThreadRip(const std::vector<std::pair<std::pair<uintptr_t, uintptr_t>, std::wstring>>& modules, uintptr_t rip)
{
    for (const auto& entry : modules)
    {
        const uintptr_t base = entry.first.first;
        const uintptr_t end = entry.first.second;
        if (rip < base || rip >= end)
            continue;
        const std::wstring& name = entry.second;
        if (EqualsIgnoreCase(name, L"ntdll.dll"))
            return 100;
        if (EqualsIgnoreCase(name, L"win32u.dll") || EqualsIgnoreCase(name, L"user32.dll"))
            return 90;
        if (EqualsIgnoreCase(name, L"kernelbase.dll") || EqualsIgnoreCase(name, L"kernel32.dll"))
            return 80;
        if (EqualsIgnoreCase(name, L"Module.dll"))
            return -1000;
        return 10;
    }
    return 0;
}

RemoteCallOutcome CallOnExistingThread(HANDLE process, DWORD pid, uintptr_t start_address, uint64_t argument,
                                       uint64_t argument2, uint64_t argument3, DWORD timeout_ms,
                                       bool retry_on_zero_return = false)
{
    RemoteCallOutcome outcome;

    std::vector<std::pair<std::pair<uintptr_t, uintptr_t>, std::wstring>> modules;
    {
        HANDLE module_snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (module_snapshot != INVALID_HANDLE_VALUE)
        {
            MODULEENTRY32W entry{};
            entry.dwSize = sizeof(entry);
            if (Module32FirstW(module_snapshot, &entry))
            {
                do
                {
                    const uintptr_t base = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
                    modules.push_back({{base, base + entry.modBaseSize}, entry.szModule});
                } while (Module32NextW(module_snapshot, &entry));
            }
            CloseHandle(module_snapshot);
        }
    }

    struct Candidate
    {
        DWORD id = 0;
        HANDLE thread = nullptr;
        CONTEXT context{};
        int score = 0;
    };
    std::vector<Candidate> candidates;
    {
        HANDLE thread_snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (thread_snapshot == INVALID_HANDLE_VALUE)
        {
            outcome.error = "thread enumeration failed: " + Win32ErrorText(GetLastError());
            return outcome;
        }
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        if (Thread32First(thread_snapshot, &entry))
        {
            do
            {
                if (entry.th32OwnerProcessID != pid)
                    continue;
                HANDLE thread = OpenThread(
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                    entry.th32ThreadID);
                if (!thread)
                    continue;
                Candidate candidate;
                candidate.id = entry.th32ThreadID;
                candidate.thread = thread;
                candidate.context.ContextFlags = CONTEXT_FULL;
                if (!GetThreadContext(thread, &candidate.context))
                {
                    CloseHandle(thread);
                    continue;
                }
                candidate.score = ScoreThreadRip(modules, static_cast<uintptr_t>(candidate.context.Rip));
                candidates.push_back(candidate);
            } while (Thread32Next(thread_snapshot, &entry));
        }
        CloseHandle(thread_snapshot);
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.score > b.score; });

    int attempts = 0;
    for (Candidate& candidate : candidates)
    {
        if (attempts >= kHijackMaxThreads)
            break;




        if (outcome.completed && (!retry_on_zero_return || outcome.returnValue != 0))
            break;
        if (candidate.score <= -1000)
            continue;
        ++attempts;

        if (SuspendThread(candidate.thread) == static_cast<DWORD>(-1))
            continue;

        CONTEXT saved{};
        saved.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(candidate.thread, &saved))
        {
            ResumeThread(candidate.thread);
            continue;
        }

        void* remote_stack =
            VirtualAllocEx(process, nullptr, kHijackStackBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        void* remote_stub = VirtualAllocEx(process, nullptr, kHijackStubBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        bool hijacked = false;
        bool thread_restored = false;
        if (remote_stack && remote_stub)
        {
            const uintptr_t stack_base = reinterpret_cast<uintptr_t>(remote_stack);
            const uintptr_t stub_base = reinterpret_cast<uintptr_t>(remote_stub);
            const uintptr_t flag_address = stack_base + kHijackFlagOffset;
            const uintptr_t error_address = stack_base + kHijackErrorOffset;












            std::vector<uint8_t> code;
            code.push_back(0x48);
            code.push_back(0x89);
            code.push_back(0xC2);
            code.push_back(0x65);
            code.push_back(0x8B);
            code.push_back(0x04);
            code.push_back(0x25);
            code.push_back(0x68);
            code.push_back(0x00);
            code.push_back(0x00);
            code.push_back(0x00);
            code.push_back(0xA3);
            for (int shift = 0; shift < 64; shift += 8)
                code.push_back(static_cast<uint8_t>(error_address >> shift));
            code.push_back(0x48);
            code.push_back(0x89);
            code.push_back(0xD0);
            code.push_back(0x48);
            code.push_back(0x35);
            for (int shift = 0; shift < 32; shift += 8)
                code.push_back(static_cast<uint8_t>(kHijackFlagMagic >> shift));
            code.push_back(0x48);
            code.push_back(0xA3);
            for (int shift = 0; shift < 64; shift += 8)
                code.push_back(static_cast<uint8_t>(flag_address >> shift));
            code.push_back(0xEB);
            code.push_back(0xFE);

            const uint64_t zero = 0;
            SIZE_T written_bytes = 0;
            DWORD old_protect = 0;
            if (WriteProcessMemory(process, remote_stub, code.data(), code.size(), &written_bytes) &&
                written_bytes == code.size() &&
                WriteProcessMemory(process, reinterpret_cast<void*>(flag_address), &zero, sizeof(zero),
                                   &written_bytes) &&
                written_bytes == sizeof(zero) &&
                WriteProcessMemory(process, reinterpret_cast<void*>(error_address), &zero, sizeof(zero),
                                   &written_bytes) &&
                written_bytes == sizeof(zero) &&
                VirtualProtectEx(process, remote_stub, kHijackStubBytes, PAGE_EXECUTE_READ, &old_protect))
            {
                const uintptr_t stack_top = stack_base + kHijackStackBytes - 0x100;
                const uintptr_t entry_rsp = stack_top - 8;
                const uintptr_t return_address = stub_base;
                if (WriteProcessMemory(process, reinterpret_cast<void*>(entry_rsp), &return_address,
                                       sizeof(return_address), &written_bytes) &&
                    written_bytes == sizeof(return_address))
                {
                    CONTEXT hijack = saved;
                    hijack.Rip = start_address;
                    hijack.Rsp = entry_rsp;
                    hijack.Rcx = argument;
                    hijack.Rdx = argument2;
                    hijack.R8 = argument3;
                    hijack.Rbp = 0;
                    hijack.ContextFlags = CONTEXT_FULL;
                    if (SetThreadContext(candidate.thread, &hijack))
                    {
                        ResumeThread(candidate.thread);
                        hijacked = true;
                        outcome.started = true;
                        outcome.threadId = candidate.id;

                        uint64_t published = 0;
                        const ULONGLONG deadline = GetTickCount64() + timeout_ms;
                        while (GetTickCount64() < deadline)
                        {
                            DWORD thread_exit = 0;
                            if (GetExitCodeThread(candidate.thread, &thread_exit) && thread_exit != STILL_ACTIVE)
                                break;
                            if (ReadProcessMemory(process, reinterpret_cast<LPCVOID>(flag_address), &published,
                                                  sizeof(published), nullptr) &&
                                published != 0)
                            {
                                outcome.completed = true;
                                outcome.returnValue = published ^ kHijackFlagMagic;
                                uint32_t target_error = 0;
                                if (ReadProcessMemory(process, reinterpret_cast<LPCVOID>(error_address),
                                                      &target_error, sizeof(target_error), nullptr))
                                    outcome.lastError = target_error;
                                break;
                            }
                            Sleep(kHijackPollMs);
                        }

                        if (SuspendThread(candidate.thread) != static_cast<DWORD>(-1))
                        {
                            if (SetThreadContext(candidate.thread, &saved))
                            {
                                ResumeThread(candidate.thread);
                                thread_restored = true;
                            }
                            else
                            {
                                ResumeThread(candidate.thread);
                            }
                        }
                    }
                }
            }
        }

        if (thread_restored || !hijacked)
        {
            if (remote_stub)
                VirtualFreeEx(process, remote_stub, 0, MEM_RELEASE);
            if (remote_stack)
                VirtualFreeEx(process, remote_stack, 0, MEM_RELEASE);
        }
        if (!hijacked)
            ResumeThread(candidate.thread);
        if (hijacked && !outcome.completed)
            break;
    }

    for (Candidate& candidate : candidates)
    {
        if (candidate.thread)
            CloseHandle(candidate.thread);
    }

    if (!outcome.started)
        outcome.error = "no existing thread could be hijacked for the call";
    else if (!outcome.completed)
        outcome.error = "the hijacked thread did not return within the timeout";
    return outcome;
}

struct ManualMapOutcome
{
    bool mapped = false;
    uintptr_t base = 0;
    std::string error;
    uint32_t lastError = 0;
};








ManualMapOutcome ManualMapModule(HANDLE process, DWORD pid, const PeImage& image, DWORD timeout_ms,
                                 const ProgressFn& progress)
{
    ManualMapOutcome outcome;
    const uint32_t sizeOfImage = image.SizeOfImage();
    if (sizeOfImage == 0 || sizeOfImage > kMaxDllBytes * 4)
    {
        outcome.error = "manual map: implausible SizeOfImage";
        return outcome;
    }

    void* remote = VirtualAllocEx(process, nullptr, sizeOfImage, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote)
    {
        outcome.error = "manual map VirtualAllocEx failed: " + Win32ErrorText(GetLastError());
        return outcome;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(remote);
    outcome.base = base;

    bool code_invoked = false;
    const auto fail = [&](const std::string& message, uint32_t err = 0) {
        if (!code_invoked)
            VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        ManualMapOutcome failed;
        failed.error = message;
        failed.lastError = err;
        return failed;
    };

    std::vector<uint8_t> img(sizeOfImage, 0);
    const std::vector<uint8_t>& data = image.Data();
    const uint32_t headersCopy = std::min<uint32_t>(image.SizeOfHeaders(), static_cast<uint32_t>(data.size()));
    if (headersCopy > 0)
        std::memcpy(img.data(), data.data(), headersCopy);
    for (const auto& sec : image.Sections())
    {
        if (sec.rawSize == 0 || sec.rawPointer >= data.size())
            continue;
        const size_t copySize = std::min<size_t>(sec.rawSize, data.size() - sec.rawPointer);
        if (static_cast<size_t>(sec.virtualAddress) + copySize > img.size())
            continue;
        std::memcpy(img.data() + sec.virtualAddress, data.data() + sec.rawPointer, copySize);
    }





    if (image.ImportRva() != 0)
    {
        for (uint32_t d = 0; d < 256; ++d)
        {
            uint8_t desc[20]{};
            if (!image.ReadRva(image.ImportRva() + d * 20, desc, sizeof(desc)))
                break;
            uint32_t originalFirstThunk = 0;
            uint32_t nameRva = 0;
            uint32_t firstThunk = 0;
            std::memcpy(&originalFirstThunk, desc, sizeof(originalFirstThunk));
            std::memcpy(&nameRva, desc + 12, sizeof(nameRva));
            std::memcpy(&firstThunk, desc + 16, sizeof(firstThunk));
            if (originalFirstThunk == 0 && firstThunk == 0 && nameRva == 0)
                break;
            std::string dllName;
            if (!image.ReadCString(nameRva, dllName, 260) || dllName.empty())
                return fail("manual map: unreadable import name");
            const uint32_t thunkRva = originalFirstThunk != 0 ? originalFirstThunk : firstThunk;
            HMODULE localModule = GetModuleHandleA(dllName.c_str());
            if (!localModule)
                localModule = LoadLibraryA(dllName.c_str());
            if (!localModule)
                return fail("manual map: import not loadable locally: " + dllName);
            for (uint32_t i = 0; i < 8192; ++i)
            {
                uint64_t thunk = 0;
                if (!image.ReadRva(thunkRva + i * 8, &thunk, sizeof(thunk)))
                    return fail("manual map: import thunk out of bounds in " + dllName);
                if (thunk == 0)
                    break;
                std::string procName;
                uint16_t ordinal = 0;
                bool byOrdinal = false;
                if ((thunk & 0x8000000000000000ULL) != 0)
                {
                    byOrdinal = true;
                    ordinal = static_cast<uint16_t>(thunk & 0xFFFF);
                }
                else if (!image.ReadCString(static_cast<uint32_t>(thunk & 0xFFFFFFFF) + 2, procName, 512))
                {
                    return fail("manual map: unreadable import procedure in " + dllName);
                }
                FARPROC localProc = byOrdinal
                                        ? GetProcAddress(localModule,
                                                       reinterpret_cast<LPCSTR>(static_cast<INT_PTR>(ordinal)))
                                        : GetProcAddress(localModule, procName.c_str());
                if (!localProc)
                    return fail("manual map: cannot resolve " + (byOrdinal ? std::to_string(ordinal) : procName) +
                                " in " + dllName);
                const uintptr_t localAddr = reinterpret_cast<uintptr_t>(localProc);
                HMODULE containing = nullptr;
                if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                        reinterpret_cast<LPCWSTR>(localAddr), &containing) ||
                    !containing)
                    return fail("manual map: cannot locate module owning " + procName);
                wchar_t modPath[MAX_PATH * 2]{};
                const DWORD modLen = GetModuleFileNameW(containing, modPath, static_cast<DWORD>(std::size(modPath)));
                if (modLen == 0)
                    return fail("manual map: cannot name module owning " + procName);
                const std::wstring modFull(modPath, modLen);
                const size_t slash = modFull.find_last_of(L"\\/");
                const std::wstring modName = slash == std::wstring::npos ? modFull : modFull.substr(slash + 1);
                uintptr_t remoteModuleBase = 0;
                std::string lookupErr;
                if (!FindRemoteModuleBase(pid, modName, remoteModuleBase, lookupErr))
                {



                    wchar_t systemDir[MAX_PATH]{};
                    const UINT sysLen = GetSystemDirectoryW(systemDir, static_cast<UINT>(std::size(systemDir)));
                    const std::wstring fullPath = std::wstring(systemDir, sysLen) + L"\\" + modName;
                    const size_t pathBytes = (fullPath.size() + 1) * sizeof(wchar_t);
                    void* remoteName =
                        VirtualAllocEx(process, nullptr, pathBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                    bool loaded = false;
                    if (remoteName)
                    {




                        const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
                        const FARPROC loadLibrary = kernel32 ? GetProcAddress(kernel32, "LoadLibraryW") : nullptr;
                        const FARPROC loadLibraryEx = kernel32 ? GetProcAddress(kernel32, "LoadLibraryExW") : nullptr;
                        struct LoadAttempt
                        {
                            FARPROC fn;
                            const wchar_t* text;
                            uint64_t arg3;
                            const char* label;
                        };
                        const LoadAttempt attempts[] = {
                            {loadLibrary, fullPath.c_str(), 0, "LoadLibraryW(full path)"},
                            {loadLibraryEx, fullPath.c_str(), 0x8ULL, "LoadLibraryExW(altered search path)"},
                            {loadLibrary, modName.c_str(), 0, "LoadLibraryW(bare name)"},
                        };
                        for (const LoadAttempt& attempt : attempts)
                        {
                            if (loaded || !attempt.fn)
                                continue;
                            const size_t textBytes = (std::wcslen(attempt.text) + 1) * sizeof(wchar_t);
                            SIZE_T nameWritten = 0;
                            if (!WriteProcessMemory(process, remoteName, attempt.text, textBytes, &nameWritten) ||
                                nameWritten != textBytes)
                                continue;
                            if (progress)
                                progress("manual map: loading " + Utf8FromWide(modName) + " into the target (" +
                                         attempt.label + ")...");
                            const RemoteCallOutcome loadCall =
                                CallOnExistingThread(process, pid, reinterpret_cast<uintptr_t>(attempt.fn),
                                                     reinterpret_cast<uint64_t>(remoteName), 0, attempt.arg3,
                                                     timeout_ms, true);
                            loaded = loadCall.completed && loadCall.returnValue != 0;
                            if (progress)
                                progress("manual map: " + Utf8FromWide(modName) + " load completed=" +
                                         std::string(loadCall.completed ? "true" : "false") + " ret=0x" +
                                         [&] {
                                             char buf[24]{};
                                             snprintf(buf, sizeof(buf), "%llX",
                                                      static_cast<unsigned long long>(loadCall.returnValue));
                                             return std::string(buf);
                                         }() +
                                         " err=" + loadCall.error + " lastError=" +
                                         std::to_string(loadCall.lastError) +
                                         " thread=" + std::to_string(loadCall.threadId));
                            if (!loaded && FindRemoteModuleBase(pid, modName, remoteModuleBase, lookupErr))
                                loaded = true;
                        }
                        VirtualFreeEx(process, remoteName, 0, MEM_RELEASE);
                    }
                    for (int attempt = 0; remoteModuleBase == 0 && attempt < 15; ++attempt)
                    {
                        if (FindRemoteModuleBase(pid, modName, remoteModuleBase, lookupErr))
                            break;
                        Sleep(100);
                    }
                    if (remoteModuleBase == 0)
                        return fail("manual map: module not loaded in target: " + Utf8FromWide(modName) + " (" +
                                    lookupErr + ")");
                }
                const uint64_t remoteProc = remoteModuleBase + (localAddr - reinterpret_cast<uintptr_t>(containing));
                const size_t iatOffset = static_cast<size_t>(firstThunk) + static_cast<size_t>(i) * 8;
                if (iatOffset + 8 > img.size())
                    return fail("manual map: IAT outside image in " + dllName);
                std::memcpy(img.data() + iatOffset, &remoteProc, sizeof(remoteProc));
            }
        }
    }


    const int64_t delta = static_cast<int64_t>(base) - static_cast<int64_t>(image.ImageBase());
    if (delta != 0 && image.RelocRva() != 0 && image.RelocSize() != 0)
    {
        uint32_t consumed = 0;
        while (consumed + 8 <= image.RelocSize())
        {
            uint32_t pageRva = 0;
            uint32_t blockSize = 0;
            if (!image.ReadRva(image.RelocRva() + consumed, &pageRva, sizeof(pageRva)) ||
                !image.ReadRva(image.RelocRva() + consumed + 4, &blockSize, sizeof(blockSize)))
                break;
            if (blockSize < 8)
                break;
            const uint32_t entryCount = (blockSize - 8) / 2;
            for (uint32_t i = 0; i < entryCount; ++i)
            {
                uint16_t entry = 0;
                if (!image.ReadRva(image.RelocRva() + consumed + 8 + i * 2, &entry, sizeof(entry)))
                    break;
                if ((entry >> 12) != 10)
                    continue;
                const size_t addr = static_cast<size_t>(pageRva) + (entry & 0xFFF);
                if (addr + 8 > img.size())
                    continue;
                uint64_t value = 0;
                std::memcpy(&value, img.data() + addr, sizeof(value));
                value += static_cast<uint64_t>(delta);
                std::memcpy(img.data() + addr, &value, sizeof(value));
            }
            consumed += blockSize;
        }
    }

    SIZE_T written = 0;
    if (headersCopy > 0 &&
        (!WriteProcessMemory(process, remote, img.data(), headersCopy, &written) || written != headersCopy))
        return fail("manual map header write failed: " + Win32ErrorText(GetLastError()));
    for (const auto& sec : image.Sections())
    {
        if (sec.rawSize == 0 || sec.rawPointer >= data.size())
            continue;
        const size_t copySize = std::min<size_t>(sec.rawSize, data.size() - sec.rawPointer);
        if (static_cast<size_t>(sec.virtualAddress) + copySize > img.size())
            continue;
        if (!WriteProcessMemory(process, reinterpret_cast<void*>(base + sec.virtualAddress),
                                img.data() + sec.virtualAddress, copySize, &written) ||
            written != copySize)
            return fail("manual map section write failed: " + Win32ErrorText(GetLastError()));
    }

    DWORD oldProtect = 0;
    if (headersCopy > 0 && !VirtualProtectEx(process, remote, image.SizeOfHeaders(), PAGE_READONLY, &oldProtect))
        return fail("manual map header protect failed: " + Win32ErrorText(GetLastError()));
    for (const auto& sec : image.Sections())
    {
        const bool exec = (sec.characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
        const bool write = (sec.characteristics & IMAGE_SCN_MEM_WRITE) != 0;
        const bool read = (sec.characteristics & IMAGE_SCN_MEM_READ) != 0;
        DWORD prot = PAGE_NOACCESS;
        if (exec && write)
            prot = PAGE_EXECUTE_READWRITE;
        else if (exec)
            prot = PAGE_EXECUTE_READ;
        else if (write)
            prot = PAGE_READWRITE;
        else if (read)
            prot = PAGE_READONLY;
        const size_t span = sec.virtualSize != 0 ? sec.virtualSize : sec.rawSize;
        if (span != 0 &&
            !VirtualProtectEx(process, reinterpret_cast<void*>(base + sec.virtualAddress), span, prot, &oldProtect))
            return fail("manual map section protect failed: " + Win32ErrorText(GetLastError()));
    }
    FlushInstructionCache(process, remote, sizeOfImage);

    if (image.TlsRva() != 0 && image.TlsSize() >= 40)
    {
        uint8_t tlsDir[40]{};
        SIZE_T tlsRead = 0;
        if (!ReadProcessMemory(process, reinterpret_cast<void*>(base + image.TlsRva()), tlsDir, sizeof(tlsDir), &tlsRead) ||
            tlsRead != sizeof(tlsDir))
            return fail("manual map TLS directory read failed: " + Win32ErrorText(GetLastError()));

        uint64_t callbacksVa = 0;
        std::memcpy(&callbacksVa, tlsDir + 24, sizeof(callbacksVa));
        if (callbacksVa != 0)
        {
            const uintptr_t callbacksBase = callbacksVa >= base ? static_cast<uintptr_t>(callbacksVa - base) : 0;
            if (callbacksBase == 0 || callbacksBase >= sizeOfImage)
                return fail("manual map TLS callback array out of range");

            for (size_t i = 0; i < 256; ++i)
            {
                const uintptr_t slotAddr = base + callbacksBase + i * sizeof(uint64_t);
                if (callbacksBase + (i + 1) * sizeof(uint64_t) > sizeOfImage)
                    break;
                uint64_t callback = 0;
                SIZE_T cbRead = 0;
                if (!ReadProcessMemory(process, reinterpret_cast<void*>(slotAddr), &callback, sizeof(callback), &cbRead) ||
                    cbRead != sizeof(callback))
                    return fail("manual map TLS callback read failed: " + Win32ErrorText(GetLastError()));
                if (callback == 0)
                    break;
                if (callback < base || callback >= base + sizeOfImage)
                    return fail("manual map TLS callback out of range");

                code_invoked = true;
                const RemoteCallOutcome cbCall =
                    CallOnExistingThread(process, pid, static_cast<uintptr_t>(callback), base, 2, 0, timeout_ms);
                if (!cbCall.completed)
                    return fail("manual map TLS callback did not return: " +
                                    (cbCall.error.empty() ? std::string("no result") : cbCall.error),
                                cbCall.lastError);
            }
        }
    }

    code_invoked = true;
    const RemoteCallOutcome call =
        CallOnExistingThread(process, pid, base + image.EntryRva(), base, 1, 0, timeout_ms);
    if (!call.completed)
        return fail("manual map entry point did not return: " +
                        (call.error.empty() ? std::string("no result") : call.error),
                    call.lastError);
    if (call.returnValue == 0)
        return fail("manual map entry point returned FALSE (" + Win32ErrorText(call.lastError) + ")",
                    call.lastError);
    outcome.mapped = true;
    return outcome;
}
}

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
    if (sysLen == 0 || sysLen >= std::size(systemDir))
        return;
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
            break;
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

struct ClientPatchSet
{
    const uint32_t* rvas;
    size_t count;
    const uint8_t* bytes;
    size_t len;
    bool require_jcc_rel8;
};

static const uint32_t kPatchCfg[] = {0x191DA0};
static const uint32_t kPatchRemap[] = {0x2EB53C};
static const uint32_t kPatchExternalCheck[] = {0x293388, 0xDD33C3};
static const uint32_t kPatchDllIntercept[] = {0xA969C0};
static const uint32_t kPatchDllSigCheck[] = {0xBC6308};
static const uint32_t kPatchNtSectionBlock[] = {0x637D77};
static const uint32_t kPatchWhitelist[] = {0x4389D0};
static const uint32_t kPatchConsole[] = {0x2631C1};
static const uint32_t kPatchYara[] = {0x31D6A7};
static const uint32_t kPatchProcessScan[] = {0x391254};
static const uint32_t kPatchTrampolines[] = {0x413A6A};
static const uint32_t kPatchNop6[] = {0x33E47B, 0x34DD37, 0x35C143, 0x361573, 0x3665FA, 0x36B357, 0x3811C0, 0x389740,
                                     0x390E69, 0x39546E, 0x471F53, 0x49107B};
static const uint32_t kPatchJmpShort[] = {
    0x1003B5, 0x145475, 0x146FF3, 0x1622E9, 0x164039, 0x186E12, 0x1E7BB8, 0x229613, 0x2347F5, 0x2AFD4C,
    0x2F7C07, 0x3242D7, 0x330B62, 0x332992, 0x33320E, 0x333CBD, 0x33451D, 0x3352E8, 0x335F13, 0x3371AD,
    0x3381A8, 0x338F31, 0x33A156, 0x33A8CD, 0x33BCA9, 0x33CFBA, 0x33D90C, 0x360189, 0x369C2C, 0x3A9830,
    0x3B1901, 0x3C05D7, 0x3C6EF1, 0x41336C, 0x442ABF, 0x4716B9, 0x4806FC, 0x540A01, 0x5AD6A8, 0x5D01EB,
    0x5DEE64, 0x6159E7, 0x641A0A, 0x6500F0, 0x996495, 0x9AD7E9, 0x9D6901, 0x9EC245, 0xB53E74, 0xBC61DD,
    0xCA21A1, 0xCDD43A, 0xD1721E, 0xD3D6E0, 0xD92C85, 0xDA33BB, 0xDB3CEF, 0xDB48E1, 0xDB647F, 0xDBB1FC,
    0xDD1412, 0xDD7E18, 0xE60B84, 0xE61F52, 0xE6272E, 0xEB98FC,
};

static const uint8_t kBytesCfg[] = {0xFF, 0xE0, 0xC3};
static const uint8_t kBytesJmpFar[] = {0x90, 0xE9};
static const uint8_t kBytesXorEax[] = {0x31, 0xC0};
static const uint8_t kBytesRet[] = {0xC3};
static const uint8_t kBytesSigCheck[] = {0x41, 0xB3, 0x01, 0x90, 0x90, 0x90, 0x90, 0x90};
static const uint8_t kBytesConsoleCheck[] = {0x38, 0xC9, 0x90, 0x90, 0x90};
static const uint8_t kBytesNop2[] = {0x90, 0x90};
static const uint8_t kBytesNop3[] = {0x90, 0x90, 0x90};
static const uint8_t kBytesNop6[] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
static const uint8_t kBytesJmpShort[] = {0xEB};

static const ClientPatchSet kClientPatches[] = {
    {kPatchCfg, std::size(kPatchCfg), kBytesCfg, std::size(kBytesCfg), false},
    {kPatchRemap, std::size(kPatchRemap), kBytesJmpFar, std::size(kBytesJmpFar), false},
    {kPatchExternalCheck, std::size(kPatchExternalCheck), kBytesXorEax, std::size(kBytesXorEax), false},
    {kPatchDllIntercept, std::size(kPatchDllIntercept), kBytesRet, std::size(kBytesRet), false},
    {kPatchDllSigCheck, std::size(kPatchDllSigCheck), kBytesSigCheck, std::size(kBytesSigCheck), false},
    {kPatchNtSectionBlock, std::size(kPatchNtSectionBlock), kBytesJmpFar, std::size(kBytesJmpFar), false},
    {kPatchWhitelist, std::size(kPatchWhitelist), kBytesJmpFar, std::size(kBytesJmpFar), false},
    {kPatchConsole, std::size(kPatchConsole), kBytesConsoleCheck, std::size(kBytesConsoleCheck), false},
    {kPatchYara, std::size(kPatchYara), kBytesNop2, std::size(kBytesNop2), false},
    {kPatchProcessScan, std::size(kPatchProcessScan), kBytesNop3, std::size(kBytesNop3), false},
    {kPatchTrampolines, std::size(kPatchTrampolines), kBytesJmpShort, std::size(kBytesJmpShort), true},
    {kPatchNop6, std::size(kPatchNop6), kBytesNop6, std::size(kBytesNop6), false},
    {kPatchJmpShort, std::size(kPatchJmpShort), kBytesJmpShort, std::size(kBytesJmpShort), true},
};

static size_t ApplyClientPatches(HANDLE process, DWORD pid, const ProgressFn& progress)
{
    auto report = [&progress](const std::string& line) {
        if (progress)
            progress(line);
    };

    wchar_t exe_path[MAX_PATH * 2]{};
    DWORD exe_path_size = static_cast<DWORD>(std::size(exe_path));
    if (!QueryFullProcessImageNameW(process, 0, exe_path, &exe_path_size) ||
        wcsstr(exe_path, L"version-52ce6b53b208434f") == nullptr)
    {
        report("Client patches skipped: unsupported client build.");
        return 0;
    }

    // The Leaf patch RVAs are relative to RobloxPlayerBeta.dll (loaded when
    // joining a game), not the .exe. Patching the .exe corrupts unrelated
    // instructions (crash at exe+0xD17219 from the patch at exe+0xD1721E).
    uintptr_t base = 0;
    for (int attempt = 0; attempt < 8 && base == 0; ++attempt)
    {
        std::string lookup_error;
        if (!FindRemoteModuleBase(pid, L"RobloxPlayerBeta.dll", base, lookup_error) || base == 0)
        {
            base = 0;
            Sleep(250);
        }
    }
    if (base == 0)
    {
        // On this client build RobloxPlayerBeta.dll is never loaded (absent
        // from the module list in menu and in-game), so the Leaf patch set
        // has no target module here; skip instead of skipping forever.
        report("Client patches skipped: RobloxPlayerBeta.dll not found in this client build.");
        return 0;
    }

    uint32_t size_of_image = 0;
    {
        uint32_t e_lfanew = 0;
        SIZE_T read = 0;
        if (!ReadProcessMemory(process, reinterpret_cast<const void*>(base + 0x3C), &e_lfanew, sizeof(e_lfanew), &read) ||
            read != sizeof(e_lfanew) || e_lfanew == 0 || e_lfanew >= 0x1000)
            return 0;
        uint32_t signature = 0;
        if (!ReadProcessMemory(process, reinterpret_cast<const void*>(base + e_lfanew), &signature, sizeof(signature), &read) ||
            read != sizeof(signature) || signature != 0x4550)
            return 0;
        if (!ReadProcessMemory(process, reinterpret_cast<const void*>(base + e_lfanew + 24 + 56), &size_of_image,
                               sizeof(size_of_image), &read) ||
            read != sizeof(size_of_image) || size_of_image == 0)
            return 0;
    }

    // Suspend the client's threads while patching so no thread executes a
    // half-written instruction sequence (same ordering as the reference).
    // Fail closed when the snapshot cannot be taken: patching unsuspended
    // threads risks torn instruction execution.
    std::vector<HANDLE> suspended_threads;
    {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, pid);
        if (snapshot == INVALID_HANDLE_VALUE)
        {
            report("Client patches skipped: thread snapshot failed.");
            return 0;
        }
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        const DWORD self_tid = GetCurrentThreadId();
        if (Thread32First(snapshot, &entry))
        {
            do
            {
                if (entry.th32OwnerProcessID != pid || entry.th32ThreadID == self_tid)
                    continue;
                HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
                if (thread != nullptr)
                {
                    if (SuspendThread(thread) != static_cast<DWORD>(-1))
                        suspended_threads.push_back(thread);
                    else
                        CloseHandle(thread);
                }
            } while (Thread32Next(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }

    size_t applied = 0;
    size_t skipped = 0;
    size_t total = 0;
    for (const ClientPatchSet& patch : kClientPatches)
    {
        total += patch.count;
        for (size_t i = 0; i < patch.count; ++i)
        {
            const uint32_t rva = patch.rvas[i];
            if (static_cast<uint64_t>(rva) + patch.len > size_of_image)
            {
                ++skipped;
                continue;
            }
            void* addr = reinterpret_cast<void*>(base + rva);
            uint8_t current[16]{};
            SIZE_T read = 0;
            if (!ReadProcessMemory(process, addr, current, patch.len, &read) || read != patch.len)
            {
                ++skipped;
                continue;
            }
            if (std::memcmp(current, patch.bytes, patch.len) == 0)
            {
                ++skipped;
                continue;
            }
            if (patch.require_jcc_rel8 && (current[0] < 0x70 || current[0] > 0x7F))
            {
                // EB sites must currently be Jcc rel8; anything else means
                // the RVA does not land on the intended instruction in this
                // build - writing EB there would corrupt it.
                ++skipped;
                continue;
            }
            DWORD old_protect = 0;
            if (!VirtualProtectEx(process, addr, patch.len, PAGE_EXECUTE_READWRITE, &old_protect))
            {
                ++skipped;
                continue;
            }
            SIZE_T written = 0;
            bool ok = WriteProcessMemory(process, addr, patch.bytes, patch.len, &written) && written == patch.len;
            DWORD tmp = 0;
            if (!VirtualProtectEx(process, addr, patch.len, old_protect, &tmp))
                ok = false;
            if (ok)
            {
                FlushInstructionCache(process, addr, patch.len);
                ++applied;
            }
            else
            {
                ++skipped;
            }
        }
    }
    for (HANDLE thread : suspended_threads)
    {
        ResumeThread(thread);
        CloseHandle(thread);
    }
    suspended_threads.clear();

    char line[160]{};
    snprintf(line, sizeof(line), "Client patches applied: %zu/%zu on RobloxPlayerBeta.dll (%zu skipped)", applied, total, skipped);
    report(line);
    return applied;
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
    if (!ParseExportRva(pe_image, "Aurion_emu_attach", export_rva, export_error) &&
        !ParseExportRva(pe_image, "orion_emu_attach", export_rva, export_error))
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
    {
        wchar_t image_path[MAX_PATH * 2]{};
        DWORD image_size = static_cast<DWORD>(std::size(image_path));
        if (!QueryFullProcessImageNameW(process, 0, image_path, &image_size) ||
            wcsstr(image_path, L"RobloxPlayerBeta.exe") == nullptr)
        {
            result.error = "PID " + std::to_string(pid) + " is not a RobloxPlayerBeta.exe process.";
            CloseHandle(process);
            return result;
        }
    }
    report("Process handle opened for PID " + std::to_string(pid));

    ApplyClientPatches(process, pid, progress);

    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    const FARPROC load_library = kernel ? GetProcAddress(kernel, "LoadLibraryW") : nullptr;
    if (!load_library)
    {
        result.error = "LoadLibraryW is not resolvable in kernel32.dll";
        CloseHandle(process);
        return result;
    }
    const uintptr_t load_library_address = reinterpret_cast<uintptr_t>(load_library);
    const bool force_hijack = ForceThreadHijack();





    uintptr_t module_base = 0;
    std::wstring mapped_name = module_file_name;
    DWORD load_exit = 0;
    uint32_t hijack_error = 0;
    bool hijack_ran = false;
    bool load_timed_out = false;

    const auto try_load_from = [&](const std::wstring& local_path, const std::wstring& lookup_name) -> bool {
        const size_t path_bytes = (local_path.size() + 1) * sizeof(wchar_t);
        void* remote_path = VirtualAllocEx(process, nullptr, path_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!remote_path)
        {
            report("VirtualAllocEx failed: " + Win32ErrorText(GetLastError()));
            return false;
        }
        SIZE_T written = 0;
        if (!WriteProcessMemory(process, remote_path, local_path.c_str(), path_bytes, &written) ||
            written != path_bytes)
        {
            report("WriteProcessMemory failed: " + Win32ErrorText(GetLastError()));
            VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
            return false;
        }

        report("Calling LoadLibraryW in the remote process...");
        HANDLE load_thread = force_hijack ? nullptr
                                          : CreateRemoteThread(process, nullptr, 0,
                                                               ThreadStartFromAddress(load_library_address),
                                                               remote_path, 0, nullptr);
        bool thread_finished = force_hijack;
        bool remote_thread_failed = false;
        if (!force_hijack && !load_thread)
        {
            report("CreateRemoteThread failed: " + Win32ErrorText(GetLastError()) +
                   "; calling it on an existing thread...");
            remote_thread_failed = true;
        }
        if (load_thread)
        {
            const DWORD load_wait = WaitForSingleObject(load_thread, kLoadLibraryTimeoutMs);
            GetExitCodeThread(load_thread, &load_exit);
            CloseHandle(load_thread);
            result.loadThreadExit = load_exit;
            thread_finished = load_wait == WAIT_OBJECT_0;
        }




        std::string lookup_error;
        bool found = false;
        const auto lookup_module = [&]() {
            for (int attempt = 0; attempt < kModuleLookupAttempts; ++attempt)
            {
                if (FindRemoteModuleBase(pid, lookup_name, module_base, lookup_error))
                {
                    found = true;
                    return;
                }
                if (!lookup_error.empty())
                    return;
                Sleep(kModuleLookupDelayMs);
            }
        };
        if (thread_finished && !force_hijack)
            lookup_module();




        if (!found && (thread_finished || remote_thread_failed))
        {
            if (!remote_thread_failed)
            {
                char code[32]{};
                snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(load_exit));
                report("LoadLibraryW did not map " + Utf8FromWide(lookup_name) +
                       " (remote thread exit " + code + "); calling it on an existing thread...");
            }
            const RemoteCallOutcome outcome = CallOnExistingThread(
                process, pid, load_library_address, reinterpret_cast<uint64_t>(remote_path), 0, 0,
                kLoadLibraryTimeoutMs, true);
            if (!outcome.error.empty())
                report(outcome.error);
            hijack_ran = outcome.completed;
            hijack_error = outcome.lastError;
            if (outcome.completed && outcome.returnValue != 0)
            {
                result.loadThreadExit = 0;
                lookup_module();
            }
            else if (outcome.completed)
            {
                report("LoadLibraryW on the existing thread returned NULL (" +
                       Win32ErrorText(hijack_error) + ").");
            }
        }

        if (!thread_finished && !remote_thread_failed)
        {



            load_timed_out = true;
            VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
            return false;
        }
        VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
        return found;
    };



    {
        wchar_t localAppData[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH) > 0 && localAppData[0])
        {
            for (const wchar_t* suffix : {L"\\Aurion", L"\\Orion"})
            {
                const std::wstring flagDir = std::wstring(localAppData) + suffix;
                CreateDirectoryW(flagDir.c_str(), nullptr);
                const std::wstring flagPath = flagDir + L"\\external-" + std::to_wstring(pid) + L".flag";
                HANDLE flag = CreateFileW(flagPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (flag != INVALID_HANDLE_VALUE)
                    CloseHandle(flag);
            }
        }
    }

    bool found = false;
    found = try_load_from(absolute_path, module_file_name);





    bool exe_dir_retry_ran = false;
    if (!found && !load_timed_out)
    {
        wchar_t exe_path[MAX_PATH * 2]{};
        DWORD exe_path_size = static_cast<DWORD>(std::size(exe_path));
        if (QueryFullProcessImageNameW(process, 0, exe_path, &exe_path_size))
        {
            const std::wstring exe_full(exe_path, exe_path_size);
            const size_t slash = exe_full.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
            {
                const std::wstring exe_dir = exe_full.substr(0, slash);
                const std::wstring copy_name = L"m" + std::to_wstring(pid) + L"-" +
                                               std::to_wstring(GetTickCount64()) + L".dll";
                const std::wstring copy_path = exe_dir + L"\\" + copy_name;
                if (CopyFileW(absolute_path.c_str(), copy_path.c_str(), FALSE))
                {
                    report("Staged path did not load; retrying from " + Utf8FromWide(copy_path) + "...");
                    exe_dir_retry_ran = true;
                    found = try_load_from(copy_path, copy_name);
                    if (!found)
                        DeleteFileW(copy_path.c_str());
                    else
                        mapped_name = copy_name;
                }
                else
                {
                    report("Could not copy Module.dll into the target directory: " +
                           Win32ErrorText(GetLastError()));
                }
            }
        }
    }



    if (load_timed_out)
    {
        result.error = "Timed out waiting for LoadLibraryW inside PID " + std::to_string(pid) +
                       " (the loader thread may still be running).";
        CloseHandle(process);
        return result;
    }

    if (!found)
    {
        if (hijack_ran)
        {
            result.error = "LoadLibraryW returned NULL inside PID " + std::to_string(pid) + " (" +
                           Win32ErrorText(hijack_error) +
                           "). A dependency is missing, or the DLL is blocked by the target process.";
        }
        else
        {
            char code[32]{};
            snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(load_exit));
            result.error = "LoadLibraryW did not map " + Utf8FromWide(module_file_name) + " (thread exit code " + code +
                           "). The DLL may be built for another Roblox version or blocked by the target process.";
        }
        if (exe_dir_retry_ran)
            result.error += " Retried from the Roblox directory with the same result.";
        CloseHandle(process);
        return result;
    }
    result.moduleLoaded = true;
    result.moduleBase = module_base;
    {
        char line[128]{};
        snprintf(line, sizeof(line), "%s mapped at 0x%llX", Utf8FromWide(mapped_name).c_str(),
                 static_cast<unsigned long long>(module_base));
        report(line);
    }

    report("Calling Aurion_emu_attach in the remote process...");
    const uintptr_t attach_address = module_base + export_rva;
    DWORD attach_exit = 0;
    bool attach_finished = false;
    HANDLE attach_thread = force_hijack ? nullptr
                                        : CreateRemoteThread(process, nullptr, 0,
                                                             ThreadStartFromAddress(attach_address), nullptr, 0,
                                                             nullptr);
    if (attach_thread)
    {
        const DWORD attach_wait = WaitForSingleObject(attach_thread, kAttachTimeoutMs);
        GetExitCodeThread(attach_thread, &attach_exit);
        CloseHandle(attach_thread);
        attach_finished = attach_wait == WAIT_OBJECT_0;
    }
    result.attachThreadExit = attach_exit;




    if (force_hijack || !attach_thread)
    {
        report("Aurion_emu_attach thread did not run; calling it on an existing thread...");
        const RemoteCallOutcome outcome =
            CallOnExistingThread(process, pid, attach_address, 0, 0, 0, kAttachTimeoutMs);
        if (!outcome.error.empty())
            report(outcome.error);
        if (outcome.completed)
        {
            attach_exit = static_cast<DWORD>(outcome.returnValue);
            attach_finished = true;
            result.attachThreadExit = attach_exit;
        }
    }

    if (!attach_finished)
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
