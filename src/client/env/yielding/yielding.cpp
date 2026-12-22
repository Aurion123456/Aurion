#include "client/env/yielding/yielding.hpp"

#include "core/diagnostics/log.hpp"
#include "core/execution/execution.hpp"
#include "core/globals.hpp"
#include "core/scheduler/scheduler.hpp"

#include <lgc.h>
#include <lualib.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>

namespace
{
// Fixed pool: one detached thread per yield let a script that yields in a
// loop (HttpGet in a while-true) create hundreds of OS threads, each holding
// a copy of its closure and a registry ref. Four workers keep the async
// network/file work overlapped without unbounded thread creation, and the
// pending ceiling turns overload into a Lua error instead of a thread storm.
constexpr std::size_t kWorkerCount = 4;
constexpr std::size_t kPendingJobCeiling = 64;

std::mutex g_poolMutex;
std::condition_variable g_poolCv;
std::condition_variable g_poolIdleCv;
std::deque<std::function<void()>> g_jobs;
std::vector<std::thread> g_workers;
std::size_t g_activeJobs = 0;
bool g_poolStop = false;

void QueueResume(lua_State* L, uint64_t Generation, int YieldedThreadRef, uintptr_t ScriptContext,
                 bool WorkOk, Yielded ResumeFunction);

// Workers run only the C++ half of a yield (network, filesystem, compiler).
// They never touch a lua_State*: the resume is packaged as a plain closure and
// executed by RunYield on the game thread.
void WorkerLoop()
{
    for (;;)
    {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(g_poolMutex);
            g_poolCv.wait(lock, [] { return g_poolStop || !g_jobs.empty(); });
            if (g_jobs.empty())
            {
                if (g_poolStop)
                    return;
                continue;
            }
            job = std::move(g_jobs.front());
            g_jobs.pop_front();
            ++g_activeJobs;
        }
        try
        {
            job();
        }
        catch (...)
        {
            LOGF("Yielding", "yield worker job raised; dropping its result");
        }
        {
            std::lock_guard<std::mutex> lock(g_poolMutex);
            if (g_activeJobs > 0)
                --g_activeJobs;
            if (g_activeJobs == 0)
                g_poolIdleCv.notify_all();
        }
    }
}

bool SubmitJob(std::function<void()> job)
{
    std::lock_guard<std::mutex> lock(g_poolMutex);
    if (g_poolStop || g_jobs.size() >= kPendingJobCeiling)
        return false;
    if (g_workers.empty())
    {
        try
        {
            g_workers.reserve(kWorkerCount);
            for (std::size_t i = 0; i < kWorkerCount; ++i)
                g_workers.emplace_back(WorkerLoop);
        }
        catch (...)
        {
            LOGF("Yielding", "yield pool started only %zu of %zu workers", g_workers.size(), kWorkerCount);
        }
        if (g_workers.empty())
            return false;
    }
    try
    {
        g_jobs.push_back(std::move(job));
    }
    catch (...)
    {
        LOGF("Yielding", "Could not queue yield job (allocation failed)");
        return false;
    }
    g_poolCv.notify_one();
    return true;
}

// A yielded thread that is never resumed still owns its registry slot. The
// unref must run on the game thread against the state that created the ref,
// so it rides the same queue as resumes and no-ops once that state's
// generation is gone (the slot dies with the state).
void QueueThreadRefRelease(lua_State* L, int ref, uint64_t generation)
{
    if (!L || ref < 0)
        return;
    std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
    Shared::YieldQueue.emplace(
        [L, ref, generation]
        {
            if (generation != Shared::StateGeneration.load())
                return;
            lua_unref(L, ref);
        });
}

void SehInvoke(const std::function<void()>& fn)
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

// Queues a resume for a yielded Lua thread. Safe to call from any worker:
// if the DataModel state was torn down while the work was in flight, the
// registry anchor is handed back to the stale-state release queue instead of
// resuming a thread from the dying global_State.
void QueueResume(lua_State* L, uint64_t Generation, int YieldedThreadRef, uintptr_t ScriptContext,
                 bool WorkOk, Yielded ResumeFunction)
{
    if (Generation != Shared::StateGeneration.load())
    {
        QueueThreadRefRelease(L, YieldedThreadRef, Generation);
        return;
    }

    std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
    Shared::YieldQueue.emplace(
        [L, Generation, YieldedThreadRef, ScriptContext, WorkOk, ResumeFunction = std::move(ResumeFunction)]() -> void
        {
            if (Generation != Shared::StateGeneration.load())
                return;
            RBX::LiveThreadRef YieldingLuaThreadObject{};
            YieldingLuaThreadObject.thread = L;
            YieldingLuaThreadObject.thread_ref = YieldedThreadRef;
            RBX::LiveThreadRef* YieldingLuaThread = &YieldingLuaThreadObject;

            RBX::debugger_result_t YieldState{};

            // The resume callback must never escape: ScriptContextResume has to be
            // reached or the yielding thread stays suspended forever and whatever
            // it was running never finishes (this stranded whole UNC runs). A
            // throwing resume is converted into a normal Lua error value so the
            // thread still unwinds and its caller sees a failure instead of a hang.
            int Results = 0;
            if (!WorkOk || !ResumeFunction)
            {
                lua_pushstring(L, "yielding: worker raised an exception");
                Results = 1;
            }
            else
            {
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
            }

            bool resumeDelivered = false;
            __try
            {
                Roblox::ScriptContextResume(ScriptContext + Offsets::ExtraSpace::ScriptContextToResume,
                                            &YieldState, &YieldingLuaThread, Results, false, nullptr);
                resumeDelivered = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                LOGF("Yielding", "ScriptContextResume raised 0x%08lX", GetExceptionCode());
            }

            // On SEH the coroutine is still suspended inside the
            // VM; dropping the registry anchor would let the GC
            // collect a live thread, so keep the ref leaked instead.
            if (resumeDelivered)
                lua_unref(L, YieldedThreadRef);
        });
}
} // namespace

