#pragma once

#include "core/me_core.h"
#include "core/containers/me_map.h"
#include "core/thread/me_rw_lock.h"
#include "core/me_event.h"
#include "core/containers/me_array.h"
#include "core/containers/dynarray.h"
#include "core/me_ptrs.h"
#include "core/me_resourcepool.h"
#include "platform/me_os.h"

#include "external/tuple.hpp"

struct meTaskGraph;
struct meTaskManager;


#define ME_DECLARE_ASSET_TYPES \
X(MABadData, "")\
X(MAScene, "scn")\
X(MAShader, "shd")\
X(MAMaterial, "mat")\
X(MAMesh, "mesh")\
X(MATexture, "tex")\
X(MAEntity, "ent")

#define ME_ASSET_EXTENSION ".masset"

enum meAssetType
{
#define X(name, ext) name,
ME_DECLARE_ASSET_TYPES
#undef X
    NUM_ASSET_TYPES
};
STATIC_ASSERT(NUM_ASSET_TYPES < 255);

StringView meAssetTypeToString(meAssetType type);

constexpr static u32 MAID_ID_BITS = 48; // lower bits
constexpr static u32 MAID_TYPE_BITS = 8; // top bits

// Mindseye Asset ID
struct MEREFLECT(type)
MAID
{
	// TODO: for shipping builds, we can pack things, or give more bits to the id
	// for debugging, it's nice to have two separate things
	u32 id = U32_INVALID_ID;
	u32 type = U32_INVALID_ID;

    MAID() = default;
    MAID(u64 id, meAssetType type);
	template <meAssetType T>
	MAID(u64 id)
	{
		SetType(T);
		SetID(id);
	}
    template <meAssetType T>
	static MAID Of()
	{
		MAID m;
		m.SetType(T);
		m.SetID(U32_INVALID_ID);
		return m;
	}
    operator bool() const
	{
		meAssetType type = (meAssetType)GetType();
		return GetID() != U32_INVALID_ID && type < NUM_ASSET_TYPES && type > MABadData;
	}
    operator u64() const
    {
        return *(u64*)&id;
    }
    bool operator==(const MAID& other) const { return GetType() == other.GetType() && GetID() == other.GetID(); }
	inline meAssetType GetType() const
	{
		return (meAssetType)type;
	}
    inline void SetType(meAssetType type)
    {
		this->type = type;
    }
	inline u64 GetID() const
	{
		return id;
	}
    inline void SetID(u64 id)
    {
		ME_ASSERT(id <= ME_U32_MAX);
		this->id = id;
    }

    static inline u64 Hash(const MAID& obj)
    {
        size_t h1 = std::hash<u64>{}(obj.GetType());
        size_t h2 = std::hash<u64>{}(obj.GetID());
        return HashCombine(h1, h2);
    }
};


STATIC_ASSERT(sizeof(MAID) == sizeof(u64));
constexpr MAID MAID_INVALID = {};

constexpr u32 ME_BINARY_SERIALIZED_MAGIC = 0x5341454D; // "MEAS"
constexpr u32 ME_BINARY_SERIALIZED_VERSION = 1;

struct MEREFLECT(type) meSerializedHeader
{
	u32 magic = ME_BINARY_SERIALIZED_MAGIC;
	u32 formatVersion = ME_BINARY_SERIALIZED_VERSION;
	s32 typeVersion = 0;
	u32 typeNameHash = 0;
	u32 payloadSize = 0;
	MAID assetHeader = {};
	DynArray<MAID> dependencies = {};
	// TODO: data inheritance
	//MAID parentAsset = {};
    // for binary template asset inheritance. Imposes a limit of this many fields in an asset struct.
    //meBitArray<128> isSetFields = {};
};

enum meAssetLoadStage
{
    Unloaded = 0,
	Loading,
	Compiling,
	Loaded,
	Unloading,

	LoadStageCount
};


struct MEREFLECT(type) meBaseAsset
{
    meSerializedHeader header = {};
    meBaseAsset() = default;
    meBaseAsset(const MAID& ident) { header.assetHeader = ident; }
};

extern meTypeDescriptor TD_MEBASEASSET;
inline StringView meAssetGetAssetHeaderFieldName()
{
    return TD_MEBASEASSET.fields[0].name;
}

