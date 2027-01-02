#pragma once

#include "render/me_camera.h"
#include "scene/me_entity.h"
#include "editor/me_asset_editor.h"
#include "core/containers/me_hybrid_array.h"
#include "core/me_filesystem.h"

struct InspectorWindow
{
    meAsset currentAsset = {};
    bool active = false;
};

struct EditorContext
{
	meCamera editorCamera = {};
	HybridArray<InspectorWindow, 4> inspectors = {};
    meEntityHandle editorSelectedObj = {}; // TODO: will be multiple in the future
	AssetEditorContext assetEditor = {};

	meFsPath editProjectSettingsPath = {};
	bool showUserSettings = false;
};

EditorContext& meEditorGetCtx();

void meEditorInitialize(EngineContext* ctx);
void meEditorTick(EngineContext* ctx);

void meEditorOnEntitySelect(meEntityHandle entity, bool isSelected);
