#include "yielding.hpp"

#include "log.hpp"
#include "execution.hpp"
#include "globals.hpp"
#include "scheduler.hpp"

#include <lgc.h>
#include <lualib.h>

#include <condition_variable>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

static void SehInvoke(const std::function<void()>& fn)
{
    __try
    {
        fn();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        LOGF("Yielding", "Resume callback raised exception 0x%08lX", GetExceptionCode());
    }
}

namespace
{
class YieldWorkerPool
{
  public:
    void Enqueue(std::function<void()> work)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_started)
            {
                m_started = true;
                for (int i = 0; i < 8; ++i)
                    m_workers.emplace_back([this]() { WorkerLoop(); });
            }
            m_queue.push(std::move(work));
        }
        m_cv.notify_one();
    }

  private:
    void WorkerLoop()
    {
        for (;;)
        {
            std::function<void()> work;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cv.wait(lock, [this]() { return !m_queue.empty(); });
                work = std::move(m_queue.front());
                m_queue.pop();
            }
            SehInvoke(work);
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::queue<std::function<void()>> m_queue;
    std::vector<std::thread> m_workers;
    bool m_started = false;
};

YieldWorkerPool& YieldPool()
{



    static YieldWorkerPool* pool = new YieldWorkerPool();
    return *pool;
}
}




std::atomic<uint64_t> g_LastUserScriptActivityMs{0};
std::atomic<uint32_t> g_ActiveYieldResumptions{0};

void Yielding::DecActiveResumptions()
{
    uint32_t cur = g_ActiveYieldResumptions.load(std::memory_order_acquire);
    while (cur != 0)
    {
        if (g_ActiveYieldResumptions.compare_exchange_weak(cur, cur - 1, std::memory_order_acq_rel,
                                                          std::memory_order_acquire))
            return;
    }
}

void Yielding::DecActiveResumptionsBy(uint32_t n)
{
    uint32_t cur = g_ActiveYieldResumptions.load(std::memory_order_acquire);
    while (cur != 0)
    {
        const uint32_t next = n >= cur ? 0 : cur - n;
        if (g_ActiveYieldResumptions.compare_exchange_weak(cur, next, std::memory_order_acq_rel,
                                                          std::memory_order_acquire))
            return;
    }
}

void Yielding::RunYield()
{







    constexpr ULONGLONG kGcIntervalMs = 3000;
    constexpr ULONGLONG kActivityWindowMs = 5000;
    static ULONGLONG s_lastForcedGc = GetTickCount64();
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG lastActivity = g_LastUserScriptActivityMs.load(std::memory_order_acquire);
    const bool recentActivity =
        lastActivity != 0 && now >= lastActivity && (now - lastActivity) <= kActivityWindowMs;
    if (Shared::ExploitThread && Shared::ExploitThread->global)
    {
        auto* g = Shared::ExploitThread->global;

        if (g->GCthreshold != SIZE_MAX)
        {
            if (recentActivity && g->gcstate != GCSpause)
            {
                for (int s = 0; s < 8 && g->gcstate != GCSpause; ++s)
                    luaC_step(Shared::ExploitThread, false);
                if (g->gcstate == GCSpause)
                    s_lastForcedGc = now;
            }
            else if (recentActivity && now - s_lastForcedGc >= kGcIntervalMs)
            {
                g->GCthreshold = g->totalbytes;
                for (int s = 0; s < 8 && g->gcstate != GCSpause; ++s)
                    luaC_step(Shared::ExploitThread, false);
                if (g->gcstate == GCSpause)
                    s_lastForcedGc = now;
            }

            if (g->gcstate != GCSpause && now - s_lastForcedGc >= 30000)
            {
                s_lastForcedGc = now;
                const ULONGLONG start = GetTickCount64();
                luaC_fullgc(Shared::ExploitThread);
                const ULONGLONG took = GetTickCount64() - start;
                if (took >= 50)
                    LOGF("Yielding", "periodic GC took %llu ms", took);
            }
        }
    }
    std::queue<std::function<void()>> batch;
    {
        std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
        if (Shared::YieldQueue.empty())
            return;
        batch.swap(Shared::YieldQueue);
    }

    while (!batch.empty())
    {
        SehInvoke(batch.front());
        batch.pop();
    }
}

int Yielding::YieldExecution(lua_State* L, const std::function<Yielded()>& YieldingClosure)
{
    Execution::RecordYield(L);
    const uint64_t Generation = Shared::StateGeneration.load(std::memory_order_acquire);
    lua_State* const ExpectedOwner = Shared::ExploitThread;


    const uintptr_t ScriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);
    if (!ScriptContext)
        luaL_error(L, "cannot yield without the active ScriptContext");
    lua_pushthread(L);
    int YieldedThreadRef = lua_ref(L, -1);
    lua_pop(L, 1);

    g_LastUserScriptActivityMs.store(GetTickCount64(), std::memory_order_release);
    g_ActiveYieldResumptions.fetch_add(1, std::memory_order_acq_rel);

    YieldPool().Enqueue(
        [=]()
        {
            Yielded ResumeFunction = YieldingClosure();
            if (Generation != Shared::StateGeneration.load(std::memory_order_acquire) ||
                Shared::ExploitThread != ExpectedOwner)
            {
                std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
                Shared::YieldQueue.emplace(
                    [=]() -> void
                    {
                        lua_unref(L, YieldedThreadRef);
                        DecActiveResumptions();
                    });
                return;
            }

            {
                std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
                Shared::YieldQueue.emplace(
                    [=]() -> void
                    {
                        if (Generation != Shared::StateGeneration.load(std::memory_order_acquire))
                        {
                            lua_unref(L, YieldedThreadRef);
                            DecActiveResumptions();
                            return;
                        }
                        if (Shared::ExploitThread != ExpectedOwner)
                        {
                            lua_unref(L, YieldedThreadRef);
                            DecActiveResumptions();
                            return;
                        }
                        RBX::LiveThreadRef YieldingLuaThreadObject{};
                        YieldingLuaThreadObject.thread = L;
                        YieldingLuaThreadObject.thread_ref = YieldedThreadRef;
                        RBX::LiveThreadRef* YieldingLuaThread = &YieldingLuaThreadObject;

                        RBX::debugger_result_t YieldState{};

                        int Results = 0;
                        __try
                        {
                            Results = ResumeFunction(L);
                        }
                        __except (EXCEPTION_EXECUTE_HANDLER)
                        {
                            LOGF("Yielding", "Resume body raised 0x%08lX; resuming with error", GetExceptionCode());
                            lua_pushstring(L, "yielding: resume callback raised a native exception");
                            Results = 1;
                        }

                        Roblox::ScriptContextResume(ScriptContext + Offsets::ExtraSpace::ScriptContextToResume,
                                                    &YieldState, &YieldingLuaThread, Results, false, nullptr);

                        lua_unref(L, YieldedThreadRef);
                        DecActiveResumptions();
                        g_LastUserScriptActivityMs.store(GetTickCount64(), std::memory_order_release);
                    });
            }
        });

    return lua_yield(L, NULL);
}
