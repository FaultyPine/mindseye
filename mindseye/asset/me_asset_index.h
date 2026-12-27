#pragma once

#include "asset/me_asset.h"
#include "core/me_system.h"
#include "core/containers/me_map.h"
#include "core/containers/dynarray.h"
#include "core/containers/me_span.h"
#include "core/me_thread_protected_resource.h"
// Main purpose: map MAID to asset path on disk

struct meAssetIndex : public meSystem
{
    void Init(EngineContext* engine);

	ThreadProtectedResource<meMap<MAID, String>> assetToPathMap = {};
	ThreadProtectedResource<meMap<String, MAID>> pathToAssetsMap = {};
	ThreadProtectedResource<meMap<MAID, u32>> serializedUniqueIdentifiers = {};
	ThreadProtectedResource<meMap<MAID, DynArray<MAID>>> dependencyMap = {};
    meAtomicU64 nextGeneratedAssetID{};
    bool initialized = false;
};

// Calling multiple times with the same pair currently has no special de-duping behavior
MEAPI void meAssetIndexRecordDependency(MAID owner, MAID dep);

MEAPI meSpanTyped<MAID> meAssetIndexGetDependencies(MAID owner);

MEAPI StringView meAssetIndexGetFilesystemPath(
	const MAID& maid);

MEAPI MAID meAssetIndexGetMAIDFromPath(
	const StringView& path);

MEAPI u32 meAssetIndexGetUniqueID(MAID maid);

// atomically reserves a unique asset id.
// this id is not persisted until an asset that uses the id is persisted
MEAPI u64 meAssetIndexReserveAssetID(meAssetType type);

void meAssetIndexRegisterRelation(
	const StringView& path,
	const MAID& maid);

meAssetType meAssetFindAssetTypeFromFilepath(
    StringView path);


const meAssetIndex& meAssetIndexGetRO();
meAssetIndex& meAssetIndexGet();
