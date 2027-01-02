#include "core/containers/dynarray.h"
#include "core/containers/me_span.h"
#include "core/me_defines.h"
#include "core/me_log.h"
#include "core/me_app.h"
#include "core/me_serialize.h"
#include "me_editor.h"

#include "external/bgfx/bgfx/3rdparty/dear-imgui/imgui.h"
#include "core/me_memory.h"
#include "core/me_string.h"
#include "platform/me_os.h"

#ifdef COMPILER_CLANG
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmacro-redefined"
#endif
#include "res/IconsFontAwesome6.h"
#include "ImGuiNotify.hpp"
#include "res/fa-solid-900.h"
#ifdef COMPILER_CLANG
#pragma GCC diagnostic pop
#endif

#include "core/me_event.h"
#include "core/me_command.h"
#include "asset/me_asset.h"
#include "core/thread/me_task.h"
#include "asset/me_asset_index.h"
#include "scene/me_scene.h"
#include "core/me_filesystem.h"

ME_DEFINE_LOG_CATEGORY(Editor);

EditorContext& meEditorGetCtx()
{
	return *GetEngineCtx()->editor;
}

static void QueueBasicNotification(StringView msg, ImGuiToastType type)
{
    String owningMsg = String(msg);
    meExternalCommand cmd = {};
	cmd.type = meExternalCommandType_MainThreadCmd;
	cmd.mainThreadCmd.fn = [owningMsg, type]()
	{
		ImGui::InsertNotification({type, 3000, owningMsg.cstr()});
	};
	meSendExternalCommand(cmd);
}

static void QueueAssetNotification(MAID id, const char* action)
{
    StringView diskPath = meAssetIndexGetFilesystemPath(id);
    QueueBasicNotification(StringFormatTmp("Finished %s " STRING_FMT, action, STRING_VAARGS(diskPath)), ImGuiToastType::Info);
}

void meEditorOnAssetFinishedLoading(meEventPayload payload)
{
	QueueAssetNotification(*(MAID*)payload.payload, "loading");
}
void meEditorOnAssetFinishedWriting(meEventPayload payload)
{
	QueueAssetNotification(*(MAID*)payload.payload, "writing");
}

bool meStringEditorRender(EditorRenderContext& ctx)
{
	String& value = *(String*)ctx.data;
	Allocation storage = MEALLOC(GetTLScratch(), value.len + ME_PATH_MAX);
	char* buffer = (char*)storage.data;
	if (value.len)
	{
		ME_MEMCPY(buffer, value.data, value.len);
	}
	buffer[value.len] = '\0';
	if (!ImGui::InputTextWithHint("##v", "Enter text here...", buffer, storage.size))
	{
		return false;
	}
	value = String(StringFromCString(buffer), value.allocator);
	return true;
}

bool DrawPathForEditorRender(EditorRenderContext& ctx, meFilePickerFlags flags)
{
    String& fieldData = *(String*)ctx.data;

	float buttonWidth = ImGui::GetFrameHeight();
	float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
	float pathWidth = ImGui::GetContentRegionAvail().x - buttonWidth - spacing;
	if (pathWidth < 60.0f) pathWidth = 60.0f;

	char emptyPath[] = "";
	char* pathData = fieldData ? fieldData.data : emptyPath;
	u64 pathDataSize = fieldData ? fieldData.len + 1 : sizeof(emptyPath);

	ImGui::SetNextItemWidth(pathWidth);
	ImGui::InputTextWithHint("##path", "(none)", pathData, pathDataSize, ImGuiInputTextFlags_ReadOnly);
	ImGui::SameLine();

    if (ImGui::SmallButton("+"))
    {
        if (FilesystemPathPicker("Select a path", fieldData, flags))
        {
            return true;
        }
    }
    return false;
}

bool meFsPathEditorRender(EditorRenderContext& ctx)
{
    return DrawPathForEditorRender(ctx, meFilePickerFlags(0));
}

bool meFsFolderEditorRender(EditorRenderContext& ctx)
{
    return DrawPathForEditorRender(ctx, meFilePickerFlags(NTH_BIT(meFilePickerFlags_Folder)));
}

