#include "emu_control.hpp"
#include "config.hpp"
#include "detlog.hpp"
#include "profile.hpp"
#include "state.hpp"
#include "win.hpp"

#include <atomic>
#include <cstring>

namespace emu_control {

namespace {



constexpr const char* K_CONSOLE_FLAG = "debug_console";

const aurion::emu_api::FlagInfo* find_flag(const char* name) {
    const aurion::emu_api::FlagInfo* table = config::flag_table();
    const size_t count = config::flag_count();
    for (size_t i = 0; i < count; ++i) {
        if (table[i].name && std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}

int api_flag_get(const char* name) {
    if (!name) return aurion::emu_api::FLAG_UNKNOWN;
    const aurion::emu_api::FlagInfo* flag = find_flag(name);
    if (!flag) return aurion::emu_api::FLAG_UNKNOWN;
    return config::flag_get(flag->mask) ? 1 : 0;
}

std::atomic<uint64_t> g_pending_pack{0};

void apply_pending_flags() {
    const uint64_t pack = g_pending_pack.exchange(0, std::memory_order_acq_rel);
    const uint32_t mask = static_cast<uint32_t>(pack >> 32);
    const uint32_t value = static_cast<uint32_t>(pack);
    if (mask == 0) return;
    const aurion::emu_api::FlagInfo* table = config::flag_table();
    const size_t count = config::flag_count();
    if (!table) return;
    for (size_t i = 0; i < count; ++i) {
        if ((mask & table[i].mask) != 0)
            config::flag_assign(table[i].mask, (value & table[i].mask) != 0);
    }
}

int api_flag_set(const char* name, int value) {
    if (!name) return aurion::emu_api::FLAG_UNKNOWN;
    const aurion::emu_api::FlagInfo* flag = find_flag(name);
    if (!flag) return aurion::emu_api::FLAG_UNKNOWN;

    const bool on = value != 0;
    if (flag->effect == aurion::emu_api::Effect::NextAttach) {
        uint64_t cur = g_pending_pack.load(std::memory_order_acquire);
        for (;;) {
            uint32_t mask = static_cast<uint32_t>(cur >> 32);
            uint32_t val = static_cast<uint32_t>(cur);
            mask |= flag->mask;
            val = on ? (val | flag->mask) : (val & ~flag->mask);
            const uint64_t next = (static_cast<uint64_t>(mask) << 32) | val;
            if (g_pending_pack.compare_exchange_weak(cur, next, std::memory_order_acq_rel,
                                                    std::memory_order_acquire))
                break;
        }
        return aurion::emu_api::FLAG_NEXT_ATTACH;
    }
    config::flag_assign(flag->mask, on);
    if (std::strcmp(flag->name, K_CONSOLE_FLAG) == 0) {
        detlog::console_request(on ? 1 : 0);
    }
    return aurion::emu_api::FLAG_LIVE;
}

uint32_t api_seed() {
    return state::seed();
}

int api_seed_set(const char* profile) {
    return config::seed_set(profile);
}

int api_console(int open) {
    return detlog::console_request(open);
}

int api_status(char* out, uint32_t cap) {
    if (!out) return -1;
    return detlog::status_text(out, static_cast<size_t>(cap));
}

const char* api_module_status() {
    return detlog::module_status();
}

aurion::emu_api::Api build_api() {
    aurion::emu_api::Api table{};
    table.version = aurion::emu_api::VERSION;
    table.flag_count = static_cast<uint32_t>(config::flag_count());
    table.flags = config::flag_table();
    table.flag_get = api_flag_get;
    table.flag_set = api_flag_set;
    table.seed = api_seed;
    table.seed_set = api_seed_set;
    table.console = api_console;
    table.status = api_status;
    table.build = profile::CLIENT_BUILD;
    table.module_status = api_module_status;
    return table;
}

}

const aurion::emu_api::Api* api() {
    static const aurion::emu_api::Api kApi = build_api();
    return &kApi;
}

bool attach(void* module) {
    if (!module) return false;
    HMODULE handle = static_cast<HMODULE>(module);
    auto fn = reinterpret_cast<aurion::emu_api::AttachFn>(GetProcAddress(handle, aurion::emu_api::ATTACH_EXPORT));
    if (!fn) return false;
    apply_pending_flags();
    fn(api());
    return true;
}

}
