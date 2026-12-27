
#include "me_entity.h"
#include "me_transform.h"
#include "core/me_app.h"
#include "core/me_defines.h"
#include "core/me_log.h"
#include "core/me_memory.h"
#include "reflector/reflection_types.h"
#include "core/me_serialize.h"
#include "core/me_chunker.h"

// make sure my type hash matches EnTTs
static_assert(entt::type_hash<EngineContext>::value() == TypeHash<EngineContext>());
static_assert(entt::type_hash<StringView>::value() == TypeHash<StringView>());

ME_DECLARE_LOG_CATEGORY(Serialize);

meEntityGlobals& GetEntityGlobals()
{
    return *GetEngineCtx()->entityGlobals;
}

meEntityPool::meEntityPool(meAllocator* allocator, meEntityGlobals& entityGlobals)
    : meResourcePool<meEntity>(allocator, allocator), globals(entityGlobals)
{
}

meProtectedEntityRegistry& meEntityPool::RegistryFor(meResourceType type) const
{
    return type == meResourceType_InstanceAsset ? globals.liveRegistry : globals.templateRegistry;
}

meResource meEntityPool::Create(meResourceCreateParams params)
{
    meProtectedEntityRegistry& owner = RegistryFor(params.resourceType);
    auto registry = owner.access();
    meResource resource = meResourcePool<meEntity>::Create(params);
    meEntity& entity = Get(resource);
    entity.owner = &owner;
    entity.handle = meEntityHandle(*registry, registry->create());
    return resource;
}

meSharedPtr<void> meEntityPool::GetShared(meResource resource) const
{
    auto registry = RegistryFor(resource.type).access();
    return meResourcePool<meEntity>::GetShared(resource);
}

void meEntityPool::Destroy(meResource resource)
{
    auto registry = RegistryFor(resource.type).access();
    meResourcePool<meEntity>::Destroy(resource);
}

meEntity::~meEntity()
{
    DynArrayDestroy(header.dependencies);
    if (owner)
    {
        auto registry = owner->access();
        if (handle)
        {
            handle.destroy();
        }
    }
}

bool meEntityDeepCopy(const meTypeDescriptor&, SerializationContext&)
{
    return false;
}

void InitializeEntitySystem(EngineContext* ctx)
{
    meAllocator* allocator = &ctx->engineArena;
    ctx->entityGlobals = MENEW(allocator, meEntityGlobals);
    meEntityGlobals& globals = *ctx->entityGlobals;
    // Instantiate the mesh reference descriptor so reflection registers its type hash.
    UNUSED(&TD_METYPEDASSET<MAMesh>);
    for (meProtectedEntityRegistry* owner : { &globals.templateRegistry, &globals.liveRegistry })
    {
        auto registry = owner->access();
        registry->storage<meTransform>();
        registry->storage<EntityName>();
        registry->storage<BoundingBox>();
        registry->storage<meTypedAsset<MAMesh>>();
    }

    globals.entityPool = MENEW(allocator, meEntityPool, allocator, globals);
}

void DeinitializeEntitySystem(EngineContext* ctx)
{
    MEDELETE(&ctx->engineArena, meEntityPool, ctx->entityGlobals->entityPool);
    MEDELETE(&ctx->engineArena, meEntityGlobals, ctx->entityGlobals);
    ctx->entityGlobals = nullptr;
}

static void RegisterEntityLoader(meEventPayload payload)
{
    meAllocator* allocator = (meAllocator*)payload.payload;
    meEntityPool* pool = GetEntityGlobals().entityPool;
    meAssetRegisterLoader(MENEW(allocator, meAssetLoader, &TD_MEENTITY, pool, MAEntity));
}

MEEVENT_REGISTER_STATIC(registerAssetLoader, RegisterEntityLoader);

static bool meEntitySerializeComponents(meEntityHandle handle, SerializationContext& ctx)
{
    for (auto [id, storage] : handle.storage())
    {
        if (!storage.contains(handle.entity()))
        {
            continue;
        }
        u32 typeHash = storage.info().hash();
        meTypeDescriptor* type = meTypeDescriptorFind(typeHash);
        if (!type)
        {
            continue;
        }
        ctx.chunker->Do(typeHash);
        void* data = storage.value(handle.entity());
        if (!ChunkWithTypeDescriptor(*type, *ctx.chunker, data, ctx.allocator,
            ctx.parentType, ctx.outResult, ctx.rootContext))
        {
            return false;
        }
    }
    u32 endTypeHash = 0;
    ctx.chunker->Do(endTypeHash);
    return ctx.chunker->IsValid();
}

static bool meEntityDeserializeComponents(meEntityHandle handle, SerializationContext& ctx)
{
    while (ctx.chunker->IsValid())
    {
        u32 typeHash = 0;
        ctx.chunker->Do(typeHash);
        if (!typeHash)
        {
            return ctx.chunker->IsValid();
        }
        meTypeDescriptor* type = meTypeDescriptorFind(typeHash);
        meEntityRegistry& registry = *handle.registry();
        auto* storage = registry.storage(typeHash);
        if (!type || !storage)
        {
            LOG_WARN(Serialize, "Missing descriptor or storage for entity component {}", typeHash);
            return false;
        }
        if (storage->contains(handle.entity()))
        {
            return false;
        }
        auto inserted = storage->push(handle.entity());
        if (inserted == storage->end())
        {
            return false;
        }
        void* data = storage->value(handle.entity());
        if (!ChunkWithTypeDescriptor(*type, *ctx.chunker, data, ctx.allocator,
            ctx.parentType, ctx.outResult, ctx.rootContext))
        {
            return false;
        }
    }
    return false;
}

bool meEntitySerializer(const meTypeDescriptor&, SerializationContext& ctx)
{
    meEntity& entity = *(meEntity*)ctx.source.data;
    if (!entity.owner)
    {
        return false;
    }
    auto registry = entity.owner->access();
    if (!ChunkWithTypeDescriptor(TD_MESERIALIZEDHEADER, *ctx.chunker, &entity.header,
        ctx.allocator, ctx.parentType, ctx.outResult, ctx.rootContext))
    {
        return false;
    }
    return meEntitySerializeComponents(entity.handle, ctx);
}

bool meEntityDeserializer(const meTypeDescriptor&, SerializationContext& ctx)
{
    meEntity& entity = *(meEntity*)ctx.dest.data;
    if (!entity.owner)
    {
        return false;
    }
    auto registry = entity.owner->access();
    if (!entity.handle)
    {
        return false;
    }
    if (!ChunkWithTypeDescriptor(TD_MESERIALIZEDHEADER, *ctx.chunker, &entity.header,
        ctx.allocator, ctx.parentType, ctx.outResult, ctx.rootContext))
    {
        return false;
    }
    return meEntityDeserializeComponents(entity.handle, ctx);
}
