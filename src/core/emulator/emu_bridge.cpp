#include "core/emulator/emu_bridge.hpp"

#include "core/diagnostics/log.hpp"

#include <atomic>

namespace EmuBridge
{
namespace
{
// Written once on the emulator's loader thread, read from the script thread.
std::atomic<const Aurion::emu_api::Api*> g_api{nullptr};
} // namespace

void Attach(const Aurion::emu_api::Api* api)
{
    if (!api)
        return;
    if (api->version != Aurion::emu_api::VERSION)
    {
        LOGF("EmuBridge", "attach rejected: abi %u != %u", api->version, Aurion::emu_api::VERSION);
        return;
    }
    // console and seed_set are dereferenced unconditionally by the settings UI;
    // reject partial tables instead of letting a click jump through null.
    constexpr uint32_t kMaxFlags = 1024;
    if (!api->flags || api->flag_count == 0 || api->flag_count > kMaxFlags || !api->flag_get || !api->flag_set ||
        !api->console || !api->seed_set)
    {
        LOGF("EmuBridge", "attach rejected: incomplete table");
        return;
    }
    const Aurion::emu_api::Api* existing = g_api.load(std::memory_order_acquire);
    if (existing && existing != api)
    {
        LOGF("EmuBridge", "attach ignored: a different emulator table is already registered");
        return;
    }
    g_api.store(api, std::memory_order_release);
    LOGF("EmuBridge", "attached: build=%s flags=%u", api->build ? api->build : "?", api->flag_count);
}

const Aurion::emu_api::Api* Api()
{
    return g_api.load(std::memory_order_acquire);
}

} // namespace EmuBridge
