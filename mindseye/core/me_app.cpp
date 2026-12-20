#include "core/me_app.h"
#include "core/me_profile.h"
#include "core/me_ptrs.h"

#include "me_core.h"
#include "core/me_log.h"
#include "core/me_memory.h"
#include "core/me_cmdline.h"

#include "platform/me_os.h"
#include "render/renderer_frontend.h"
#include "asset/me_asset.h"
#include "asset/me_asset_index.h"
#include "core/thread/me_thread.h"
#include "editor/me_editor.h"

#include "render/me_material.h"
#include "render/me_texture.h"
#include "render/me_mesh.h"
#include "render/me_shader.h"
#include "scene/me_entity.h"
#include "core/me_serialize.h"
#include "core/me_chunker.h"
#include "core/containers/me_blocklist.h"
#include "core/containers/me_map.h"
#include "core/me_command.h"
#include "core/me_scope_exit.h"

#include "generatedtypes/me_app.generated.h"

ME_DEFINE_LOG_CATEGORY(App);

static EngineContext g_eng;
EngineContext* GetEngineCtx()
{
    return &g_eng;
}

f32 GetDeltaTime()
{
	return GetEngineCtx()->deltaTime;
}

s32 meGetRandom(s32 start, s32 end)
{
	UNIMPLEMENTED();
}

f32 meGetRandomf(f32 start, f32 end)
{
	UNIMPLEMENTED();
}

void InternalRegisterApp(MindseyeAppCallbacks appCallbacks)
{
    EngineContext* engine = GetEngineCtx();
    engine->userApp.slots[engine->userApp.pendingSlot].callbacks = appCallbacks;
}

void CopyToRenderInput(
	EngineContext* engine,
	RenderInput& renderInput)
{
	renderInput.osData = *engine->osData;
	engine->sceneSystem->CopyToRenderInput(renderInput.scene, &engine->engineFrameAllocator);
	renderInput.editorCtx = *engine->editor;
}

static void DoUserAppDllSwap()
{
    EngineContext* engine = GetEngineCtx();
    HotReloadData& data = engine->hotReload;
    meLoadedUserApp& app = engine->userApp;

    app.pendingSlot = data.newSlot;
    void* newHandle = LoadDynamicLibrary(data.newDllPath);
    app.pendingSlot = 0;

    if (!newHandle)
    {
        LOG_ERROR(App, "[HotReload] Failed to load {}", data.newDllPath);
        return;
    }

    FlushLogger();
    UnloadDynamicLibrary(app.slots[app.activeSlot].dllHandle);
    app.slots[app.activeSlot] = {};

    app.slots[data.newSlot].dllHandle = newHandle;
    app.dllCounter = data.newCounter;
    app.activeSlot = data.newSlot;

    LOG_INFO(App, "[HotReload] Reloaded -> {}", data.newDllPath);
}

// fires on the process watcher thread when the build exits
static void OnHotReloadBuildComplete(s32 exitCode, void*)
{
    HotReloadData& data = GetEngineCtx()->hotReload;

    // 0 = rebuilt, 2 = nothing changed, 1 = error
    if (exitCode == 2) { LOG_INFO(App, "[HotReload] No changes."); return; }
    if (exitCode != 0) { LOG_ERROR(App, "[HotReload] Build failed ({}).", exitCode); return; }

    OSFileReference builtDll = {};
    OSFileReference newDll = {};
    builtDll.InitWithoutOpening(StringFromCString(data.builtDllPath));
    newDll.InitWithoutOpening(StringFromCString(data.newDllPath));
    if (!meOSFileCopy(builtDll, newDll))
    {
        LOG_ERROR(App, "[HotReload] Failed to copy dll to {}", data.newDllPath);
        return;
    }

    meExternalCommand cmd = {};
    cmd.type = meExternalCommandType_MainThreadCmd;
    cmd.mainThreadCmd.fn = DoUserAppDllSwap;
    meSendExternalCommand(cmd);
}

void CheckForUserAppReload(EngineContext* engine)
{
    // VK_F5
    if (!engine->osData->keyboardState.IsKeyJustPressed(0x74))
        return;

    StringView exeFolder = meOSGetExeFileFolder();
    String buildBatPath  = StringFormatTmp("%.*s\\..\\build.bat", STRING_VAARGS(exeFolder));
    #ifdef OS_WINDOWS
    String command = StringFormatTmp("cmd.exe /C \"%s\" app-only", buildBatPath.cstr());
    #else
    LOG_ERROR(App, "Hot reload not supported on this platform");
    return;
    #endif

    meLoadedUserApp& app = engine->userApp;
    HotReloadData& data  = engine->hotReload;
    data.newCounter = app.dllCounter + 1;
    data.newSlot    = 1 - app.activeSlot;
    snprintf(data.builtDllPath, ME_PATH_MAX, "%.*s/%.*s.dll",
        (int)exeFolder.len, exeFolder.data, STRING_VAARGS(engine->appConfig.appName));
    snprintf(data.newDllPath, ME_PATH_MAX, "%.*s/%.*s-%d.dll",
        (int)exeFolder.len, exeFolder.data, STRING_VAARGS(engine->appConfig.appName), data.newCounter);

    LOG_INFO(App, "[HotReload] Building...");
    meOSRunProcessAsync(nullptr, command, OnHotReloadBuildComplete, nullptr);
}