void Yielding::RunYield()
{
    // NOTE: no forced periodic full GC here. luaC_fullgc on the game
    // thread marks+sweeps the whole Roblox heap in one step (tens of ms
    // on large heaps) - a guaranteed periodic micro-freeze every few
    // seconds, worst exactly while allocation-heavy spam scripts run.
    // Luau's incremental collector cycles on its own from allocation
    // debt; weak tables collect within those normal cycles.
    std::queue<std::function<void()>> batch;
    {
        std::lock_guard<std::mutex> lock(Shared::YieldQueueMutex);
        if (Shared::YieldQueue.empty())
            return;
        batch.swap(Shared::YieldQueue);
    }

    while (!batch.empty())
    {
        // SEH and C++ exceptions are separate channels: a closure that throws
        // bad_alloc would otherwise escape RunYield and take down the game
        // thread's step hook.
        try
        {
            SehInvoke(batch.front());
        }
        catch (...)
        {
            LOGF("Yielding", "Resume callback threw; continuing with the next one");
        }
        batch.pop();
    }
}

void Yielding::ResetLibraryState()
{
    std::vector<std::thread> workers;
    std::deque<std::function<void()>> dropped;
    {
        std::lock_guard<std::mutex> lock(g_poolMutex);
        g_poolStop = true;
        g_poolCv.notify_all();
        workers.swap(g_workers);
        dropped.swap(g_jobs);
    }
    // Queued jobs are destroyed, not run: their closures capture the old
    // state's thread ref, and the owning state is being torn down. Destroying
    // them here releases the captured C++ resources without a Lua call.
    dropped.clear();
    // In-flight jobs are waited out so no worker outlives the module. Their
    // own network/file timeouts bound this wait; a job that never returns
    // would have hung the old detached thread just the same, only silently.
    if (!workers.empty())
        LOGF("Yielding", "joining %zu yield worker(s)", workers.size());
    for (std::thread& worker : workers)
    {
        if (worker.joinable())
            worker.join();
    }
    std::lock_guard<std::mutex> lock(g_poolMutex);
    g_activeJobs = 0;
    g_poolStop = false;
}

int Yielding::YieldExecution(lua_State* L, const std::function<Yielded()>& YieldingClosure)
{
    Execution::RecordYield(L);
    const uint64_t Generation = Shared::StateGeneration.load();
    // shared->scriptContext points to an interface subobject, while Resume
    // expects the native ScriptContext owner plus its Face offset.
    const uintptr_t ScriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);
    if (!ScriptContext)
        luaL_error(L, "cannot yield without the active ScriptContext");
    lua_pushthread(L);
    const int YieldedThreadRef = lua_ref(L, -1);
    lua_pop(L, 1);

    const bool queued = SubmitJob(
        [=]
        {
            // The work closure runs on a pool worker with no caller to catch
            // C++ exceptions (bad_alloc in CompileScript, httplib/filesystem
            // throws) - an escaping exception terminates the process. Convert
            // any throw into an error resume on the game thread instead.
            Yielded ResumeFunction;
            bool workOk = true;
            try
            {
                ResumeFunction = YieldingClosure();
            }
            catch (...)
            {
                workOk = false;
            }
            QueueResume(L, Generation, YieldedThreadRef, ScriptContext, workOk, std::move(ResumeFunction));
        });

    if (!queued)
    {
        // Overload is reported to the caller instead of queueing work with no
        // bound; the thread ref is released right here on the game thread.
        LOGF("Yielding", "yield rejected: worker pool busy or stopping");
        lua_unref(L, YieldedThreadRef);
        luaL_error(L, "yielding: too many pending async operations");
    }

    return lua_yield(L, NULL);
}

int Yielding::YieldWithCompletion(
    lua_State* L,
    const std::function<bool(std::function<void(Yielded)>)>& Start)
{
    Execution::RecordYield(L);
    const uint64_t Generation = Shared::StateGeneration.load();
    const uintptr_t ScriptContext = task_scheduler::GetScriptContext(Shared::LastDataModel);
    if (!ScriptContext)
        luaL_error(L, "cannot yield without the active ScriptContext");

    lua_pushthread(L);
    const int YieldedThreadRef = lua_ref(L, -1);
    lua_pop(L, 1);

    bool accepted = false;
    try
    {
        accepted = Start(
            [L, Generation, YieldedThreadRef, ScriptContext](Yielded ResumeFunction)
            {
                QueueResume(L, Generation, YieldedThreadRef, ScriptContext,
                            static_cast<bool>(ResumeFunction), std::move(ResumeFunction));
            });
    }
    catch (...)
    {
        accepted = false;
    }

    if (!accepted)
    {
        lua_unref(L, YieldedThreadRef);
        luaL_error(L, "yielding: asynchronous operation was rejected");
    }

    return lua_yield(L, NULL);
}