static void SetupImGuiDraculaStyle()
{
	ImGuiStyle& style = ImGui::GetStyle();
	ImVec4* colors = style.Colors;

	// --- 1. Sizing and Spacing (Clean & Balanced) ---
	style.WindowPadding = ImVec2(10.0f, 10.0f);
	style.FramePadding = ImVec2(6.0f, 4.0f);
	style.ItemSpacing = ImVec2(8.0f, 6.0f);
	style.ScrollbarSize = 14.0f;
	style.GrabMinSize = 12.0f;

	// --- 2. Borders & Rounding ---
	style.WindowRounding = 6.0f;
	style.FrameRounding = 4.0f;
	style.PopupRounding = 4.0f;
	style.ScrollbarRounding = 12.0f;
	style.GrabRounding = 4.0f;
	style.TabRounding = 4.0f;

	style.WindowBorderSize = 1.0f;
	style.FrameBorderSize = 1.0f;

	// --- 3. The Dracula Color Palette ---
	colors[ImGuiCol_Text] = ImVec4(0.97f, 0.97f, 0.95f, 1.00f);
	colors[ImGuiCol_TextDisabled] = ImVec4(0.38f, 0.45f, 0.64f, 1.00f);

	colors[ImGuiCol_WindowBg] = ImVec4(0.16f, 0.16f, 0.21f, 1.00f);
	colors[ImGuiCol_ChildBg] = ImVec4(0.16f, 0.16f, 0.21f, 0.00f);
	colors[ImGuiCol_PopupBg] = ImVec4(0.16f, 0.16f, 0.21f, 0.96f);

	colors[ImGuiCol_Border] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);

	colors[ImGuiCol_FrameBg] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_FrameBgHovered] = ImVec4(0.38f, 0.45f, 0.64f, 1.00f);
	colors[ImGuiCol_FrameBgActive] = ImVec4(0.48f, 0.55f, 0.74f, 1.00f);

	colors[ImGuiCol_TitleBg] = ImVec4(0.13f, 0.14f, 0.18f, 1.00f);
	colors[ImGuiCol_TitleBgActive] = ImVec4(0.16f, 0.16f, 0.21f, 1.00f);
	colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.13f, 0.14f, 0.18f, 1.00f);

	colors[ImGuiCol_MenuBarBg] = ImVec4(0.13f, 0.14f, 0.18f, 1.00f);

	colors[ImGuiCol_ScrollbarBg] = ImVec4(0.16f, 0.16f, 0.21f, 1.00f);
	colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.38f, 0.45f, 0.64f, 1.00f);
	colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.48f, 0.55f, 0.74f, 1.00f);

	colors[ImGuiCol_CheckMark] = ImVec4(0.31f, 0.98f, 0.48f, 1.00f);
	colors[ImGuiCol_SliderGrab] = ImVec4(0.74f, 0.58f, 0.98f, 1.00f);
	colors[ImGuiCol_SliderGrabActive] = ImVec4(0.84f, 0.68f, 1.00f, 1.00f);
	colors[ImGuiCol_Button] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_ButtonHovered] = ImVec4(1.00f, 0.47f, 0.78f, 1.00f);
	colors[ImGuiCol_ButtonActive] = ImVec4(0.80f, 0.37f, 0.62f, 1.00f);
	colors[ImGuiCol_Header] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_HeaderHovered] = ImVec4(0.38f, 0.45f, 0.64f, 1.00f);
	colors[ImGuiCol_HeaderActive] = ImVec4(0.48f, 0.55f, 0.74f, 1.00f);

	colors[ImGuiCol_Tab] = ImVec4(0.16f, 0.16f, 0.21f, 1.00f);
	colors[ImGuiCol_TabHovered] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_TabSelected] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_TabDimmed] = ImVec4(0.13f, 0.14f, 0.18f, 1.00f);
	colors[ImGuiCol_TabDimmedSelected] = ImVec4(0.16f, 0.16f, 0.21f, 1.00f);

	colors[ImGuiCol_TableHeaderBg] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_TableBorderStrong] = ImVec4(0.38f, 0.45f, 0.64f, 1.00f);
	colors[ImGuiCol_TableBorderLight] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);

	colors[ImGuiCol_PlotLines] = ImVec4(0.55f, 0.91f, 0.99f, 1.00f);
	colors[ImGuiCol_TextSelectedBg] = ImVec4(0.27f, 0.28f, 0.35f, 1.00f);
	colors[ImGuiCol_NavCursor] = ImVec4(0.74f, 0.58f, 0.98f, 1.00f);

#ifdef IMGUI_HAS_DOCK
	colors[ImGuiCol_DockingPreview] = ImVec4(0.74f, 0.58f, 0.98f, 0.50f);
	colors[ImGuiCol_DockingEmptyBg] = ImVec4(0.16f, 0.16f, 0.21f, 1.00f);
#endif
}

