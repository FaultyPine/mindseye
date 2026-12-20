#include "core/me_log.h"
#include "core/me_app.h"
#include "core/me_filesystem.h"
#include "core/me_profile.h"

#include "me_asset_index.h"

#include "asset/me_asset.h"
#include "core/me_serialize.h"
#include "platform/me_os.h"

ME_DEFINE_LOG_CATEGORY(AssetIndex);

#define ME_ASSET_INDEX_DEBUGLOG 0

meAssetIndex& meAssetIndexGet()
{
    return *GetEngineCtx()->assetIndex;
}

const meAssetIndex& meAssetIndexGetRO()
{
    return meAssetIndexGet();
}

void meAssetIndexRecordDependency(MAID owner, MAID dep)
{
	if (!owner || !dep)
	{
		return;
	}
	meAssetIndex& assetIndex = meAssetIndexGet();
	auto it = assetIndex.dependencyMap.find(owner);
	if (it == assetIndex.dependencyMap.end())
	{
		assetIndex.dependencyMap[owner] = DynArrayCreate<MAID>(GetDefaultAllocator());
		it = assetIndex.dependencyMap.find(owner);
	}
	DynArrayPush(it->second, dep);
}

meSpanTyped<MAID> meAssetIndexGetDependencies(MAID owner)
{
	if (!owner)
	{
		return {};
	}
	meAssetIndex& assetIndex = meAssetIndexGet();
	auto it = assetIndex.dependencyMap.find(owner);
	if (it == assetIndex.dependencyMap.end())
	{
		return {};
	}
	DynArray<MAID>& deps = it->second;
	return meSpanTyped<MAID>(deps.data, DynArrayGetSize(deps));
}

StringView meAssetIndexGetFilesystemPath(
	const MAID& maid)
{
	meAssetIndex& assetIndex = meAssetIndexGet();
	auto it = assetIndex.assetToPathMap.find(maid);
	if (it != assetIndex.assetToPathMap.end())
	{
		return it->second;
	}
	return {};
}

MAID meAssetIndexGetMAIDFromPath(
	const StringView& path)
{
	if (!path)
	{
		return {};
	}
	StringView assetPath = meAssetGetRelPathForResource(path);
	meAssetIndex& assetIndex = meAssetIndexGet();
	auto it = assetIndex.pathToAssetsMap.find(assetPath);
	if (it != assetIndex.pathToAssetsMap.end())
	{
		return it->second;
	}
	return {};
}

u32 meAssetIndexGetUniqueID(MAID maid)
{
    if (!maid)
    {
        return 0;
    }
    meAssetIndex& assetIndex = meAssetIndexGet();
	auto it = assetIndex.serializedUniqueIdentifiers.find(maid);
	if (it != assetIndex.serializedUniqueIdentifiers.end())
	{
		return it->second;
	}
	return 0;
}

u64 meAssetIndexReserveAssetID(meAssetType type)
{
    auto& assetIndex = meAssetIndexGet();
    ME_ASSERT(assetIndex.initialized); // cannot reserve asset ids before the asset index is initialized
    u64 id = meOSAtomicIncrement(assetIndex.nextGeneratedAssetID);
    ME_ASSERT(id != MAID_INVALID.GetID());
    return id;
}

void meAssetIndexRegisterRelation(
	const StringView& path,
	const MAID& maid)
{
    if (!path || !maid)
    {
        return;
    }
	meAssetIndex& assetIndex = meAssetIndexGet();
	String pathCopy(path); // if path == assetToPathMap[maid] we need a temp copy or else we end up use-after-freeing this string mem
	assetIndex.assetToPathMap[maid] = pathCopy;
	assetIndex.pathToAssetsMap[pathCopy] = maid;
}


meAssetType meAssetFindAssetTypeFromFilepath(
    StringView path)
{
	StringView filename = meFsGetFileFromFullPath(path);
	s32 commonExt = FindInStringRev(filename, STRING_LIT(ME_ASSET_EXTENSION));
    // assumes the asset ext is the last extension
	s32 idx = FindInStringRev(filename, STRING_LIT("."), 
							  commonExt != -1 ? (filename.len - commonExt) : 0, StringOpFlags_IdxAfterNeedle);
	if (idx != -1)
	{
		StringView extension = filename.OffsetView(idx, commonExt != -1 ? Math::Abs(commonExt - idx) : ME_S32_MAX);
		for (u32 type = MABadData; type < NUM_ASSET_TYPES; type++)
		{
			StringView typeExt = meAssetFileExtFromType((meAssetType)type);
			if (StringCompare(extension, typeExt))
			{
				return meAssetType(type);
			}
		}
	}
	return MABadData;
}

