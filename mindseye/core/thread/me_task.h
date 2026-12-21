#pragma once

#include "core/me_defines.h"
#include "core/me_core.h"
#include "core/thread/me_thread.h"
#include <chrono>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-attributes"
#include <taskflow/taskflow.hpp>
#pragma clang diagnostic pop

// data that should persist for the lifetime of the task graph lives in the root task's callable (usually lambda capture)
struct meTaskGraph : public tf::Taskflow
{
    tf::Future<void> complete;

    template <typename... Args>
    static meTaskGraph Create(Args&&... args)
    {
        return { .complete = {}, };
    }

    bool IsComplete() const
    {
        return complete.valid() && complete.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
};

class NamedWorkerInterface : public tf::WorkerInterface
{
  void scheduler_prologue(tf::Worker& w) override;
  void scheduler_epilogue(tf::Worker& w, std::exception_ptr ptr) override;
};

struct meTaskManager : public tf::Executor
{
    using tf::Executor::Executor;

    // takes ownership of the passed in graph
    void Submit(meTaskGraph& graph)
    {
        Submit(graph, []{});
    }

    // takes ownership of the passed in graph
    template <typename OnCompleteCallable>
    void Submit(meTaskGraph& graph, OnCompleteCallable&& complete)
    {
        ME_ASSERT(!graph.complete.valid() && "Task graphs can only be submitted once");
        // Transfer the task storage to the executor so the request can outlive its handle.
        graph.complete = run(meMove(graph), meMove(complete));
    }

    void Wait(meTaskGraph& graph, u32 timeoutMs = UINT_MAX)
    {
        f64 deadlineUsec = GetTimeUsec() + timeoutMs * 1000.0;
        auto shouldStop = [&graph, deadlineUsec]()
        {
            return graph.IsComplete() || GetTimeUsec() >= deadlineUsec;
        };

        // taskflow does not support cooperative waiting on the main thread. only if you are yourself a worker thread
        if (this_worker_id() == -1)
        {
            graph.complete.wait_for(std::chrono::milliseconds(timeoutMs));
            return;
        }

        corun_until([shouldStop]()
        {
            return shouldStop();
        });
    }

    // Returns false on timeout. Workers check the deadline between tasks.
    template <typename Predicate>
    bool WaitUntil(Predicate predicate, u32 timeoutMs = UINT_MAX)
    {
        f64 deadlineUsec = GetTimeUsec() + timeoutMs * 1000.0;
        bool completed = false;
        auto shouldStop = [&]()
        {
            completed = predicate();
            if (completed || timeoutMs == UINT_MAX)
            {
                return completed;
            }
            return GetTimeUsec() >= deadlineUsec;
        };

        // taskflow does not support cooperative waiting on the main thread. only if you are yourself a worker thread
        if (this_worker_id() == -1)
        {
            while (!shouldStop())
            {
                meThreadSleep(1);
            }
        }
        else
        {
            corun_until(shouldStop);
        }
        return completed;
    }
};
