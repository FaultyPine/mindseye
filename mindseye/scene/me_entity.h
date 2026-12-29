#pragma once

#include "core/me_defines.h"
#include "asset/me_asset.h"
#include "core/me_thread_protected_resource.h"
#include "entt/entity/fwd.hpp"

#define ENTT_USE_ATOMIC
// really don't like that we have to pull in these heavy entt headers... we ned them for the entity handle though...
#include "entt/entity/registry.hpp"
#include "entt/entity/handle.hpp"

using meEntityHandle = entt::basic_handle<entt::registry>;
using meEntityRegistry = entt::registry;

struct MEREFLECT(type) EntityName : public String
{
};

struct MEREFLECT(type) EntityFlag_Disabled {};
struct MEREFLECT(type) EntityFlag_Hidden {};
struct EntityFlag_Selected {};

struct MEREFLECT(type) EntityTemplateSource
{
    MAID templateID = {};
};

using meProtectedEntityRegistry = ThreadProtectedResource<meEntityRegistry>;

MEAPI meProtectedEntityRegistry& meGetCurrentRegistry();

// Pass nullptr to resume using the current scene's registry on this thread.
MEAPI void meSetCurrentRegistry(meProtectedEntityRegistry* registry);

struct MEREFLECT(type, Serializer = meEntitySerializer, Deserializer = meEntityDeserializer, DeepCopy = meEntityDeepCopy)
meEntity : public meBaseAsset
{
    meEntity() = default;
    meEntity(const meEntity&) = delete;
    meEntity& operator=(const meEntity&) = delete;
    ~meEntity();

    MEREFLECT(exclude) meEntityHandle handle = {};
};

struct meEntityGlobals;

struct meEntityPool : public meResourcePool<meEntity>
{
    meEntityPool(meAllocator* allocator, meEntityGlobals& globals);
    meResource Create(meResourceCreateParams params) override;
    meSharedPtr<void> GetShared(meResource resource) const override;
    void Destroy(meResource resource) override;

    meEntityGlobals& globals;
};

struct meEntityGlobals
{
    meProtectedEntityRegistry templateRegistry;
    meEntityPool* entityPool = nullptr;
};

struct meEntitySystem
{
    bool Init(EngineContext* engine);
};
void DeinitializeEntitySystem(EngineContext* engine);
meEntityGlobals& GetEntityGlobals();

MEAPI bool meEntityCopyComponents(meEntityHandle dest, meEntityHandle source);
MEAPI meEntityHandle meEntityClone(meEntityRegistry& registry, meEntityHandle source);
MEAPI meEntityHandle meEntityInstantiate(meEntityRegistry& registry, const meEntity& entityTemplate);

void mePrewarmRegistry(meEntityRegistry& registry);

bool meEntitySerializer(const meTypeDescriptor&, SerializationContext& ctx);
bool meEntityDeserializer(const meTypeDescriptor& td, SerializationContext& ctx);

#ifndef ME_REFLECTING
#include "generatedtypes/me_entity.generated.h"
#endif
