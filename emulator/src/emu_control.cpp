#include "emu_control.hpp"
#include "config.hpp"
#include "detlog.hpp"
#include "profile.hpp"
#include "state.hpp"
#include "win.hpp"

#include <cstring>

namespace emu_control {

namespace {



constexpr const char* K_CONSOLE_FLAG = "debug_console";

const runtime::emu_api::FlagInfo* find_flag(const char* name) {
    const runtime::emu_api::FlagInfo* table = config::flag_table();
    const size_t count = config::flag_count();
    for (size_t i = 0; i < count; ++i) {
        if (table[i].name && std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}

int api_flag_get(const char* name) {
    if (!name) return runtime::emu_api::FLAG_UNKNOWN;
    const runtime::emu_api::FlagInfo* flag = find_flag(name);
    if (!flag) return runtime::emu_api::FLAG_UNKNOWN;
    return config::flag_get(flag->mask) ? 1 : 0;
}

int api_flag_set(const char* name, int value) {
    if (!name) return runtime::emu_api::FLAG_UNKNOWN;
    const runtime::emu_api::FlagInfo* flag = find_flag(name);
    if (!flag) return runtime::emu_api::FLAG_UNKNOWN;

    const bool on = value != 0;
    config::flag_assign(flag->mask, on);
    if (std::strcmp(flag->name, K_CONSOLE_FLAG) == 0) {
        detlog::console_request(on ? 1 : 0);
    }
    return flag->effect == runtime::emu_api::Effect::NextAttach ? runtime::emu_api::FLAG_NEXT_ATTACH
                                                             : runtime::emu_api::FLAG_LIVE;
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

runtime::emu_api::Api build_api() {
    runtime::emu_api::Api table{};
    table.version = runtime::emu_api::VERSION;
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

const runtime::emu_api::Api* api() {
    static const runtime::emu_api::Api kApi = build_api();
    return &kApi;
}

bool attach(void* module) {
    if (!module) return false;
    HMODULE handle = static_cast<HMODULE>(module);
    auto fn = reinterpret_cast<runtime::emu_api::AttachFn>(GetProcAddress(handle, runtime::emu_api::ATTACH_EXPORT));
    if (!fn) return false;
    fn(api());
    return true;
}

}
