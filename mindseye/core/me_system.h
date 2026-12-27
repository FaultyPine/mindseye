#pragma once

// ECS System interface
// to make a system:
// struct myNewSystem : public meSystem
// void Init(EngineContext* engine);
// void Tick(meTickContext&) // tick function is optional on a system
//
// then, in a translation unit that defines NEED_TO_REGISTER_SYSTEM...
// meSystemRegistry.Emplace<myNewSystem, Init<>, Tick<>>();
// Include OnMainThread in Init<...>, Tick<...>, or both to require the main thread.


#include "core/containers/dynarray.h"
#include "core/me_defines.h"
#include "core/containers/me_map.h"
#include "entt/fwd.hpp"
#include <type_traits>

#ifdef __INTELLISENSE__
#define NEED_TO_REGISTER_SYSTEM
#endif

struct EngineContext;

using meSystemID = u64;

struct meTickContext
{
    entt::registry& registry;
};

using meSystemTickFn = void (*)(void* system, meTickContext& ctx);
using meSystemInitFn = void (*)(void* system, EngineContext* engine);

struct meSystemDependencies
{
    bool requiresMainThread = false;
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

    meAllocator* allocator = nullptr;
    meMap<meSystemID, meSystem> systems = {};

    template <typename SystemType, typename... Dependencies>
    meSystemID Emplace();

    void Init(meSystemID id, EngineContext* engine);
    void Execute();
};

// Expensive EnTT stuff here - only included in translation unit(s) that need to register systems
#if defined(NEED_TO_REGISTER_SYSTEM)

#include "core/me_memory.h"
#include "scene/me_entity.h"
#include "entt/entity/registry.hpp"

meSystemRegistry::meSystemRegistry(meAllocator* allocator)
{
    this->allocator = allocator;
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
void InitSystem(void* instance, EngineContext* engine)
{
    SystemType* system = (SystemType*)instance;
    system->Init(engine);
}

template <typename... Systems>
struct Init {};

struct OnMainThread {};

template <typename... Components>
struct Tick {};

template <typename... Dependencies>
void CollectDependencies(meSystemDependencies& outDeps, meAllocator* allocator, entt::type_list<Dependencies...>)
{
    if (!outDeps.deps)
    {
        outDeps.deps = DynArrayCreate<meSystemID>(allocator);
        outDeps.isWritableDep = DynArrayCreate<bool>(allocator);
    }

    // fold expressions are weird, i'll never remember this syntax....
    ([&]<typename T>{
        using RawType = std::remove_const_t<T>;
        meSystemID id = TypeHash<RawType>();
        DynArrayPush(outDeps.deps, id);
        DynArrayPush(outDeps.isWritableDep, !std::is_const_v<T>);
    }.template operator()<Dependencies>(), ...);
}

template<typename... Dependencies>
using WithoutMainThread = entt::type_list_diff_t<entt::type_list<Dependencies...>, entt::type_list<OnMainThread>>;

template<typename SystemType, typename... Systems>
void RegisterDependencies(meAllocator* allocator, meSystem& system, Init<Systems...>)
{
    system.initDeps.requiresMainThread = (std::is_same_v<Systems, OnMainThread> || ...);
    CollectDependencies(system.initDeps, allocator, WithoutMainThread<Systems...>{});
    ME_ASSERT(!system.initFn);
    system.initFn = &InitSystem<SystemType>;
}

template<typename SystemType, typename... Components>
void RegisterTick(meSystem& system, entt::type_list<Components...>)
{
    ME_ASSERT(!system.tickFn);
    system.tickFn = &TickSystem<SystemType, Components...>;
}

template<typename SystemType, typename... Dependencies>
void RegisterDependencies(meAllocator* allocator, meSystem& system, Tick<Dependencies...>)
{
    system.tickDeps.requiresMainThread = (std::is_same_v<Dependencies, OnMainThread> || ...);
    WithoutMainThread<Dependencies...> components;
    CollectDependencies(system.tickDeps, allocator, components);
    RegisterTick<SystemType>(system, components);
}

template <typename SystemType, typename... Dependencies>
meSystemID meSystemRegistry::Emplace()
{
    meSystemID id = TypeHash<SystemType>();
    ME_ASSERT(systems.find(id) == systems.end());
    meSystem system = {};
    std::string_view constexprTypeName = TypeName<SystemType>();
    system.name = StringView(constexprTypeName.data(), constexprTypeName.size());
    system.instance = MENEW(allocator, SystemType);
    (RegisterDependencies<SystemType>(allocator, system, Dependencies{}), ...);
    systems[id] = system;
    return id;
}

#endif
