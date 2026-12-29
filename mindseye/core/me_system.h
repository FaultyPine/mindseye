#pragma once

// ECS System interface
// to make a system:
// struct myNewSystem : public meSystem
// bool Init(EngineContext* engine);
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
struct meTaskManager;

using meSystemID = u64;

struct meTickContext
{
    entt::registry& registry;
};

using meSystemTickFn = void (*)(void* system, meTickContext& ctx);
using meSystemInitFn = bool (*)(void* system, EngineContext* engine);

typedef entt::flow* meSystemDependencies;

struct meSystem
{
    void* instance = nullptr;
    StringView name = {};
    meSystemTickFn tickFn = nullptr;
    // NOTE: ideally, init should also be able to handle *re* initializing
    meSystemInitFn initFn = nullptr;
    meSystemDependencies initDeps = {};
    meSystemDependencies tickDeps = {};
};

struct meSystemRegistry
{
    meSystemRegistry(meAllocator* allocator);

    meAllocator* allocator = nullptr;
    meMap<meSystemID, meSystem> systems = {};
    entt::flow* tickFlow = {};
    entt::flow* initFlow = {};

    template <typename SystemType, typename... Dependencies, typename... Args>
    meSystemID Emplace(Args&&... args);

    bool Init(EngineContext* engine, meTaskManager& tasks);
    void Execute();
};

#if defined(NEED_TO_REGISTER_SYSTEM)

#include "core/me_memory.h"
#include "scene/me_entity.h"
#include "entt/entity/registry.hpp"
#include "entt/graph/flow.hpp"

meSystemRegistry::meSystemRegistry(meAllocator* allocator)
{
    this->allocator = allocator;
    this->systems = meMap<meSystemID, meSystem>(allocator);
}

template <typename... Components>
auto TickView(entt::registry& registry, entt::type_list<Components...>)
{
    return registry.view<Components...>();
}

template <typename SystemType, typename Components>
void TickSystem(void* instance, meTickContext& ctx)
{
    SystemType* system = (SystemType*)instance;
    if constexpr (Components::size == 0)
    {
        system->Tick(ctx);
    }
    else
    {
        auto view = TickView(ctx.registry, Components{});
        system->Tick(ctx, view);
    }
}
template <typename SystemType>
bool InitSystem(void* instance, EngineContext* engine)
{
    SystemType* system = (SystemType*)instance;
    return system->Init(engine);
}

template <typename... Systems>
struct Init {};

struct OnMainThread {};

template <typename... Components>
struct Tick {};

template <typename... Dependencies>
void CollectDependencies(meSystemDependencies& outDeps, meAllocator* allocator, entt::type_list<Dependencies...>)
{
    (outDeps->set(TypeHash<std::remove_const_t<Dependencies>>(), std::is_const_v<Dependencies>), ...);
}

template<typename... Dependencies>
using WithoutMainThread = entt::type_list_diff_t<entt::type_list<Dependencies...>, entt::type_list<OnMainThread>>;

template<typename SystemType, typename... Systems>
void RegisterDependencies(meAllocator* allocator, meSystem& system, Init<Systems...>)
{
    constexpr bool isMainThread = (std::is_same_v<Systems, OnMainThread> || ...);
    if constexpr (isMainThread)
    {
        system.tickDeps->sync();
    }
    CollectDependencies(system.initDeps, allocator, WithoutMainThread<Systems...>{});
    ME_ASSERT(!system.initFn);
    system.initFn = &InitSystem<SystemType>;
}

template<typename SystemType, typename... Dependencies>
void RegisterDependencies(meAllocator* allocator, meSystem& system, Tick<Dependencies...>)
{
    constexpr bool isMainThread = (std::is_same_v<Dependencies, OnMainThread> || ...);
    if constexpr (isMainThread)
    {
        system.tickDeps->sync();
    }
    using Components = WithoutMainThread<Dependencies...>;
    CollectDependencies(system.tickDeps, allocator, Components{});
    ME_ASSERT(!system.tickFn);
    system.tickFn = &TickSystem<SystemType, Components>;
}

template <typename SystemType, typename... Dependencies, typename... Args>
meSystemID meSystemRegistry::Emplace(Args&&... args)
{
    meSystemID id = TypeHash<SystemType>();
    ME_ASSERT(systems.find(id) == systems.end());
    meSystem system = {};
    std::string_view constexprTypeName = TypeName<SystemType>();
    system.name = StringView(constexprTypeName.data(), constexprTypeName.size());
    system.instance = MENEW(allocator, SystemType, static_cast<Args&&>(args)...);
    if (!system.initDeps)
    {
        system.initDeps = MENEW(allocator, entt::flow);
        system.initDeps->bind(id);
    }
    if (!system.tickDeps)
    {
        system.tickDeps = MENEW(allocator, entt::flow);
        system.tickDeps->bind(id);
    }
    (RegisterDependencies<SystemType>(allocator, system, Dependencies{}), ...);
    systems[id] = system;
    return id;
}

#endif