// storing both the "load-time" and "usage-time" information, this is meant to be
// both serialized, and also used for loading at runtime. This is what will be in the fields
// of asset definitions. I.E. when a "scene" asset references a "mesh" asset, use this structure
struct MEREFLECT(type, Serializer = meAssetSerializerFn, Deserializer = meAssetDeserializerFn, Equals = meAssetEqualsFn)
meAsset
{
    // refers to a template asset on disk
	MAID id = {};
    // NOTE: a given meAsset can refer to a "template asset" which is an asset on disk
    // OR an "instance" asset, which is generally a copy of a template asset, used at runtime
	MEREFLECT(exclude)
	meResource runtimeHandle = ME_RESOURCE_INVALID;
	MEREFLECT(exclude)
    meAssetLoadStage loadStage = Unloaded;

    // keep a ref to the asset content that's stored in the resource pool so even if someone frees it from the pool, we keep it around for ourselves
    // your not meant to directly access the asset content through this
	MEREFLECT(exclude) meSharedPtr<void> runtimeContent = {};

    meSharedPtr<meBaseAsset> GetRuntimeContent() {  return std::static_pointer_cast<meBaseAsset>(runtimeContent); }

    bool IsTemplateAsset() const { return runtimeHandle.type == meResourceType_TemplateAsset; }

	meAsset(const MAID identifier) :
		id(identifier)
	{}
	meAsset(const MAID identifier, meAssetLoadStage stage) :
		id(identifier), loadStage(stage)
	{}
	// initialized with both "load-time" and "usage-time" info
	meAsset(meResource resource, const MAID& identifier) :
		id(identifier), runtimeHandle(resource)
	{
		if (runtimeHandle)
		{
			loadStage = Loaded;
		}
	}
	// can be initialized as a usage-only concept.
	// I.E. Generating meshes/etc on-the-fly without an associated on-disk asset.
	meAsset(meResource resource, meAssetType type) : runtimeHandle(resource)
	{
		if (runtimeHandle)
		{
			loadStage = Loaded;
		}
        id.SetType(type);
	}
	meAsset() = default;
    bool operator==(const meAsset& other) const
    {
        return id == other.id && runtimeHandle == other.runtimeHandle;
    }
    bool operator!=(const meAsset& b) const
    {
        return !(*this == b);
    }

	bool isLoaded() const
	{
		return runtimeHandle && loadStage == Loaded;
	}
    bool isValid() const
    {
        return id;
    }
	void SetReference(MAID identifier)
	{
		id = identifier;
		runtimeHandle = ME_RESOURCE_INVALID;
		loadStage = Unloaded;
	}
	void ResetReferenceToType(meAssetType type)
	{
		*this = {};
		id.SetID(U32_INVALID_ID);
		id.SetType(type);
	}
	operator const meResource() const { return runtimeHandle; }
	operator const MAID() const { return id; }

    static inline u64 Hash(const meAsset& obj)
    {
        size_t h1 = std::hash<u64>{}(obj.id);
        size_t h2 = HashCombine((u32)obj.runtimeHandle.handle, obj.runtimeHandle.type);
        return HashCombine(h1, h2);
    }
};

// this is what you should use when declaring a reference to another asset inside an existing asset type.
// because the editor should have a way to say "when a user goes to set a value on this field, what assets should we allow here"
// otherwise, the regular meAsset is just empty, so there's no indication of what type of asset the editor should allow a user to pick.
// and allowing users to select any asset type for one of these fields is just asking for trouble
// TODO: maybe a simpler way is to have the asset type in the reflection macro like MEREFLECT(Mesh) or something. We could make an asset reference without a valid asset type tag a compile error.
template <meAssetType AssetTypeV>
struct MEREFLECT(type, Serializer=meAssetSerializerFn, Deserializer=meAssetDeserializerFn, Equals=meAssetEqualsFn)
meTypedAsset : public meAsset
{
    static constexpr meAssetType AssetType = AssetTypeV;
    meTypedAsset() : meAsset(MAID::Of<AssetTypeV>()) {}
    meTypedAsset(const meAsset& other) : meAsset(other)
    {
        ME_ASSERT(other.id.GetType() == AssetTypeV);
    }
    meTypedAsset(const meResource& resource) : meAsset(resource, AssetTypeV) {}
    using meAsset::meAsset;
};

