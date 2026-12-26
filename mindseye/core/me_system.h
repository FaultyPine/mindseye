#pragma once

// ECS System interface
// to make a system:
// struct myNewSystem : public meSystem
// void Init();
// void Tick(meTickContext&) // tick function is optional on a system
//
// then, in a translation unit that defines NEED_TO_REGISTER_SYSTEM...
// meSystemRegistry.Emplace<myNewSystem, Init<>, Tick<>>();


#include "core/containers/dynarray.h"
#include "core/me_defines.h"
#include "core/containers/me_map.h"
#include "entt/fwd.hpp"
#include <type_traits>

#ifdef __INTELLISENSE__
#define NEED_TO_REGISTER_SYSTEM
#endif

using meSystemID = u64;

using meEntityHandle = entt::basic_handle<entt::registry>;

struct meTickContext
{
    entt::registry& registry;
};

using meSystemTickFn = void (*)(void* system, meTickContext& ctx);
using meSystemInitFn = void (*)(void* system);

struct meSystemDependencies
{
    DynArray<meSystemID> deps;
    DynArray<bool> isWritableDep; // symmetric to deps
};

struct meSystem
{
    void* instance;
    StringView name;
    meSystemTickFn tickFn;
    // NOTE: ideally, init should also be able to handle *re* initializing
    meSystemInitFn initFn;
    meSystemDependencies initDeps;
    meSystemDependencies tickDeps;
};

struct meSystemRegistry
{
    meSystemRegistry(meAllocator* allocator);

    entt::registry* registry;
    meAllocator* allocator = nullptr;
    meMap<meSystemID, meSystem> systems = {};

    template <typename SystemType, typename... Dependencies>
    meSystemID Emplace();

    void Init();
    void Execute();
};

// Expensive EnTT stuff here - only included in translation unit(s) that need to register systems
#if defined(NEED_TO_REGISTER_SYSTEM)

#include "core/me_memory.h"
#include "entt/entity/registry.hpp"

meSystemRegistry::meSystemRegistry(meAllocator* allocator)
{
    this->allocator = allocator;
    this->registry = MENEW(allocator, entt::registry);
    this->systems = meMap<meSystemID, meSystem>(allocator);
}

template <typename SystemType, typename... Components>
void TickSystem(void* instance, meTickContext& ctx)
{
    SystemType* system = (SystemType*)instance;
    if constexpr (sizeof...(Components) == 0)
    {
        system->Tick(ctx);
    }
    else
    {
        auto view = ctx.registry.template view<Components...>();
        system->Tick(ctx, view);
    }
}
template <typename SystemType>
void InitSystem(void* instance)
{
    SystemType* system = (SystemType*)instance;
    system->Init();
}

template <typename... Systems>
struct Init {};

template <typename... Components>
struct Tick {};

template <typename... Dependencies>
void CollectDependencies(meSystemDependencies& outDeps, meAllocator* allocator)
{
    if (!outDeps.deps)
    {
        outDeps.deps = DynArrayCreate<meSystemID>(allocator);
        outDeps.isWritableDep = DynArrayCreate<bool>(allocator);
    }
    // fold expressions are weird, i'll never remember this syntax....
    ([&]<typename T>{
        using RawType = std::remove_const_t<T>;
        DynArrayPush(outDeps.deps, TypeHash<RawType>());
        DynArrayPush(outDeps.isWritableDep, !std::is_const_v<T>);
    }.template operator()<Dependencies>(), ...);
}

template<typename SystemType, typename... Systems>
void RegisterDependencies(meAllocator* allocator, meSystem& system, Init<Systems...>)
{
    CollectDependencies<Systems...>(system.initDeps, allocator);
    ME_ASSERT(!system.initFn);
    system.initFn = &InitSystem<SystemType>;
}

template<typename SystemType, typename... Components>
void RegisterDependencies(meAllocator* allocator, meSystem& system, Tick<Components...>)
{
    CollectDependencies<Components...>(system.tickDeps, allocator);
    ME_ASSERT(!system.tickFn);
    system.tickFn = &TickSystem<SystemType, Components...>;
}


template <typename SystemType, typename... Dependencies>
meSystemID meSystemRegistry::Emplace()
{
    meSystemID id = TypeHash<SystemType>();
    ME_ASSERT(systems.find(id) == systems.end());

    // TODO: prepare the registry storage (registry.storage<type>())
    // here for all the component dependencies of the system so they pre-warm on main thread. Otherwise first access will init them which could race

    meSystem system = {};
    std::string_view constexprTypeName = TypeName<SystemType>();
    system.name = StringView(constexprTypeName.data(), constexprTypeName.size());
    system.instance = MENEW(allocator, SystemType);
    (RegisterDependencies<SystemType>(allocator, system, Dependencies{}), ...);
    systems[id] = system;
    return id;
}

#endif
