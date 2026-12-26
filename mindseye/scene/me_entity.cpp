
#include "me_entity.h"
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

void InitializeEntitySystem(EngineContext* ctx)
{
    ctx->entityGlobals = MENEW(&ctx->engineArena, meEntityGlobals);
}

void DeinitializeEntitySystem(EngineContext* ctx)
{
    MEDELETE(&ctx->engineArena, meEntityGlobals, ctx->entityGlobals);
}

bool meEntitySerializer(const meTypeDescriptor&, SerializationContext& ctx)
{
    meEntity& entity = *(meEntity*)ctx.source.data;
    meEntityHandle& handle = entity.handle;
    bool result = true;
    for (auto [id, storage] : handle.storage())
    {
        if (storage.contains(handle))
        {
            const entt::type_info& info = storage.info();
            void* componentData = storage.value(handle);
            u32 typeHash = info.hash();
            if (meTypeDescriptor* typeDesc = meTypeDescriptorFind(typeHash))
            {
                ctx.chunker->Do(typeHash);
                result &= ChunkWithTypeDescriptor(*typeDesc, *ctx.chunker, componentData, ctx.allocator, ctx.parentType, ctx.outResult, ctx.rootContext);
            }
            // NOTE: it is okay to have components on an entity that are not reflected. Those will simply not be serialized
        }
    }
    u32 endTypeHash = 0; // after all components is a 0 type hash that indicates end so deserializer knows where to stop
    ctx.chunker->Do(endTypeHash);
    return result;
}

bool meEntityDeserializer(const meTypeDescriptor& td, SerializationContext& ctx)
{
    bool result = true;
    meEntity& destEntity = *(meEntity*)ctx.dest.data;
    meEntityHandle& destHandle = destEntity.handle;
    meEntityRegistry& registry = GetEntityGlobals().registry;
    destHandle = meEntityHandle(registry, registry.create());
    u32 typeHash = 0;
    ctx.chunker->Do(typeHash);
    while (typeHash != 0 && ctx.chunker->IsValid())
    {
        if (meTypeDescriptor* typeDesc = meTypeDescriptorFind(typeHash))
        {
            if (auto* pool = destHandle.registry()->storage(typeHash); pool)
            {
                ME_ASSERT(!pool->contains(destHandle.entity()));
                pool->push(destHandle.entity());
                void* newComponentMem = pool->value(destHandle.entity());
                typeDesc->setToDefaultsFn(newComponentMem);
                result &= ChunkWithTypeDescriptor(*typeDesc, *ctx.chunker, newComponentMem, ctx.allocator, ctx.parentType, ctx.outResult, ctx.rootContext);
            }
            else
            {
                LOG_WARN(Serialize, "Couldn't find component storage during entity deserialization. Make sure to pre-warm the registry with all component types. type = {}", LogSV(typeDesc->name));
                result = false;
                break;
            }
        }
        else
        {
            LOG_WARN(Serialize, "Failed to find type descriptor for a component serialized on an entity. type hash = {}", typeHash);
            result = false;
            break;
        }
        ctx.chunker->Do(typeHash);
    }
    if (!result)
    {
        destHandle.destroy();
    }
    return result && ctx.chunker->IsValid();
}
