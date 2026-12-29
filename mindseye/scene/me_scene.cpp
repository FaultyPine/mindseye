#include "core/me_app.h"
#include "core/me_profile.h"
#include "me_scene.h"

#include "core/me_memory.h"
#define CGLTF_MALLOC(size) GetDefaultAllocator()->meAlloc(size).data
#define CGLTF_FREE(ptr) GetDefaultAllocator()->meFree(ptr)
#define CGLTF_IMPLEMENTATION
#include "external/cgltf.h"
#undef CGLTF_IMPLEMENTATION
#undef CGLTF_MALLOC
#undef CGLTF_FREE
#include "asset/me_asset.h"
#include "core/thread/me_task.h"
#include "asset/me_asset_import_gltf.h"
#include "asset/me_asset_index.h"
#include "core/me_log.h"
#include "core/me_command.h"
#include "editor/me_editor.h"
#include "scene/me_entity.h"
#include "scene/me_transform.h"
#include "platform/me_os.h"

ME_DEFINE_LOG_CATEGORY(Scene);

meScene::meScene()
{
    auto access = registry.access();
    mePrewarmRegistry(*access);
}

bool meScenePoolSystem::Init(EngineContext* engine)
{
	engine->sceneSystem = MENEW(&engine->engineArena, meSceneManager);
	engine->scenePool = MENEW(&engine->engineArena, meScenePool, &engine->engineArena, &engine->engineArena);
    return true;
}

bool meInitialSceneSystem::Init(EngineContext* engine)
{
	// start with a "blank" new scene
	engine->sceneSystem->rootScene = meAssetCreateNewAsset(MAScene, meResourceType_InstanceAsset);
    return true;
}

meScenePool& meScenePoolGet()
{
	return *GetEngineCtx()->scenePool;
}

void meSceneManager::Tick(EngineContext* ctx)
{
	CurrentScene().mainCamera.UpdateCameraWithUserInput(*ctx->osData);
}

void meSceneManager::UnloadCurrentScene()
{
	ME_PROFILE_FUNCTION();
    EngineContext* ctx = GetEngineCtx();

    if (ctx->editor)
    {
        ctx->editor->editorSelectedObj = {};
    }
    if (rootScene.isLoaded())
    {
        meAssetUnloadBlocking(SPAN_FROM_TYPED_SINGLE(rootScene));
        rootScene = {};
    }

    meAllocator* sceneAllocator = &ctx->engineSceneAllocator;
	sceneAllocator->meClear();
}

void meSceneManager::ChangeCurrentSceneAsync(StringView filename)
{
	ME_PROFILE_FUNCTION();
	MAID sceneIdent = meAssetIndexGetMAIDFromPath(filename);
    if (!sceneIdent || sceneIdent.GetType() != MAScene)
    {
        LOG_WARN(Scene, "Failed to change scene. Scene file {} doesn't map to a valid scene asset", LogSV(filename));
        return;
    }
    if (rootScene.id == sceneIdent)
    {
        return;
    }
    meAssetRequestLoadTemplate(&sceneIdent, 1, [](const meAsset& loaded)
    {
        meExternalCommand command = {};
        command.type = meExternalCommandType_MainThreadCmd;
        command.mainThreadCmd.fn = [loaded]()
        {
            EngineContext* engine = GetEngineCtx();
            meSceneManager& manager = *engine->sceneSystem;
            manager.UnloadCurrentScene();
            manager.rootScene = loaded;
            meEventPayload payload = {&manager.rootScene};
            engine->userApp.ActiveCallbacks().onSceneLoaded(payload);
        };
        meSendExternalCommand(command);
    });
}

// TODO: BVH
meSceneRaycastHit meSceneRaycast(meEntityRegistry& registry, const meRay& ray)
{
    ME_PROFILE_FUNCTION();
	meSceneRaycastHit result = {};
	f32 closestT = FLT_MAX;

    auto pickable = registry.view<meTransform, BoundingBox>(entt::exclude<EntityFlag_Hidden, EntityFlag_Disabled>);
    for (auto [entity, transform, bounds] : pickable.each())
    {
        glm::mat4 worldFromModel = transform.ToWorldFromModelMatrix();
        // transform the ray into model space and test against the model-space bounds, which handles rotations nicely
        glm::mat4 toModelFromWorld = glm::inverse(worldFromModel);
        glm::vec3 modelSpaceRayOrigin = glm::vec3(toModelFromWorld * glm::vec4(ray.origin, 1.0f));
        glm::vec3 modelSpaceRayDirection = glm::vec3(toModelFromWorld * glm::vec4(ray.direction, 0.0f));
        meRay modelSpaceRay = meRay{.origin = modelSpaceRayOrigin, .direction = modelSpaceRayDirection};

		f32 t = 0.0f;
		if (meRayIntersectsAABB(modelSpaceRay, bounds.min, bounds.max, t))
		{
			if (t < closestT)
			{
				closestT = t;
				result.entity = meEntityHandle(registry, entity);
				result.distance = t;
				result.point = ray.origin + ray.direction * t;
			}
		}
	}

	return result;
}

void meScene::Destroy()
{
    DynArrayDestroy(entities);
    DynArrayDestroy(header.dependencies);
}

bool meSceneDeepCopy(const meTypeDescriptor&, SerializationContext&)
{
    return false;
}

meScene& meSceneManager::CurrentScene()
{
    return *(meScene*)rootScene.runtimeContent.get();
}

struct meSceneAssetLoader : public meAssetLoader
{
	using meAssetLoader::meAssetLoader;

    virtual bool meAssetImport(OSFileReference importThis) override
    {
        ME_PROFILE_FUNCTION();
        StringView sceneFilePath = importThis.GetPath();
		if (FindInString(sceneFilePath, STRING_LIT(".gltf")) != -1 ||
			FindInString(sceneFilePath, STRING_LIT(".glb")) != -1)
		{
            return meAssetImportGltfScene(importThis);
		}
		LOG_ERROR(Scene, "Failed to import scene because the file being imported doesn't have a known gltf extension (.gltf, .glb)");
        return false;
    }

    bool meAssetInitializeRuntime(meAsset& asset) override
    {
        meScene& scene = *(meScene*)asset.runtimeContent.get();
        for (DynArray_Foreach(scene.entities, i))
        {
            meTypedAsset<MAEntity>& reference = scene.entities[i];
            if (!reference.id || reference.id.GetType() != MAEntity)
            {
                return false;
            }
            ScopedAssetLockR<meEntity> entityTemplate(reference);
            if (!entityTemplate)
            {
                return false;
            }
            auto templates = GetEntityGlobals().templateRegistry.access();
            auto registry = scene.registry.access();
            if (!meEntityInstantiate(*registry, *entityTemplate))
            {
                return false;
            }
        }
        return true;
    }

	static void RegisterAssetLoader(meEventPayload payload)
	{
		meAllocator* allocator = (meAllocator*)payload.payload;
		meAssetRegisterLoader(MENEW(allocator, meSceneAssetLoader, &TD_MESCENE, &meScenePoolGet(), meAssetType::MAScene));
	}
};

MEEVENT_REGISTER_STATIC(registerAssetLoader, meSceneAssetLoader::RegisterAssetLoader);