struct meAssetLoader
{
    // tries to turn some file into a mindseye asset
    virtual bool meAssetImport(OSFileReference importThis) { return false; };
    // not overridden by asset type loaders - common across all asset types
	void meAssetLoad(meAsset&);
	// compiles the asset from source content on disk (in mindseye asset format) into memory
    // not overridden by asset type loaders - common across all asset types
    bool meAssetCompile(meAsset&);
    // overridden by asset type loaders, do specialized logic here for turning source asset data into compiled data ready for runtime
    virtual bool meAssetPrepareCompiledData(meAsset&) { return true; }
    // overridden by asset type loaders. Do logic that should run before an asset is considered "ready for use"
    // EX: uploading data to GPU
    // Runs after compilation, before the asset becomes Loaded.
    virtual bool meAssetInitializeRuntime(meAsset&) { return true; }
	// TODO: return a serialized buffer, rather than writing to disk inside this func
	virtual bool meAssetWrite(meAsset&);
	virtual void meAssetOnLoad(meAsset&) {}
	meAssetLoadStage meAssetWaitForLoadstage(
		meSpanTyped<MAID> assets,
		meAssetLoadStage);
	meAssetLoadStage meAssetWaitForLoadstage(
		const MAID&,
		meAssetLoadStage);

	meAssetLoader(meTypeDescriptor* typedesc, meResourcePoolBase* pool, meAssetType type)
	: assetTypeDesc(typedesc), resourcePool(pool), assetType(type)
	{}

	meTypeDescriptor* assetTypeDesc = nullptr;
	meResourcePoolBase* resourcePool = nullptr;
	meAssetType assetType = MABadData;
};

struct meAssetTypeRegistry
{
	RWLock lock = {};
	meMap<MAID, meAsset> assets = {};
};

struct meAssetSystem
{
	// relative to working dir
	String resourceDir = {};
	// per-asset-type registries, each with their own RWLock
	meArray<meAssetTypeRegistry, NUM_ASSET_TYPES> registries = {};
    // meAssetType -> loader
    meArray<meAssetLoader*, NUM_ASSET_TYPES> assetLoaders = {};
	meUniquePtr<meTaskManager> assetTasks = {};
    meEvent assetBeginLoadingEvent = {};
    meEvent assetFinishedLoadingEvent = {};
	meEvent assetBeganWritingEvent = {};
	meEvent assetFinishedWritingEvent = {};
};

MEAPI meAssetSystem& meAssetSystemGet();

struct meAssetSetupSystem
{
    bool Init(EngineContext* engine);
};

struct meAssetLoaderSystem
{
    bool Init(EngineContext* engine);
};

void meAssetTeardown(EngineContext* engine);
void meAssetRegisterLoader(meAssetLoader* loader);

// creates a default-constructed instance of an asset type (and assigns it a proper guid and all that)
// TODO: allow passing an optional parent asset
MEAPI meAsset meAssetCreateNewAsset(
    meAssetType type,
    meResourceType resourceType,
    StringView templateFilename = {});

typedef void(*meAssetOnAssetLoadCb)(const meAsset&);

MEAPI meTaskGraph meAssetRequestLoadTemplate(
	MAID* assetIdents,
	u32 numAssets = 1,
    meAssetOnAssetLoadCb cb = nullptr);

// assets passed in do not have to be the actual meAsset's in the asset registry
// this reaches into the registry to do necessary bookeeping
// Also if the resource type has a "Destroy()" member fn, it'll call that before the dtor is called
MEAPI void meAssetUnloadBlocking(meSpanTyped<meAsset> assets);

MEAPI bool meAssetWaitUntilLoadstage(
	meSpanTyped<MAID> assetIdents,
	meAssetLoadStage loadStage);

MEAPI meTaskGraph meAssetRequestWriteTemplate(
	meSpanTyped<MAID> assetIdents,
	meAssetOnAssetLoadCb onWriteCb = nullptr);

// Called on the import worker after each attempted import, including failures.
typedef void(*meAssetOnImportCb)(const OSFileReference& file, bool success);

MEAPI meTaskGraph meAssetRequestImport(
    meSpanTyped<tuplet::tuple<OSFileReference, meAssetType>> files,
    meAssetOnImportCb onImportCb = nullptr);

