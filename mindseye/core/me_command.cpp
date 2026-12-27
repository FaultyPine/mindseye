#include "me_command.h"
#include "external/concurrentqueue/concurrentqueue.h"

// TODO: these are heavy includes i think. Would be nice to not have to spread these across the editor and here.
#include "res/IconsFontAwesome6.h"
#include "external/ImGuiNotify.hpp"

#include "core/me_app.h"
#include "core/me_log.h"
#include "core/me_math.h"
#include "asset/me_asset.h"
#include "core/thread/me_task.h"
#include "asset/me_asset_index.h"
#include "scene/me_scene.h"
#include "scene/me_entity.h"
#include "platform/me_os.h"
#include "core/me_filesystem.h"
#include "editor/me_editor.h"

ME_DEFINE_LOG_CATEGORY(Command);

struct meCommandQueues
{
    moodycamel::ConcurrentQueue<meExternalCommand> externalCommandQueue;
};

static void HandleCreateAsset(const meCmdCreateNewAsset& cmd)
{
	meAsset newAsset = meAssetCreateNewAsset(cmd.type, meResourceType_TemplateAsset, cmd.path);
	meTaskGraph writeReq = meAssetRequestWriteTemplate(meSpanTyped<MAID>(&newAsset.id, 1));
	UNUSED(writeReq);
}

static void HandleChangeScene(const meCmdChangeScene& cmd)
{
	EngineContext* engine = GetEngineCtx();
	StringView sceneFile = cmd.path;
	meFsNormalizePathSeperators(sceneFile);
	engine->sceneSystem->ChangeCurrentSceneAsync(sceneFile);
}

static void HandleSaveAsset(const meCmdSaveAsset& cmd)
{
    if (!cmd.asset.IsTemplateAsset())
    {
        LOG_WARN(Command, "Currently not supporting saving non-template assets");
    }
    MAID maid = cmd.asset;
	meAsset* asset = meAssetTryGetTemplate(maid);
	if (!asset)
	{
        LOG_WARN(Command, "Tried to save asset, but the header doesn't point to a valid loaded asset");
		return;
	}

    StringView filePath = meAssetIndexGetFilesystemPath(maid);
	if (filePath)
	{
		meFsNormalizePathSeperators(filePath);
		filePath = meAssetEnsurePathHasGoodExtension(filePath, maid.GetType());
		filePath = meAssetGetRelPathForResource(filePath);
		meAssetIndexRegisterRelation(filePath, maid);
	}

    meAssetRequestWriteTemplate(meSpanTyped<MAID>(&maid, 1));
}

static InspectorWindow* FindInspectorForAsset(EditorContext& editor, MAID assetID)
{
    for (u32 i = 0; i < editor.inspectors.size(); i++)
    {
        if (editor.inspectors[i].currentAsset.id == assetID)
            return &editor.inspectors[i];
    }

    return nullptr;
}

static void SetEntitySelected(const meTypedAsset<MAEntity>& asset, bool selected)
{
    ScopedAssetLockW<meEntity> entity(asset);
    if (!entity)
    {
        return;
    }
    auto registry = entity->owner->access();
    meEditorOnEntitySelect(entity->handle, selected);
}

static void HandlePickEntity(const meCmdPickEntity& cmd)
{
	EngineContext* engine = GetEngineCtx();
	EditorContext& editor = *engine->editor;
	meScene* currentScene = &engine->sceneSystem->CurrentScene();

	meCamera& cam = editor.editorCamera;
	glm::mat4 view = cam.GetViewFromWorldMatrix();
	glm::mat4 proj = cam.GetProjectionFromViewMatrix();

	meRay ray = meScreenPointToRay(cmd.screenPos, engine->osData->windowWidth, engine->osData->windowHeight, view, proj);

	meSceneRaycastHit hit = meSceneRaycast(*currentScene, ray);

    if (editor.editorSelectedObj != hit.entity)
    {
        if (editor.editorSelectedObj.id || editor.editorSelectedObj.runtimeHandle)
        {
            SetEntitySelected(editor.editorSelectedObj, false);
        }
        if (hit)
        {
            SetEntitySelected(hit.entity, true);
        }
	}
	editor.editorSelectedObj = hit.entity;

    if (!hit) return;

    if (InspectorWindow* inspector = FindInspectorForAsset(editor, hit.entity.id))
    {
        inspector->active = true;
        inspector->currentAsset = hit.entity;
        return;
    }

    InspectorWindow inspector = {};
    inspector.active = true;
    inspector.currentAsset = hit.entity;
    editor.inspectors.push_back(inspector);
}

static void OnAssetImported(const OSFileReference& file, bool success)
{
    String filename = meFsGetFileFromFullPath(file.GetPath());
    meExternalCommand cmd = {};
    cmd.type = meExternalCommandType_MainThreadCmd;
    cmd.mainThreadCmd.fn = [filename, success]()
    {
        ImGui::InsertNotification({success ? ImGuiToastType::Info : ImGuiToastType::Error, 3000,
            StringFormatTmp("%s " STRING_FMT, success ? "Imported" : "Failed to import", STRING_VAARGS(filename)).cstr()});
    };
    meSendExternalCommand(cmd);
}

static void HandleImportAsset(const meCmdImportAsset& cmd)
{
    OSFileReference importFile{};
    importFile.InitWithoutOpening(cmd.inPath);
    auto importRequest = tuplet::make_tuple(importFile, cmd.type);
    meAssetRequestImport(SPAN_FROM_TYPED_SINGLE(importRequest), OnAssetImported);
}

static void DispatchExternalCommand(const meExternalCommand& cmd)
{
	switch (cmd.type)
	{
		case meExternalCommandType_ChangeScene:
			HandleChangeScene(cmd.changeScene);
			break;
		case meExternalCommandType_SaveAsset:
			HandleSaveAsset(cmd.saveAsset);
			break;
		case meExternalCommandType_CreateAsset:
			HandleCreateAsset(cmd.createAsset);
			break;
		case meExternalCommandType_PickEntity:
			HandlePickEntity(cmd.pickEntity);
			break;
		case meExternalCommandType_MainThreadCmd:
			cmd.mainThreadCmd.fn();
			break;
        case meExternalCommandType_ImportAsset:
            HandleImportAsset(cmd.importAsset);
            break;
        default:
        {
            LOG_ERROR(Command, "Unknown command type {}", (s32)cmd.type);
            ME_ASSERT(false);
        }
	}
}

void meInitMainThreadCommandQueue()
{
    EngineContext* engine = GetEngineCtx();
    engine->commandQueues = MENEW(&engine->engineArena, meCommandQueues);
}

void meShutdownMainThreadCommandQueue()
{
    EngineContext* engine = GetEngineCtx();
    MEDELETE(&engine->engineArena, meCommandQueues, engine->commandQueues);
    engine->commandQueues = nullptr;
}

void meSendExternalCommand(meExternalCommand cmd)
{
    GetEngineCtx()->commandQueues->externalCommandQueue.enqueue(cmd);
}

void meFlushMainThreadCommands()
{
    meCommandQueues& queues = *GetEngineCtx()->commandQueues;
    meExternalCommand cmd;
    while (queues.externalCommandQueue.try_dequeue(cmd))
    {
        DispatchExternalCommand(cmd);
    }
}
