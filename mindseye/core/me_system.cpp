#include "me_system.h"
#include "scene/me_entity.h"


void meSystemRegistry::Init(meSystemID id, EngineContext* engine)
{
    meSystem* system = nullptr;
    bool found = systems.at(id, system);
    ME_ASSERT(found);
    if (found && system->initFn)
    {
        system->initFn(system->instance, engine);
    }
}


void meSystemRegistry::Execute()
{
    auto registry = meGetCurrentRegistry().access();
    meTickContext ctx = {.registry = *registry};
    for (auto& [systemID, system] : systems)
    {
        if (system.tickFn)
        {
            system.tickFn(system.instance, ctx);
        }
    }
}
