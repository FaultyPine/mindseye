#include "me_system.h"



void meSystemRegistry::Execute(meSystemID id, meTickContext& ctx)
{
    meSystem* system;
    if (systems.at(id, system) && system->tickFn)
    {
        system->tickFn(system->instance, ctx);
    }
}
