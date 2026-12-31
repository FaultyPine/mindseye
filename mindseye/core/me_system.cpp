#include "me_system.h"
#include "core/me_app.h"
#include "core/me_memory.h"
#include "platform/me_os.h"
#include "scene/me_entity.h"
#include "core/me_log.h"
#include "entt/graph/flow.hpp"
#include "core/thread/me_task.h"
#include "entt/graph/adjacency_matrix.hpp"
#include "external/concurrentqueue/blockingconcurrentqueue.h"


ME_DEFINE_LOG_CATEGORY(Systems);


bool meExecuteTaskGraphFromDependencies(
    entt::flow* flow,
    meMap<meSystemID, meSystem>& systems,
    EngineContext* engine,
    meTaskManager& taskManager)
{
    entt::adjacency_matrix<entt::directed_tag> initGraph = flow->graph();
    meTaskGraph taskGraph = meTaskGraph::Create();
    meMap<u32, tf::Task> execGraph(GetTLScratch());
    meAtomicU32 failed{1};

    auto flushTasks = [&execGraph, &failed](meTaskManager& tasks, meTaskGraph& graph) -> bool
    {
        tasks.Submit(graph);
        if (!tasks.Wait(graph, AmIBeingDebugged() ? UINT_MAX : 4 * 1000))
        {
            LOG_ERROR(Systems, "Timed out waiting for tasks");
            return false;
        }
        graph = {};
        execGraph.clear();
        return meOSAtomicLoad(failed);
    };

    for (size_t&& vertexIndex : initGraph.vertices())
    {
        u32 systemID = (*flow)[vertexIndex];
        meSystem& system = systems[systemID];
        if (system.isMainThreadInit)
        {
            // main thread systems run in place on the calling thread
            // so we flush the current tasks, run our main thread stuff, then continue with the next multithreaded batch
            if (!flushTasks(taskManager, taskGraph))
            {
                LOG_ERROR(Systems, "Failed to flush tasks before main thread syncpoint");
                return false;
            }
            if (!system.initFn(system.instance, engine))
            {
                LOG_ERROR(Systems, "Main thread system init failed: {}", LogSV(system.name));
                return false;
            }
            system.initialized = true;
            continue;
        }
        tf::Task task = taskGraph.emplace([&system, engine, &failed]()
        {
            bool success = system.initFn(system.instance, engine);
            system.initialized = success;
            if (!success)
            {
                LOG_ERROR(Systems, "System init failed: {}", LogSV(system.name));
                meOSAtomicStore(failed, 1);
            }
        });
        execGraph[systemID] = task;
        for (auto edge : initGraph.in_edges(vertexIndex))
        {
            u32 parentID = (*flow)[edge.first];
            tf::Task* parentTask;
            if (execGraph.at(parentID, parentTask))
            {
                parentTask->precede(task);
            }
        }
    }
    return flushTasks(taskManager, taskGraph);
}

bool meSystemRegistry::Init(EngineContext* engine, meTaskManager& tasks)
{
    return meExecuteTaskGraphFromDependencies(initFlow, systems, engine, tasks);
}

void meSystemRegistry::Execute()
{
    auto registry = meGetCurrentRegistry().access();
    meTickContext ctx = {.registry = *registry};
    // TODO: execute tick funcs in parallel from dep graph
    for (const auto& [systemID, system] : systems)
    {
        if (system.tickFn)
        {
            system.tickFn(system.instance, ctx);
        }
    }
}
