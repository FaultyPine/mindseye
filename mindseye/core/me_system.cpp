#include "me_system.h"


void meSystemRegistry::Init()
{
    for (auto& [systemID, system] : systems)
    {
        if (system.initFn)
        {
            system.initFn(system.instance);
        }
    }
}


void meSystemRegistry::Execute()
{
    meTickContext ctx = {.registry = *this->registry};
    for (auto& [systemID, system] : systems)
    {
        if (system.tickFn)
        {
            system.tickFn(system.instance, ctx);
        }
    }
}