// TODO: async process & join at end
void OnFoundAssetFile(
	meAssetIndex& assetIndex,
	StringView assetPath,
	StringView filepath)
{
	ME_PROFILE_FUNCTION();
	meAssetType type = meAssetFindAssetTypeFromFilepath(filepath);
	if (type == MABadData)
	{
		return;
	}
	meAssetLoader* loader = meAssetSystemGet().assetLoaders[type];
	if (!loader || !loader->assetTypeDesc)
	{
		LOG_WARN(AssetIndex, "Tried to index {} but no asset loader was registered", LogSV(filepath));
		return;
	}
	const meTypeDescriptor& typeDesc = *loader->assetTypeDesc;

	meMemoryMappedFile mapping = {};
	if (!meOSMapFile(mapping, assetPath, OSFileFlags_OnlyIfExists | OSFileFlags_ReadOnly | OSFileFlags_ScopedFile))
	{
		LOG_WARN(AssetIndex, "Tried to read {} for asset index but failed", LogSV(filepath));
		return;
	}

	meSerializedHeader header = {};
	meSpan sourceData(mapping.ptr, mapping.size);
	if (meSerializeTryReadHeader(sourceData, typeDesc, GetTLScratch(), header) != meSerializeResult::SER_SUCCESS)
	{
		LOG_WARN(AssetIndex, "Tried to read {} for asset index but failed", LogSV(filepath));
		return;
	}
	if (!header.assetHeader)
	{
		LOG_ERROR(AssetIndex, "Failed to read asset header from {}", LogSV(filepath));
		return;
	}

    meOSAtomicUpdateU64(assetIndex.nextGeneratedAssetID, Math::Max(old, header.assetHeader.GetID()));
	assetIndex.assetToPathMap[header.assetHeader] = filepath;
	assetIndex.pathToAssetsMap[filepath] = header.assetHeader;
	assetIndex.serializedUniqueIdentifiers[header.assetHeader] = HashBytesL((u8*)sourceData.data, sourceData.size);
	for (DynArray_Foreach(header.dependencies, i))
	{
		meAssetIndexRecordDependency(header.assetHeader, header.dependencies[i]);
	}
}


#define ME_ASSET_INDEX_FILE "meAssetIndex.idx"

void meAssetIndexInitialize(EngineContext* engine)
{
	ME_PROFILE_FUNCTION();
	engine->assetIndex = MENEW(&engine->engineArena, meAssetIndex);
	meAssetIndex& assetIndex = meAssetIndexGet();
	StringView dataDir = meAssetGetResourceDir();
	StringView assetIndexFilePath = StringFormatTmp(STRING_FMT STRING_FMT STRING_FMT, 
		STRING_VAARGS(dataDir), STRING_VAARGS(meFsGetDirectorySeperator()), STRING_VAARGS(STRING_LIT(ME_ASSET_INDEX_FILE)));
	OSFileReference assetIndexFile = {};
	assetIndexFile.InitWithoutOpening(assetIndexFilePath);
	bool didExist = meOSFileExists(assetIndexFile);
	// TODO: load asset index from cache
	didExist = false; // TMP
	if (didExist)
	{
		UNIMPLEMENTED();
	}
	else
	{
		// init asset index from nothing
		
		// TODO: parallelize this whole thing!
		OSFileReference dataDirectory = {};
		dataDirectory.InitWithoutOpening(dataDir);
		DynArray<OSFileReference> dataFiles = DynArrayCreate<OSFileReference>(GetTLScratch());
		if (!meFsRecursiveDirectoryWalk(dataDirectory, dataFiles))
		{
			LOG_ERROR(AssetIndex, "Failed to discover all data files from data dir {}", LogSV(dataDir));
		}
		u32 numAssetsDiscovered = 0;
		// discover asset files
		for (DynArray_Foreach(dataFiles, i))
		{
			const OSFileReference& file = dataFiles[i];
			if (file.flags & OSFileFlags_IsDirectory)
			{
				continue;
			}
			StringView assetPath = file.GetPath();
			StringView filepath = meAssetGetRelPathForResource(assetPath);
			if (FindInString(filepath, STRING_LIT(ME_ASSET_EXTENSION)) != -1)
			{
				OnFoundAssetFile(assetIndex, assetPath, filepath);
				numAssetsDiscovered++;
			}
		}
		LOG_INFO(AssetIndex, "[AssetIndex] Discovered {} assets", numAssetsDiscovered);
	}

    meOSAtomicUpdateU64(assetIndex.nextGeneratedAssetID, Math::Max(old, (u64)1)); // we never should give out asset index 0, start at 1

    #if ME_ASSET_INDEX_DEBUGLOG
    for (const auto& [asset,path] : meAssetIndexGetRO().assetToPathMap)
    {
        LOG_INFO(AssetIndex, "{} {} | {}", asset.GetID(), asset.GetType(), LogSV(path));
    }
    #endif
    assetIndex.initialized = true;
}

