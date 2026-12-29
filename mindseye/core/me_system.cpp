#include "me_system.h"
#include "scene/me_entity.h"
#include "core/me_log.h"
#include "entt/graph/flow.hpp"
#include "core/thread/me_task.h"
#include "entt/graph/adjacency_matrix.hpp"
#include "external/concurrentqueue/blockingconcurrentqueue.h"


ME_DEFINE_LOG_CATEGORY(Systems);

bool meExecuteDependencyGraph(
    meDependencyGraph& graph)
{

    return true;
}
bool meSystemRegistry::Init(EngineContext* engine, meTaskManager& tasks)
{
    meAllocator* scratch = GetTLScratch();
    // TODO: execute init funcs in parallel from dep graph
    for (const auto [systemID, system] : systems)
    {
        if (system.initFn)
        {
            system.initFn(system.instance, engine);
        }
    }
    return true;
}

void meSystemRegistry::Execute()
{
    auto registry = meGetCurrentRegistry().access();
    meTickContext ctx = {.registry = *registry};
    // TODO: execute tick funcs in parallel from dep graph
    for (const auto [systemID, system] : systems)
    {
        if (system.tickFn)
        {
            system.tickDeps(system.instance, ctx);
        }
    }
}
