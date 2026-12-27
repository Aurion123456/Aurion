#include "emu_bridge.hpp"

#include "log.hpp"

#include <atomic>

namespace EmuBridge
{
namespace
{

std::atomic<const runtime::emu_api::Api*> g_api{nullptr};
}

void Attach(const runtime::emu_api::Api* api)
{
    if (!api)
        return;
    if (api->version != runtime::emu_api::VERSION)
    {
        LOGF("EmuBridge", "attach rejected: abi %u != %u", api->version, runtime::emu_api::VERSION);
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

const runtime::emu_api::Api* Api()
{
    return g_api.load(std::memory_order_acquire);
}

}
