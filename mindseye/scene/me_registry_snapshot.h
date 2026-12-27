#pragma once

#include "scene/me_entity.h"
#include "core/containers/me_hybrid_array.h"
#include "entt/entity/snapshot.hpp"
#include "external/tuple.hpp"

// Ranged snapshots contain an ID per entity, including null IDs for missing
// components. Only present, non-tag components have a corresponding value.
template<typename T>
struct meComponentSnapshot
{
    HybridArray<entt::entity, 64> entities;
    HybridArray<T, 64> values;

    void operator()(u32 count)
    {
        // Restore derives the count from the captured entity IDs.
        UNUSED(count);
    }

    void operator()(entt::entity id) { entities.push_back(id); }
    void operator()(const T& value) { values.push_back(value); }

    struct Reader
    {
        const meComponentSnapshot& data;
        u32 entityIndex = 0;
        u32 valueIndex = 0;

        void operator()(u32& count) { count = data.entities.size(); }
        void operator()(entt::entity& id) { id = data.entities[entityIndex++]; }
        void operator()(T& value) { value = data.values[valueIndex++]; }
    };

    template<typename View>
    void Capture(entt::snapshot& snapshot, const View& view)
    {
        entities.clear();
        values.clear();
        snapshot.get<T>(*this, view.begin(), view.end());
    }

    void Restore(entt::snapshot_loader& loader) const
    {
        Reader reader{*this};
        loader.get<T>(reader);
    }
};

template<typename ComponentList>
struct meRegistrySnapshot;

template<typename... Components>
struct meRegistrySnapshot<entt::type_list<Components...>>
{
    tuplet::tuple<meComponentSnapshot<Components>...> components;
};

template<typename View, typename ComponentList>
void meRegistrySnapshotCapture(const meEntityRegistry& registry, const View& view,
    meRegistrySnapshot<ComponentList>& archive)
{
    entt::snapshot snapshot(registry);
    archive.components.apply([&](auto&... components)
    {
        (components.Capture(snapshot, view), ...);
    });
}

template<typename ComponentList>
void meRegistrySnapshotRestore(meEntityRegistry& registry, const meRegistrySnapshot<ComponentList>& archive)
{
    registry.clear();
    entt::snapshot_loader loader(registry);
    archive.components.apply([&](const auto&... components)
    {
        (components.Restore(loader), ...);
    });
}