void RunEngine(EngineContext* engine)
{
    while (engine->isRunning)
    {
        ME_PROFILE_SCOPE("Engine Frame");
		f32 time = GetTimeSec();
		engine->deltaTime = time - engine->lastFrameTime;
		engine->renderer->BeginImguiContext();
        meOSTick(engine);
        meFlushMainThreadCommands();
        CheckForUserAppReload(engine);
		engine->userApp.ActiveCallbacks().updateFn(engine);
		engine->sceneSystem->Tick(engine);
		meEditorTick(engine);
        RenderInput renderInput = {};
		// each frame, "snapshot" all the data the renderer will need to render a given frame
		CopyToRenderInput(engine, renderInput);
        void* renderedSceneHandle = engine->renderer->RenderScene(&renderInput);
        UNUSED(renderedSceneHandle);
		engine->renderer->EndImguiContext();
		engine->engineFrameAllocator.meClear();
		GetTLScratch()->meClear(); // clear the main engine thread's scratch buffer every frame
		engine->lastFrameTime = time;
		engine->frameCount++;
        ME_PROFILE_FRAME_MARKER();
    }
}

static void InitializeEngineConfig(EngineContext* engine)
{
	// start doing a scan from cwd
	StringView configFile = STRING_LIT("mindseye.bin");
	StringView userProjectConfigPath = meFsScanOutForFile(configFile);
	if (!userProjectConfigPath)
	{
		// couldn't find mindseye.bin from cwd, try from exe location
		StringView exeFolder = meOSGetExeFileFolder();
		StringView userConfigExeFolder = StringFormatTmp("%.*s%.*s%.*s", STRING_VAARGS(exeFolder), STRING_VAARGS(meFsGetDirectorySeperator()), STRING_VAARGS(configFile));
		userProjectConfigPath = meFsScanOutForFile(userConfigExeFolder);
	}
	if (!userProjectConfigPath)
	{
		LOG_ERROR(App, "Couldn't find mindseye.bin.");
	}
	else
	{
		meSerializeResult result = {};
		SerializationContext deserializeCtx = {};
		deserializeCtx.typeDesc = &TD_MEUSERCONFIG;
		deserializeCtx.allocator = &engine->engineArena;
		deserializeCtx.dest = SPAN_FROM(engine->userConfig);
		deserializeCtx.outResult = &result;
		DeserializeFromFileBlocking(userProjectConfigPath, deserializeCtx);
        if (result.result != meSerializeResult::ResultType::SER_SUCCESS)
        {
            LOG_WARN(App, "failed to deserialize user config!");
            return;
        }
        // "userApp" referring to a program that uses the mindseye engine
		StringView userAppConfigFile = engine->userConfig.projectRootConfigFile;
		String userAppConfigPathAbs = meOSResolveRelativeToAbsPath(GetTLScratch(), userAppConfigFile);
        result = {};
		deserializeCtx = {};
		deserializeCtx.typeDesc = &TD_MEAPPCONFIG;
		deserializeCtx.allocator = &engine->engineArena;
		deserializeCtx.dest = SPAN_FROM(engine->appConfig);
		deserializeCtx.outResult = &result;
		DeserializeFromFileBlocking(userAppConfigPathAbs, deserializeCtx);
        if (result.result != meSerializeResult::ResultType::SER_SUCCESS)
        {
            LOG_WARN(App, "failed to deserialize app config!");
            return;
        }

        StringView exeFolder = meOSGetExeFileFolder();
        String userAppDllPath = StringFormatTmp("%.*s/%.*s-1.dll",
            STRING_VAARGS(exeFolder), STRING_VAARGS(engine->appConfig.appName));
        engine->userApp.pendingSlot = 0;
		void* gameLib = LoadDynamicLibrary(userAppDllPath.cstr());
		if (!gameLib)
		{
			LOG_ERROR(App, "Failed to load game library {}", LogSV(userAppDllPath));
            return;
		}
        engine->userApp.slots[0].dllHandle = gameLib;
        engine->userApp.activeSlot = 0;
        engine->userApp.dllCounter = 1;
	}
}

