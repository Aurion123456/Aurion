#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace util {

namespace {

constexpr size_t CHUNK = 0x100000;

size_t bounded(uint8_t* at, size_t remaining) {
    MEMORY_BASIC_INFORMATION mbi{};
    SIZE_T got = VirtualQuery(at, &mbi, sizeof(mbi));
    if (got != sizeof(mbi) || mbi.State != MEM_COMMIT || mbi.RegionSize == 0) {
        return std::min(CHUNK, remaining);
    }
    uintptr_t start = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    uintptr_t end = start + mbi.RegionSize;
    uintptr_t here = reinterpret_cast<uintptr_t>(at);
    if (here < start || here >= end) {
        return std::min(CHUNK, remaining);
    }
    return std::min({end - here, CHUNK, remaining});
}

}

bool write_chunk_guarded(uint8_t* at, const uint8_t* src, size_t len, DWORD prot, DWORD& old_out) {
    DWORD old = 0;
    if (!VirtualProtect(at, len, PAGE_READWRITE, &old)) {
        old_out = old;
        return false;
    }
    if ((old & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0) {
        DWORD tmp = 0;
        if (!VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &tmp)) {
            old_out = old;
            return false;
        }
    }
    bool copied = false;
    __try {
        std::memcpy(at, src, len);
        copied = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        copied = false;
    }
    if (copied && !FlushInstructionCache(GetCurrentProcess(), at, len))
        copied = false;
    DWORD tmp = 0;
    const DWORD final_prot = copied ? prot : old;
    if (!VirtualProtect(at, len, final_prot, &tmp))
        copied = false;
    old_out = old;
    return copied;
}

bool copy_guarded(uint8_t* dst, const uint8_t* src, size_t len) {
    __try {
        std::memcpy(dst, src, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool wr_impl(uint8_t* dst, const uint8_t* src, size_t len, DWORD prot) {
    std::vector<uint8_t> backup;
    try {
        backup.resize(len);
    } catch (...) {
        return false;
    }
    struct Written {
        size_t off;
        size_t len;
        DWORD old_prot;
    };
    std::vector<Written> written;
    size_t done = 0;
    while (done < len) {
        uint8_t* at = dst + done;
        size_t part = bounded(at, len - done);
        if (!copy_guarded(backup.data() + done, at, part)) {
            part = 0;
        }
        DWORD old = 0;
        if (part == 0 || !write_chunk_guarded(at, src + done, part, prot, old)) {
            for (size_t k = written.size(); k-- > 0;) {
                DWORD ignored = 0;
                write_chunk_guarded(dst + written[k].off, backup.data() + written[k].off, written[k].len,
                                    written[k].old_prot, ignored);
            }
            return false;
        }
        written.push_back(Written{done, part, old});
        done += part;
    }
    return true;
}

bool wr(uint8_t* dst, const uint8_t* src, size_t len, DWORD prot) {
    if (!dst || !src || len == 0) return false;
    return wr_impl(dst, src, len, prot);
}

bool wr_zero(uint8_t* dst, size_t len, DWORD prot) {
    if (len == 0) return true;
    if (!dst) return false;
    std::vector<uint8_t> zeros_full;
    try {
        zeros_full.assign(len, 0);
    } catch (...) {
        return false;
    }
    return wr_impl(dst, zeros_full.data(), len, prot);
}

bool poke(void* slot, const uint8_t* bytes, size_t len) {
    if (!slot || !bytes || len == 0) return false;
    DWORD old = 0;
    if (!VirtualProtect(slot, len, PAGE_READWRITE, &old)) {
        return false;
    }
    bool copied = false;
    __try {
        std::memcpy(slot, bytes, len);
        copied = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        copied = false;
    }
    DWORD tmp = 0;
    const bool restored = VirtualProtect(slot, len, old, &tmp) != 0;
    return copied && restored;
}

std::array<uint8_t, 12> jmp_abs(const void* target) {
    std::array<uint8_t, 12> out{};
    out[0] = 0x48;
    out[1] = 0xB8;
    uint64_t addr = reinterpret_cast<uintptr_t>(target);
    std::memcpy(&out[2], &addr, 8);
    out[10] = 0xFF;
    out[11] = 0xE0;
    return out;
}

bool jmp_rel(uint8_t* site, const void* target, DWORD prot) {
    int64_t rel = static_cast<int64_t>(reinterpret_cast<uintptr_t>(target)) -
                  (static_cast<int64_t>(reinterpret_cast<uintptr_t>(site)) + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) {
        return false;
    }
    uint8_t bytes[12];
    std::memset(bytes, 0x90, sizeof(bytes));
    bytes[0] = 0xE9;
    int32_t disp = static_cast<int32_t>(rel);
    std::memcpy(&bytes[1], &disp, 4);
    return wr(site, bytes, sizeof(bytes), prot);
}

bool cfg(void* ptr) {
    using SetTargetsFn = BOOL(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, PCFG_CALL_TARGET_INFO);
    static std::atomic<void*> s_set_targets{nullptr};

    if (!ptr) return false;

    void* fn = s_set_targets.load(std::memory_order_acquire);
    if (!fn) {
        HMODULE kb = GetModuleHandleA("kernelbase.dll");
        if (kb) {
            fn = reinterpret_cast<void*>(GetProcAddress(kb, "SetProcessValidCallTargets"));
            if (fn) {
                s_set_targets.store(fn, std::memory_order_release);
            }
        }
    }

    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    uintptr_t mask = static_cast<uintptr_t>(info.dwPageSize) - 1;
    uintptr_t u = reinterpret_cast<uintptr_t>(ptr);
    uintptr_t page = u & ~mask;
    uintptr_t slot = u & ~static_cast<uintptr_t>(0x0F);

    CFG_CALL_TARGET_INFO target{};
    target.Offset = slot - page;
    target.Flags = CFG_CALL_TARGET_VALID;

    BOOL ok = FALSE;
    if (fn) {
        ok = reinterpret_cast<SetTargetsFn>(fn)(GetCurrentProcess(), reinterpret_cast<PVOID>(page), mask + 1, 1,
                                                &target);
    }

    PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY policy{};
    BOOL query =
        GetProcessMitigationPolicy(GetCurrentProcess(), ProcessControlFlowGuardPolicy, &policy, sizeof(policy));
    return !fn || !query || (policy.EnableControlFlowGuard == 0) || (ok != FALSE);
}

std::vector<wchar_t> path(const wchar_t* dir, size_t dir_len, const wchar_t* name, size_t name_len) {
    std::vector<wchar_t> out;
    if (!name || name_len == 0) return out;
    size_t n_end = 0;
    while (n_end < name_len && name[n_end] != L'\0')
        ++n_end;
    if (n_end == 0) return out;

    size_t d_end = 0;
    if (dir && dir_len > 0) {
        while (d_end < dir_len && dir[d_end] != L'\0')
            ++d_end;
    }

    out.reserve(d_end + 1 + n_end + 1);
    if (d_end > 0) {
        out.insert(out.end(), dir, dir + d_end);
        if (dir[d_end - 1] != L'\\') {
            out.push_back(L'\\');
        }
    }
    out.insert(out.end(), name, name + n_end);
    out.push_back(L'\0');
    return out;
}

}
