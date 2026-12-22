#pragma once
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/scheduler/scheduler.hpp"
#include "utils/utils.hpp"

#include <Windows.h>

#include <atomic>
#include <thread>

namespace TpHandler
{
inline std::atomic<bool> g_running{false};

inline void Initialize()
{
    if (g_running.exchange(true))
        return;

    try
    {
        std::thread(
            []()
            {
#ifdef _DEBUG
                OutputDebugStringA("[Isaeva] TpHandler: starting\n");
#endif
                // Scope guard: g_running must drop back to false when the loop
                // returns, or the handler can never be started again this session.
                struct RunningReset
                {
                    ~RunningReset()
                    {
                        g_running.store(false, std::memory_order_release);
                    }
                } reset;

                LOG_INFO("TpHandler", "Starting TeleportHandler...");

                try
                {
                    task_scheduler::TeleportHandler();
                }
                catch (...)
                {
                    LOG_INFO("TpHandler", "TeleportHandler exited via exception.");
                }
            })
            .detach();
    }
    catch (...)
    {
        g_running.store(false, std::memory_order_release);
        LOG_INFO("TpHandler", "Failed to start TeleportHandler thread.");
    }
}
} // namespace TpHandler
