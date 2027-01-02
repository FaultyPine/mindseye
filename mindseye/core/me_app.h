#pragma once

#include "core/me_defines.h"
#include "core/me_arena.h"
#include "core/me_event.h"

#include "platform/me_os.h"
#include "platform/me_input.h"
#include "core/me_filesystem.h"

struct RendererFrontend;
struct EngineContext;
struct meAssetSystem;
struct meCommandQueues;
struct CommandLineArgs;
struct meSceneManager;
struct meMaterialPool;
struct meTexturePool;
struct meMeshPool;
struct meShaderPool;
struct meScenePool;
struct EditorContext;
struct meAssetIndex;
struct meSystemRegistry;
struct meEntityGlobals;

inline const char* ME_USERCONFIG_FILENAME = "mindseye.config";
struct MEREFLECT(type) meUserConfig
{
    // path to a serialized meAppConfig, which gets loaded by default on engine init
	meFsPath defaultProjectFile = {};
};

struct MEREFLECT(type) meAppConfig
{
	String appName = {};
	meFsFolder resourcesDir = {};
	String defaultSceneName = {};
    u32 pixelsPerUnit = 100;
};

StringView meUserConfigWritePath();

typedef void(*InitFn)(EngineContext* engine);
typedef void(*UpdateFn)(EngineContext* engine);
typedef void(*ShutdownFn)(EngineContext* engine);

inline void defaultInitFn(EngineContext *){}
inline void defaultUpdateFn(EngineContext *){}
inline void defaultShutdownFn(EngineContext *){}

struct MindseyeAppCallbacks
{
    InitFn initFn = defaultInitFn;
    UpdateFn updateFn = defaultUpdateFn;
    ShutdownFn shutdownFn = defaultShutdownFn;
    meEvent onSceneLoaded;
};

struct AppDllSlot
{
    MindseyeAppCallbacks callbacks = {};
    void* dllHandle = nullptr;
};

struct meLoadedUserApp
{
    AppDllSlot slots[2] = {};
    s32 activeSlot  = 0;
    s32 dllCounter  = 1; // matches the -N suffix of the currently loaded dll
    s32 pendingSlot = 0; // slot InternalRegisterApp writes into during LoadDynamicLibrary

    MindseyeAppCallbacks& ActiveCallbacks() { return slots[activeSlot].callbacks; }
};

struct HotReloadData
{
    s32 newCounter = 0;
    s32 newSlot    = 0;
    char builtDllPath[ME_PATH_MAX] = {};
    char newDllPath[ME_PATH_MAX]   = {};
};

struct EngineContext
{
    meLoadedUserApp userApp = {};
    HotReloadData hotReload = {};

    // allocators
    Arena gameArena = {MEGABYTES_BYTES(1), "Game"};
    Arena engineArena = {MEGABYTES_BYTES(1), "Engine"};
    Arena engineFrameAllocator = {MEGABYTES_BYTES(1), "Engine Frame"};
    Arena engineSceneAllocator = {MEGABYTES_BYTES(1), "Engine Scene"};

    // TODO: these should all be removed, and the meSystem itself should hold the data
    // these systems should inherit from meSystem too.
    meEntityGlobals* entityGlobals = nullptr;
    meSystemRegistry* systemRegistry = nullptr;
    RendererFrontend* renderer = nullptr;
	EditorContext* editor = nullptr;
	meAssetIndex* assetIndex = nullptr;
    meAssetSystem* assetSystem = nullptr;
    CommandLineArgs* cmdLine = nullptr;

	meScenePool* scenePool = nullptr;
	meMaterialPool* materialSystem = nullptr;
	meTexturePool* textureSystem = nullptr;
	meMeshPool* meshSystem = nullptr;
	meShaderPool* shaderSystem = nullptr;

	meSceneManager* sceneSystem = nullptr;
    meCommandQueues* commandQueues = nullptr;


    // engine state
    f32 deltaTime = 0.0f;
    f32 lastFrameTime = 0.0f;
    u32 frameCount = 0;
    u64 randomSeed = 0;

	meUserConfig userConfig = {};
	meAppConfig appConfig = {};
    String appName = {};

    // NOTE: points to static data. This is so we don't include the OSState in record/replay stuff
    OSStateView* osData = nullptr;


    bool isRunning = false;
    bool isIdle = false;
};
MEAPI EngineContext* GetEngineCtx();
MEAPI f32 GetDeltaTime();
MEAPI s32 meGetRandom(s32 start, s32 end);
MEAPI f32 meGetRandomf(f32 start, f32 end);


MEAPI void InternalRegisterApp(MindseyeAppCallbacks callbacks);
#define REGISTER_MINDSEYE_APP(...) \
    struct ME_APPREG_STRUCT { \
	ME_APPREG_STRUCT() { InternalRegisterApp(MindseyeAppCallbacks(__VA_ARGS__)); } \
    }; \
    static ME_APPREG_STRUCT globalAppRegistrationHolder = {};

MEAPI void CheckForUserAppReload(EngineContext* engine);

MEAPI void InitializeEngine(s32 argc, char** argv);
