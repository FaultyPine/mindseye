
#include "me_entity.h"
#include "me_transform.h"
#include "me_scene.h"
#include "core/me_app.h"
#include "core/me_defines.h"
#include "core/me_log.h"
#include "core/me_memory.h"
#include "reflector/reflection_types.h"
#include "core/me_serialize.h"
#include "core/me_chunker.h"
#include "core/containers/me_hybrid_array.h"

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

static thread_local meProtectedEntityRegistry* currentRegistry = nullptr;

meProtectedEntityRegistry& meGetCurrentRegistry()
{
    if (currentRegistry)
    {
        return *currentRegistry;
    }
    return GetEngineCtx()->sceneSystem->CurrentScene().registry;
}

void meSetCurrentRegistry(meProtectedEntityRegistry* registry)
{
    currentRegistry = registry;
}

meResource meEntityPool::Create(meResourceCreateParams params)
{
    auto registry = globals.templateRegistry.access();
    meResource resource = meResourcePool<meEntity>::Create(params);
    meEntity& entity = Get(resource);
    entity.handle = meEntityHandle(*registry, registry->create());
    return resource;
}

meSharedPtr<void> meEntityPool::GetShared(meResource resource) const
{
    auto registry = globals.templateRegistry.access();
    return meResourcePool<meEntity>::GetShared(resource);
}

void meEntityPool::Destroy(meResource resource)
{
    auto registry = globals.templateRegistry.access();
    meResourcePool<meEntity>::Destroy(resource);
}

meEntity::~meEntity()
{
    DynArrayDestroy(header.dependencies);
    if (handle.registry())
    {
        auto registry = GetEntityGlobals().templateRegistry.access();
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

bool meEntitySystem::Init(EngineContext* ctx)
{
    meAllocator* allocator = &ctx->engineArena;
    ctx->entityGlobals = MENEW(allocator, meEntityGlobals);
    meEntityGlobals& globals = *ctx->entityGlobals;
    // Instantiate the mesh reference descriptor so reflection registers its type hash.
    UNUSED(&TD_METYPEDASSET<MAMesh>);
    auto registry = globals.templateRegistry.access();
    mePrewarmRegistry(*registry);
    globals.entityPool = MENEW(allocator, meEntityPool, allocator, globals);
    return true;
}

void mePrewarmRegistry(meEntityRegistry& registry)
{
   	meTypeDescriptorRegistry& typeDescRegistry = meTypeDescriptorGetRegistry();
    for (auto& [hash, typeDesc] : typeDescRegistry)
    {
        // TODO: add registry prewarm functions to type descriptors so we can prewarm them by
        // tagging component types as MEREFLECT(component) which automatically does it here
    }
    registry.storage<meTransform>();
    registry.storage<EntityName>();
    registry.storage<BoundingBox>();
    registry.storage<meTypedAsset<MAMesh>>();
    registry.storage<EntityTemplateSource>();
    registry.storage<EntityFlag_Disabled>();
    registry.storage<EntityFlag_Hidden>();
    registry.storage<EntityFlag_Selected>();
    registry.storage<meHierarchy>();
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

static bool CopyComponent(meEntityRegistry::common_type& target, entt::entity dest,
    meEntityRegistry::common_type& storage, entt::entity source)
{
    if (target.info() != storage.info())
    {
        return false;
    }
    if (target.contains(dest))
    {
        return false;
    }
    auto inserted = target.push(dest, storage.value(source));
    return inserted != target.end();
}

bool meEntityCopyComponents(meEntityHandle dest, meEntityHandle source)
{
    if (!dest || !source || dest == source)
    {
        return false;
    }

    HybridArray<meEntityRegistry::common_type*, 8> copied;
    for (auto [id, storage] : source.storage())
    {
        // TODO: copying meHierarchy and the entityflags_selected tag probably doesnt make sense
        // for those, we should skip them. Need to add a way to tag some extra metadata on component types
        meEntityRegistry::common_type* target = dest.registry()->storage(id);
        if (target && CopyComponent(*target, dest.entity(), storage, source.entity()))
        {
            copied.push_back(target);
            continue;
        }

        while (copied.size())
        {
            copied.pop()->erase(dest.entity());
        }
        return false;
    }
    return true;
}

meEntityHandle meEntityClone(meEntityRegistry& registry, meEntityHandle source)
{
    meEntityHandle dest(registry, registry.create());
    if (!meEntityCopyComponents(dest, source))
    {
        dest.destroy();
        return {};
    }
    return dest;
}

meEntityHandle meEntityInstantiate(meEntityRegistry& registry, const meEntity& entityTemplate)
{
    MAID templateID = entityTemplate.header.assetHeader;
    if (!templateID || templateID.GetType() != MAEntity)
    {
        return {};
    }
    meEntityHandle instance = meEntityClone(registry, entityTemplate.handle);
    if (instance)
    {
        instance.emplace_or_replace<EntityTemplateSource>(templateID);
    }
    return instance;
}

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
    auto registry = GetEntityGlobals().templateRegistry.access();
    if (!entity.handle)
    {
        return false;
    }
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
    auto registry = GetEntityGlobals().templateRegistry.access();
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
