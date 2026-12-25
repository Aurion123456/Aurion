#include "core/emulator/emu_bridge.hpp"

#include "core/diagnostics/log.hpp"

#include <atomic>

namespace EmuBridge
{
namespace
{
// Written once on the emulator's loader thread, read from the script thread.
std::atomic<const aurion::emu_api::Api*> g_api{nullptr};
} // namespace

void Attach(const aurion::emu_api::Api* api)
{
    if (!api)
        return;
    if (api->version != aurion::emu_api::VERSION)
    {
        LOGF("EmuBridge", "attach rejected: abi %u != %u", api->version, aurion::emu_api::VERSION);
        return;
    }
    if (!api->flags || api->flag_count == 0 || !api->flag_get || !api->flag_set)
    {
        LOGF("EmuBridge", "attach rejected: incomplete table");
        return;
    }
    g_api.store(api, std::memory_order_release);
    LOGF("EmuBridge", "attached: build=%s flags=%u", api->build ? api->build : "?", api->flag_count);
}

const aurion::emu_api::Api* Api()
{
    return g_api.load(std::memory_order_acquire);
}

} // namespace EmuBridge