MEAPI meAsset* meAssetTryGetTemplate(MAID assetID);

MEAPI void meAssetSetResourceDir(StringView dir);

MEAPI StringView meAssetGetResourceDir();

// I.E. "models/obj.gltf" -> "C:/workingdir/mindseye/bin/resource/models/obj.gltf" or something similar
// returns a short-lived string. This should only be used for "scratch" operations. If you need to store this string long-term,
// copy it, or use something else
// NOTE: allocates a temporary buffer
MEAPI StringView meAssetGetAbsPathForResource(StringView resourcePath);
// does the opposite of the above func
// takes an abs path on disk and converts it to be relative to the "data directory"
// NOTE: allocates and returns a temporary buffer
MEAPI StringView meAssetGetRelPathForResource(StringView resourcePath);


// Takes a buffer that has been deserialized from an asset and attempts to find
// the serialized "header" field inherited from meBaseAsset.
meSerializedHeader* meSerializeTryGetSerializedHeader(
	const meTypeDescriptor& typeDesc,
	meSpan serializedBuffer);

StringView meAssetFileExtFromType(meAssetType type);

StringView meAssetEnsurePathHasGoodExtension(
    const StringView& assetPath,
    meAssetType inputType);

inline bool meAssetTypeIsValid(meAssetType type)
{
	return type > MABadData && type < NUM_ASSET_TYPES;
}

struct ScopedAssetOpaqueLockR
{
	meSharedPtr<void> resource = {};
	meAsset asset = {};

	MEAPI explicit ScopedAssetOpaqueLockR(const meAsset& asset);

	ScopedAssetOpaqueLockR(const ScopedAssetOpaqueLockR&) = delete;
	ScopedAssetOpaqueLockR& operator=(const ScopedAssetOpaqueLockR&) = delete;

	const meSharedPtr<void>& Get() const { return resource; }
	MEAPI meAssetLoader* Loader() const;
	explicit operator bool() const { return (bool)resource; }

private:
	void Init(const meAsset& sourceAsset);
	void InitTemplateAsset();
	void InitLoadedRuntime();
};

struct ScopedAssetOpaqueLockW
{
	meSharedPtr<void> resource = {};
	meAsset asset = {};

	MEAPI explicit ScopedAssetOpaqueLockW(const meAsset& asset);

	ScopedAssetOpaqueLockW(const ScopedAssetOpaqueLockW&) = delete;
	ScopedAssetOpaqueLockW& operator=(const ScopedAssetOpaqueLockW&) = delete;

	const meSharedPtr<void>& Get() const { return resource; }
	MEAPI meAssetLoader* Loader() const;
	const meAsset& Asset() const { return asset; }
	explicit operator bool() const { return (bool)resource; }

private:
	void Init(const meAsset& sourceAsset);
	void InitTemplateAsset();
	void InitLoadedRuntime();
};

template <typename AssetType>
struct ScopedAssetLockR
{
	ScopedAssetOpaqueLockR opaque;

	explicit ScopedAssetLockR(const meAsset& asset) : opaque(asset) {}

    // static_pointer_cast preserves the shared ownership
	meSharedPtr<const AssetType> Get() const { return std::static_pointer_cast<const AssetType>(opaque.Get()); }
	const AssetType* operator->() const { ME_ASSERT(Get()); return Get().get(); }
	const AssetType& operator*() const { ME_ASSERT(Get()); return *Get(); }
	explicit operator bool() const { return (bool)opaque; }
};

template <typename AssetType>
struct ScopedAssetLockW
{
	ScopedAssetOpaqueLockW opaque;

	explicit ScopedAssetLockW(const meAsset& asset) : opaque(asset) {}

    // static_pointer_cast preserves the shared ownership
	meSharedPtr<AssetType> Get() const { return std::static_pointer_cast<AssetType>(opaque.Get()); }
	AssetType* operator->() const { ME_ASSERT(Get()); return Get().get(); }
	AssetType& operator*() const { ME_ASSERT(Get()); return *Get(); }
	const meAsset& Asset() const { return opaque.Asset(); }
	explicit operator bool() const { return (bool)opaque; }
};

#ifndef ME_REFLECTING
#include "generatedtypes/me_asset.generated.h"
#endif
