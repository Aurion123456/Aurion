#pragma once

#include <cstdint>

namespace violation {

struct Snapshot {
    bool ctx_found = false;
    uintptr_t script_context = 0;


    bool lua_ok = false;
    uint32_t lua_flags[2]{};
    uint32_t default_vm_bits = 0;
    uint32_t roblox_vm_bits = 0;
    uint32_t ping_mask = 0;
    uint32_t state_mode = 0;
    uint32_t fixes_applied = 0;
    uint32_t active_contexts = 0;


    char ssid[37]{};
    uint64_t place_id = 0;
    bool hb_found = false;
    uintptr_t hb_job = 0;
    int64_t hb_seq = 0;
    bool hb_seq_known = false;
    double hb_int_ms = 0.0;
    bool hb_int_known = false;
    double hb_last_s = 0.0;
    bool hb_last_known = false;
};

void spawn();
void snapshot(Snapshot& out);


bool refresh(uintptr_t base, Snapshot& out);
bool from_heartbeat_job(uintptr_t base, uintptr_t& ctx_out);
bool from_arbiter(uintptr_t base, uintptr_t& ctx_out);

}
