#pragma once

#include "core/me_defines.h"
#include "asset/me_asset.h"
#include "entt/entity/fwd.hpp"

#define ENTT_USE_ATOMIC
// really don't like that we have to pull in these heavy entt headers... we ned them for the entity handle though...
#include "entt/entity/registry.hpp"
#include "entt/entity/handle.hpp"

using meEntityHandle = entt::basic_handle<entt::registry>;
using meEntityRegistry = entt::registry;

// BOOKMARK: switch these to tag components
// typedef u32 EntityFlags;
// enum EntityFlags_
// {
// 	EntityFlags_Invalid = 1,
//     EntityFlags_DISABLED,
// 	EntityFlags_HIDDEN,
//     EntityFlags_Selected,

//     EntityFlags_NUM_ENTITY_FLAGS,
// };
// STATIC_ASSERT(EntityFlags_NUM_ENTITY_FLAGS < 32);

typedef meResource EntityRef;

struct meEntityGlobals
{
    meEntityRegistry registry;
};

struct MEREFLECT(type, Serializer = meEntitySerializer, Deserializer = meEntityDeserializer)
meEntity : public meBaseAsset
{
    using meBaseAsset::meBaseAsset;

    MEREFLECT(exclude) meEntityHandle handle = {};

    operator meEntityHandle() { return handle; }
};


void InitializeEntitySystem(EngineContext* engine);
void DeinitializeEntitySystem(EngineContext* engine);
meEntityGlobals& GetEntityGlobals();

bool meEntitySerializer(const meTypeDescriptor&, SerializationContext& ctx);
bool meEntityDeserializer(const meTypeDescriptor& td, SerializationContext& ctx);

#ifndef ME_REFLECTING
#include "generatedtypes/me_entity.generated.h"
#endif