void meEditorInitialize(EngineContext* engine)
{
	engine->editor = MENEW(&engine->engineArena, EditorContext);

	meEventSubscribe(engine->assetSystem->assetFinishedLoadingEvent, meEditorOnAssetFinishedLoading);
	meEventSubscribe(engine->assetSystem->assetFinishedWritingEvent, meEditorOnAssetFinishedWriting);

	SetupImGuiDraculaStyle();

	ImGui::GetIO().Fonts->AddFontDefault();

	float baseFontSize = 16.0f;
	float iconFontSize = baseFontSize * 2.0f / 3.0f; // FontAwesome fonts need to have their sizes reduced by 2.0f/3.0f in order to align correctly

	static constexpr ImWchar iconsRanges[] = {ICON_MIN_FA, ICON_MAX_16_FA, 0};
	ImFontConfig iconsConfig;
	iconsConfig.MergeMode = true;
	iconsConfig.PixelSnapH = true;
	iconsConfig.GlyphMinAdvanceX = iconFontSize;
	ImGui::GetIO().Fonts->AddFontFromMemoryCompressedTTF(fa_solid_900_compressed_data, fa_solid_900_compressed_size, iconFontSize, &iconsConfig, iconsRanges);

	meAssetEditorInitialize(engine->editor->assetEditor);
}


static void DrawAssetInspector(EditorContext& editor, InspectorWindow& inspector)
{
    meAsset& asset = inspector.currentAsset;
    StringView title = StringFormatTmp(
        ICON_FA_CIRCLE_INFO " Inspector###Inspector_%u_%u",
        asset.id.GetType(),
        (u32)asset.id.GetID());

	ImGui::SetNextWindowSize(ImVec2(340, 500), ImGuiCond_FirstUseEver);
	if (!ImGui::Begin(title.cstr(), &inspector.active))
	{
        ImGui::End();
		return;
	}

    if (!asset.isLoaded() && asset.isValid())
    {
        // if it's not loaded, assume we want to inspect the template asset
        // if it's an instance, it must already be loaded by definition
        meAssetRequestLoadTemplate(&asset.id, 1);
        ImGui::Text("Loading asset...");
        ImGui::End();
        return;
    }

    StringView assetName = meAssetIndexGetFilesystemPath(asset);
	ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.13f, 0.14f, 0.18f, 1.00f));
	ImGui::BeginChild("##inspector_header", ImVec2(0, 56), ImGuiChildFlags_Borders);
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.74f, 0.58f, 0.98f, 1.00f));
		ImGui::Text(ICON_FA_CUBE);
		ImGui::PopStyleColor();
		ImGui::SameLine();

        if (assetName)
        {
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
            ImGui::InputText("##asset_name", (char*)assetName.cstr(), assetName.len, ImGuiInputTextFlags_ReadOnly);
        }
	}
	ImGui::EndChild();
	ImGui::PopStyleColor();

	ImGui::Spacing();

	if (asset.IsTemplateAsset() && ImGui::Button(ICON_FA_DIAGRAM_PROJECT " Open in Asset Editor"))
	{
		meAssetEditorOpen(editor.assetEditor, inspector.currentAsset);
	}

	ImGui::Spacing();

	const ImGuiTableFlags tableFlags =
		ImGuiTableFlags_BordersInnerH |
		ImGuiTableFlags_Resizable |
		ImGuiTableFlags_SizingFixedFit |
		ImGuiTableFlags_PadOuterX;

	if (ImGui::BeginTable("##inspector_props", 2, tableFlags))
	{
		ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 120.0f);
		ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 180.0f);
		ScopedAssetOpaqueLockW lockedAsset(asset);
        meTypeDescriptor* assetTypeDesc = lockedAsset.Loader() ? lockedAsset.Loader()->assetTypeDesc : nullptr;
		meSharedPtr<void> assetData = lockedAsset.Get();
		bool didUserChangeSomething = assetTypeDesc && assetData && DrawStructFields(*assetTypeDesc, (u8*)assetData.get());
        if (didUserChangeSomething)
        {
            // Not supporting template asset editing in the inspector - it's only for runtime stuff
            if (assetName)
            {
                LOG_INFO(Editor, "User edited runtime object {}", LogSV(assetName));
            }
        }

		ImGui::EndTable();
	}

	ImGui::End();
}


