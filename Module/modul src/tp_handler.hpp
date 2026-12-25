#pragma once
#include "log.hpp"
#include "globals.hpp"
#include "scheduler.hpp"
#include "utils.hpp"

#include <Windows.h>

#include <atomic>
#include <thread>

namespace TpHandler
{
inline void Initialize()
{
    static std::atomic<bool> running{false};
    if (running.exchange(true))
        return;

    std::thread(
        []()
        {
#ifdef _DEBUG
            OutputDebugStringA("[Aurion] TPHandler: starting\n");
#endif
            LOG_INFO("TPHandler", "Starting TPHandler...");

            task_scheduler::TeleportHandler();
        })
        .detach();
}
} // namespace TpHandler