void InitializeEngineSystems(EngineContext* engine)
{
    meInitMainThreadCommandQueue();
	InitializeEngineConfig(engine);
	RendererInitialize(engine);
	meAssetInitialize(engine);
	meSceneInitialize(engine);
	meMaterialInitialize(engine);
	meTextureInitialize(engine);
	meMeshInitialize(engine);
	meShaderInitialize(engine);
	InitializeEntitySystem(engine);

	meAssetInitializeLate(engine);
	meAssetIndexInitialize(engine);

	meSceneInitializeLate(engine);

}

static void TestArenaOverflow()
{
    struct CountingAllocator : meAllocator
    {
        int live = 0;

        Allocation meAlloc(u64 size) override
        {
            Allocation memory = GetDefaultAllocator()->meAlloc(size);
            if (memory.data)
            {
                ++live;
            }
            return memory;
        }

        void meFree(void* memory) override
        {
            GetDefaultAllocator()->meFree(memory);
            --live;
        }
    };

    CountingAllocator allocator;
    Arena arena = ArenaInit(64, "Overflow Test", &allocator);
    ME_ON_SCOPE_EXIT([&]()
    {
        ArenaFreeAll(&arena);
        ME_ASSERT(allocator.live == 0);
    });

    u8* first = (u8*)ArenaAlloc(&arena, 64);
    ME_MEMCPY(first, "Overflow Test", sizeof("Overflow Test"));
    first[63] = 42;
    ME_ASSERT(allocator.live == 1);

    u8* second = (u8*)ArenaAlloc(&arena, 32);
    ME_ASSERT(second);
    if (!second)
    {
        return;
    }
    second[0] = 123;
    ME_ASSERT(allocator.live > 1);

    u8* oversized = (u8*)ArenaAlloc(&arena, 1024);
    ME_ASSERT(oversized);
    if (!oversized)
    {
        return;
    }
    oversized[0] = 7;
    oversized[1023] = 9;
    ME_ASSERT(first[63] == 42);
    ME_ASSERT(second[0] == 123);

    ArenaClear(&arena);
    ME_ASSERT(allocator.live == 1);
    ME_ASSERT(arena.offset == 0);
    void* reused = ArenaAlloc(&arena, 64);
    ME_ASSERT(reused == first);
}

void RunEngineTests(EngineContext* engine)
{
    TestArenaOverflow();
    meRelPtrTests();
    meChunkerTests();
    DynArrayTests();
    HybridArrayTests();
    TestBlocklist();
    meMapTests();
}

void DeinitializeEngineSystems(EngineContext* engine)
{
    LOG_INFO(App, "Deinitializing Engine Systems...");
    meAssetTeardown(engine);
    engine->renderer->Teardown(engine);
    DeinitializeEntitySystem(engine);
    meShutdownMainThreadCommandQueue();
    meOSFreeVirtualMemory(engine->rootArena.backing_mem);
}

void InitializeEngine(s32 argc, char** argv)
{
	meThreadSetName("Engine Main Thread");
    EngineContext* engine = GetEngineCtx();
    engine->isRunning = true;

    InitializeAllocatorSystem(engine);
    InitializeCmdLine(argc, argv);
    meCrashHandlerContext crashHandlerContext = {};
    crashHandlerContext.isRunningTests = CMDLINE_HAS(ShouldRunTests);
    meOSInstallUnhandledExceptionHandler(crashHandlerContext);

    if (!InitializeLogger()) return;
	StringView workingDir = meOSGetWorkingDir();
	LOG_INFO(App, "Working dir: {}", LogSV(workingDir));
	    
	WindowCreationParams windowCreationParams = {}; // TODO: from config/cmdline?
	meOSCreateWindow(windowCreationParams, engine);

	InitializeEngineSystems(engine);

    ME_ON_SCOPE_EXIT([](){
        //engine->assetSystem->assetCompilerJobs.Shutdown();
        ShutdownLogger();
    });

    if (CMDLINE_HAS(ShouldRunTests))
    {
        RunEngineTests(engine);
        return;
    }

	// TODO: In the future, this'll be a proper toggle of some sort that gets compiled out of shipping builds
	bool editorEnabled = true;
	if (editorEnabled)
	{
		meEditorInitialize(engine);
		meEditorGetCtx().editorCamera.isControlledByUserInput = true;
	}

	meOSSetCursorState(CAPTURED, *engine->osData);
	
    engine->userApp.ActiveCallbacks().initFn(engine);

	// default scene load
	if (engine->appConfig.defaultSceneName)
	{
        engine->sceneSystem->ChangeCurrentSceneAsync(engine->appConfig.defaultSceneName);
	}

    RunEngine(engine);
	engine->userApp.ActiveCallbacks().shutdownFn(engine);
    // NOTE: in theory, anything to do with persisted important state should be applied atomically. 
    // So if the engine is written well, we *should* be able to do literally nothing for shutdown.
    // DeinitializeEngineSystems(engine);
}