template <typename T>
void saveConfigFn(
    T data,
    const meFsPath& destTmp)
{
    meTaskGraph task = meTaskGraph::Create();
    meFsPath dest = destTmp; // copy here since we pass a reference in and we need the task to own that memory
    task.emplace([data, dest](){
        String configDestPath = dest;
        if (!configDestPath)
        {
            QueueBasicNotification(STRING_LIT("Invalid project config path"), ImGuiToastType::Error);
            return;
        }
        bool saved = SerializeToFileBlocking(configDestPath, SPAN_FROM(data), meTypeDescriptorFind<T>());
        if (saved)
        {
            QueueBasicNotification(STRING_LIT("Successfully saved config"), ImGuiToastType::Success);
        }
        else
        {
            QueueBasicNotification(STRING_LIT("Failed to save config"), ImGuiToastType::Error);
        }
    });
   	meAssetSystemGet().assetTasks->Submit(task);
}

void meEditorTick(EngineContext* engine)
{
	EditorContext& editor = meEditorGetCtx();

	// Entity picking on left click (only when cursor is free / not captured by camera)
	if (engine->osData->cursorState == FREE &&
		engine->osData->mouseState.IsMouseButtonJustPressed(LBUTTON) &&
		!ImGui::GetIO().WantCaptureMouse)
	{
		meExternalCommand cmd = {};
		cmd.type = meExternalCommandType_PickEntity;
		cmd.pickEntity.screenPos = engine->osData->mouseState.mousePosScreen;
		meSendExternalCommand(cmd);
	}

    // TODO: debug draw main scene camera
	// engine->sceneSystem->CurrentScene().mainCamera.cameraPos
    for (u32 i = 0; i < editor.inspectors.size(); i++)
    {
        if (!editor.inspectors[i].active) continue;
        DrawAssetInspector(editor, editor.inspectors[i]);
    }

	meAssetEditorTick(editor.assetEditor);
	editor.editorCamera.UpdateCameraWithUserInput(*engine->osData);

	// Notifications style setup
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f); // Disable round borders
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f); // Disable borders
	// Notifications color setup
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.10f, 0.10f, 0.10f, 1.00f)); // Background color
	// Main rendering function
	ImGui::RenderNotifications();
	// Argument MUST match the amount of ImGui::PushStyleVar() calls
	ImGui::PopStyleVar(2);
	// Argument MUST match the amount of ImGui::PushStyleColor() calls
	ImGui::PopStyleColor(1);

	ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 5.0f);
	if (ImGui::BeginMainMenuBar())
	{
    	if (ImGui::BeginMenu("Project"))
    	{
            if (ImGui::MenuItem("New"))
            {
                meFsPath newProjectPath = {};
                while (!FilesystemPathPicker("Select the folder, and specify a (file) name for the new project", newProjectPath) || !newProjectPath)
                {}
                newProjectPath = meFsPath(meFsEnsurePathHasThisExtension(newProjectPath, STRING_LIT("config")));
                meFsFolder newProjectFolder = msFsGetDirFromPath(newProjectPath);
                meAppConfig newProjectConfig = {};
                newProjectConfig.appName = STRING_LIT("Unnamed Project");
                newProjectConfig.resourcesDir = StringFormatTmp(STRING_FMT "/data", STRING_VAARGS(newProjectFolder));
                saveConfigFn<meAppConfig>(newProjectConfig, newProjectPath);
            }
            if (ImGui::MenuItem("Edit Settings"))
            {
                if (!FilesystemPathPicker("Select the project config file to edit", editor.editProjectSettingsPath, NTH_BIT(meFilePickerFlags_FileMustExist)))
                {
                    LOG_WARN(Editor, "Picked bad project config path");
                }
            }
            if (ImGui::MenuItem("User settings"))
            {
                editor.showUserSettings = true;
            }
            // TODO: swaps the project set in the meUserConfig, then quits and reboots the whole process
            // if (ImGui::MenuItem("Change Current Project"))
            // {

            // }
            ImGui::EndMenu();
    	}
		if (ImGui::BeginMenu("Asset"))
		{
			if (ImGui::BeginMenu("New"))
			{
                meExternalCommand cmd = {};
                cmd.type = meExternalCommandType_CreateAsset;
                cmd.createAsset.type = MABadData;
                for (u32 i = 0; i < NUM_ASSET_TYPES; i++)
                {
                    StringView assetTypeStr = meAssetTypeToString((meAssetType)i);
                    if (ImGui::MenuItem(assetTypeStr.cstr()))
                    {
                        cmd.createAsset.type = (meAssetType)i;
                        break;
                    }
                }
                if (cmd.createAsset.type != MABadData)
                {
                    FilesystemPathPicker("New asset destionation", cmd.createAsset.path);
                    meSendExternalCommand(cmd);
                }
                ImGui::EndMenu();
			}
            if (ImGui::BeginMenu("Open"))
            {
                meExternalCommand cmd = {};
                for (u32 i = 0; i < NUM_ASSET_TYPES; i++)
                {
                    meAssetType assetType = (meAssetType)i;
                    StringView assetTypeStr = meAssetTypeToString(assetType);
                    if (ImGui::BeginMenu(assetTypeStr.cstr()))
                    {
                        // simple stupid thing for now, in the future: a typical asset browser or maybe something else
                        auto pathToAssetsMap = meAssetIndexGetRO().pathToAssetsMap.access();
                        for (const auto& [path, assetID] : *pathToAssetsMap)
                        {
                            if (assetID.GetType() != assetType) continue;
                            if (ImGui::MenuItem(path.cstr()))
                            {
                                MAID maid = assetID;
                                meAssetRequestLoadTemplate(&maid, 1);
                                if (meAsset* tmplAsset = meAssetTryGetTemplate(maid))
                                {
                                    meAssetEditorOpen(editor.assetEditor, *tmplAsset);
                                }
                            }
                        }
                        ImGui::EndMenu();
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Import"))
            {
                meExternalCommand cmd = {};
                cmd.type = meExternalCommandType_ImportAsset;
                cmd.importAsset.type = MABadData;
                for (u32 i = 0; i < NUM_ASSET_TYPES; i++)
                {
                    StringView assetTypeStr = meAssetTypeToString((meAssetType)i);
                    if (ImGui::MenuItem(assetTypeStr.cstr()))
                    {
                        cmd.importAsset.type = (meAssetType)i;
                        break;
                    }
                }
                if (cmd.importAsset.type != MABadData)
                {
                    if (FilesystemPathPicker("Location of source asset to import", cmd.importAsset.inPath, NTH_BIT(meFilePickerFlags_FileMustExist)))
                    {
                        meSendExternalCommand(cmd);
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Change Scene"))
        {
            meExternalCommand cmd = {};
            cmd.type = meExternalCommandType_ChangeScene;
            const char* filePattern = "*.scn*";
            FilesystemPathPicker("Location of scene file", cmd.changeScene.path, NTH_BIT(meFilePickerFlags_FileMustExist), SPAN_FROM_TYPED_SINGLE(filePattern));
            meSendExternalCommand(cmd);
        }

        StringView scenePath = STRING_LIT("No Scene Loaded");
        meScene& scene = engine->sceneSystem->CurrentScene();
        MAID currentSceneAsset = scene.header.assetHeader;
        if (StringView currentScenePath = meAssetIndexGetFilesystemPath(currentSceneAsset))
        {
            scenePath = currentScenePath;
        }

		StringView rightAlignedText = StringFormatTmp("Avg framerate: %6.2f | %.*s | %.*s",
            ImGui::GetIO().Framerate, STRING_VAARGS(engine->appConfig.appName), STRING_VAARGS(scenePath));
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetColumnWidth() - ImGui::CalcTextSize(rightAlignedText.cstr()).x
							 - ImGui::GetScrollX() - 2 * ImGui::GetStyle().ItemSpacing.x);
		ImGui::TextEx(rightAlignedText.cstr());

		ImGui::EndMainMenuBar();
	}
	ImGui::PopStyleVar();

	if (editor.editProjectSettingsPath)
	{
        meTypeDescriptor* type = meTypeDescriptorFind<meAppConfig>();
        bool shouldShowWindow = true;
        // BOOKMARK: engine->appconfig isnt' the right thing to edit here. We need to edit the file content at editProjectSettingsPath
        // so maybe store a shared span in EditorContext? Ideally the asset system could "load" the "asset" from this file and we access it there....
  		DrawEditorWindow("Project Settings", shouldShowWindow, *type, &engine->appConfig, [configDestPath = editor.editProjectSettingsPath](void* data)
	    {
			saveConfigFn<meAppConfig>(*(meAppConfig*)data, configDestPath);
		});
        if (!shouldShowWindow)
        {
            editor.editProjectSettingsPath = {};
        }
	}
	if (editor.showUserSettings)
	{
    	meFsPath configDestPath = meUserConfigWritePath();
    	meTypeDescriptor* type = meTypeDescriptorFind<meUserConfig>();
  		DrawEditorWindow("User Settings", editor.showUserSettings, *type, &engine->userConfig, [configDestPath](void* data)
	    {
			saveConfigFn<meUserConfig>(*(meUserConfig*)data, configDestPath);
		});
	}
}

void meEditorOnEntitySelect(meEntityHandle entity, bool isSelected)
{
    if (isSelected)
    {
        entity.emplace_or_replace<EntityFlag_Selected>();
    }
    else
    {
        entity.remove<EntityFlag_Selected>();
    }
}
