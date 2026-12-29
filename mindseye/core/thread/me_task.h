#pragma once

#include "core/me_defines.h"
#include "core/me_core.h"
#include "core/containers/dynarray.h"
#include "core/thread/me_thread.h"
#include <chrono>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-attributes"
#include <taskflow/taskflow.hpp>
#include <taskflow/algorithm/for_each.hpp>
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

    // Schedule one call per index in [0, count). Submit the graph separately.
    template <typename Callable>
    tf::Task ParallelFor(u32 count, Callable fn)
    {
        return for_each_index(0u, count, 1u, meMove(fn));
    }

    bool IsComplete() const
    {
        return complete.valid() && complete.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
};

struct NamedWorkerInterface : public tf::WorkerInterface
{
    StringView namePrefix;
    NamedWorkerInterface(StringView name = STRING_LIT("Worker")) : namePrefix(name) {}
    void scheduler_prologue(tf::Worker& w) override;
    void scheduler_epilogue(tf::Worker& w, std::exception_ptr ptr) override;
};

struct meTaskManager : public tf::Executor
{
    using tf::Executor::Executor;

    // this is blocking
    // caller owns the returned array
    // maps 1 input to 1 output and returns those outputs
    template <typename T, typename Map>
    auto ParallelMap(const DynArray<T>& inputs, Map map) -> DynArray<decltype(map(inputs[0]))>
    {
        using Output = decltype(map(inputs[0]));
        u32 count = DynArrayGetSize(inputs);
        if (count == 0)
        {
            return {};
        }

        DynArray<Output> outputs = DynArrayCreateWithReserved<Output>(GetDefaultAllocator(), count);
        meTaskGraph graph = {};
        graph.ParallelFor(count, [&](u32 i)
        {
            outputs[i] = map(inputs[i]);
        });
        Submit(graph);
        Wait(graph);
        return outputs;
    }

    // same as ParallelMap, but also includes a final serial step on the caller thread
    // so caller can do whatever they want on each output of the parallel map
    template <typename T, typename Map, typename Reduce>
    void ParallelMapReduce(const DynArray<T>& inputs, Map map, Reduce reduce)
    {
        using Output = decltype(map(inputs[0]));
        DynArray<Output> outputs = ParallelMap(inputs, meMove(map));
        for (DynArray_Foreach(outputs, i))
        {
            reduce(outputs[i]);
        }
        DynArrayDestroy(outputs);
    }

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

    bool Wait(meTaskGraph& graph, u32 timeoutMs = UINT_MAX)
    {
        f64 deadlineUsec = GetTimeUsec() + timeoutMs * 1000.0;
        auto shouldStop = [&graph, deadlineUsec]()
        {
            return graph.IsComplete() || GetTimeUsec() >= deadlineUsec;
        };

        // taskflow does not support cooperative waiting on the main thread. only if you are yourself a worker thread
        if (this_worker_id() == -1)
        {
            auto status = graph.complete.wait_for(std::chrono::milliseconds(timeoutMs));
            return status != std::future_status::timeout;
        }

        corun_until([shouldStop]()
        {
            return shouldStop();
        });
        return GetTimeUsec() < deadlineUsec;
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
                meThreadSleep(0);
            }
        }
        else if (!shouldStop())
        {
            corun_until(shouldStop);
        }
        return completed;
    }
};
