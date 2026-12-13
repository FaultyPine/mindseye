#include "me_serialize.h"

#include "reflector/reflection_types.h"
#include "platform/me_os.h"
#include "core/me_math.h"
#include "core/containers/dynarray.h"
#include "asset/me_asset.h"
#include "asset/me_asset_index.h"
#include "core/me_chunker.h"

ME_DEFINE_LOG_CATEGORY(Serialize);

static bool ChunkWithTypeDescriptor(
	const meTypeDescriptor& td,
	meChunker& chunker,
	void* data,
	meAllocator* allocator,
	const meTypeDescriptor* parentType,
	meSerializeResult* outResult,
	const SerializationContext* rootContext = nullptr);

static u32 meSerializeTypeNameHash(const meTypeDescriptor& typeDesc)
{
	return HashBytes((u8*)typeDesc.name.data, (u32)typeDesc.name.len);
}

meSerializeResult::ResultType meSerializeTryReadHeader(
	meSpan serializedBuffer,
	const meTypeDescriptor& typeDesc,
	meAllocator* allocator,
	meSerializedHeader& header)
{
	meChunker read(meChunker::Pass::Read, serializedBuffer);
	u32 magic = 0;
	u32 version = 0;
	read.Do(magic);
	read.Do(version);
	if (!read.IsReadMode() || magic != ME_BINARY_SERIALIZED_MAGIC || version != ME_BINARY_SERIALIZED_VERSION)
    {
		return meSerializeResult::SER_FAILURE;
    }

	meChunker stream(meChunker::Pass::Read, serializedBuffer);
	if (!ChunkWithTypeDescriptor(TD_MESERIALIZEDHEADER, stream, &header, allocator, nullptr, nullptr))
    {
		return meSerializeResult::SER_FAILURE;
    }

	if (header.typeNameHash != meSerializeTypeNameHash(typeDesc))
	{
		LOG_ERROR(Serialize, "Type mismatch deserializing. Expected {}", LogSV(typeDesc.name));
		return meSerializeResult::SER_FAILURE;
	}
	if (header.typeVersion != typeDesc.version)
	{
		LOG_ERROR(Serialize, "Version mismatch deserializing type {}. Expected version {} but got version {}",
			LogSV(typeDesc.name), typeDesc.version, header.typeVersion);
		return meSerializeResult::SER_VERSION_MISMATCH;
	}
	return meSerializeResult::SER_SUCCESS;
}

static bool IsSerializedHeaderField(const meTypeDescriptor& field)
{
	return field.thisType == &TD_MESERIALIZEDHEADER &&
		StringCompare(field.name, meAssetGetAssetHeaderFieldName());
}

static bool TypeHasSerializedHeader(const meTypeDescriptor& typeDesc)
{
	bool result = false;
	meTypeDescriptorWalkMembers(typeDesc, nullptr,
		[&result](const meTypeDescriptorMember& member)
		{
			result = IsSerializedHeaderField(member.field);
			return !result;
		},
		false);
	return result;
}

static void SerializePrologue(const SerializationContext& ctx)
{
	ME_ASSERT(ctx.typeDesc);
	ME_ASSERT(ctx.allocator);
	ME_ASSERT(ctx.source.data);
	ME_ASSERT(ctx.source.size == ctx.typeDesc->size);
	ME_ASSERT(!ctx.dest);
	ME_ASSERT(!ctx.payload);
	ME_ASSERT(!ctx.chunker);
	ME_ASSERT(!ctx.parentType);
}

static void DeserializePrologue(const SerializationContext& ctx)
{
	ME_ASSERT(ctx.typeDesc);
	ME_ASSERT(ctx.outResult);
	ME_ASSERT(ctx.source.data);
	ME_ASSERT(ctx.dest.data);
	ME_ASSERT(ctx.dest.size == ctx.typeDesc->size);
	ME_ASSERT(!ctx.chunker);
	ME_ASSERT(!ctx.parentType);
}

static bool ChunkDynArray(
	const meTypeDescriptor& td,
	meChunker& chunker,
	void* data,
	meAllocator* allocator,
	const meTypeDescriptor* parentType,
	meSerializeResult* outResult,
	const SerializationContext* rootContext = nullptr)
{
	const meTypeDescriptor* fieldDesc = parentType ? parentType : &td;
	ME_ASSERT(fieldDesc->templatedTypes && fieldDesc->templatedTypes.size == 1);
	const meTypeDescriptor& elemType = *fieldDesc->templatedTypes[0];
	DynArrayAny& arr = *(DynArrayAny*)data;
	u32 count = DynArrayGetSize(arr);
	chunker.Do(count);
	if (chunker.IsReadMode())
	{
		ME_ASSERT(allocator);
		if (arr)
		{
			DynArrayDestroy(arr);
		}
		arr = DynArrayCreate<u8>(allocator, MEMAX(count, (u32)1), elemType.size);
		arr.header.size = count;
	}
	for (u32 i = 0; i < count; i++)
	{
		void* elemData = arr.data + ((u64)i * elemType.size);
		if (chunker.IsReadMode())
		{
			elemType.ConstructDefault(elemData);
		}
		if (!ChunkWithTypeDescriptor(elemType, chunker, elemData, allocator, fieldDesc, outResult, rootContext))
		{
			return false;
		}
	}
	return true;
}

static bool ChunkWithTypeDescriptor(
	const meTypeDescriptor& td,
	meChunker& chunker,
	void* data,
	meAllocator* allocator,
	const meTypeDescriptor* parentType,
	meSerializeResult* outResult,
	const SerializationContext* rootContext)
{
	if (!data || !td.ShouldSerialize())
	{
		return true;
	}

	const bool isRead = chunker.IsReadMode();
	const auto callback = isRead ? td.deserializerFn : td.serializerFn;
	if (callback)
	{
		SerializationContext ctx = {};
		ctx.typeDesc = &td;
		ctx.chunker = &chunker;
		ctx.allocator = allocator;
		ctx.parentType = parentType ? parentType : &td;
		if (isRead)
		{
			ctx.dest = meSpan(data, td.size);
			ctx.outResult = outResult;
		}
		else
		{
			ctx.source = meSpan(data, td.size);
			ctx.rootContext = rootContext;
		}
		return callback(td, ctx);
	}
	if (td.thisType && TEST_BIT(td.flags, meTypeDescriptorFlag_ConstantArray))
	{
		u32 fixedCount = td.thisType->size ? td.size / td.thisType->size : 0;
		for (u32 i = 0; i < fixedCount; i++)
		{
			void* elementData = (u8*)data + (td.thisType->size * i);
			if (!ChunkWithTypeDescriptor(*td.thisType, chunker, elementData, allocator, &td, outResult, rootContext))
			{
				return false;
			}
		}
		return true;
	}
	if (td.thisType && td.fields.size == 0)
	{
		return ChunkWithTypeDescriptor(*td.thisType, chunker, data, allocator, &td, outResult, rootContext);
	}
	if (td.fields.size > 0)
	{
		return meTypeDescriptorWalkMembers(td, data, [&](const meTypeDescriptorMember& member)
        {
            meChunker& stream = member.field.isPayload ? chunker.Payload() : chunker;
            return ChunkWithTypeDescriptor(member.field, stream, member.data, allocator, &td, outResult, rootContext);
        });
	}
	ME_ASSERT(!"No serializer for type descriptor");
	return false;
}

static meSerializeResult SerializeChunkedBlocking(SerializationContext& ctx)
{
	const meTypeDescriptor& typeDesc = *ctx.typeDesc;
	auto serialize = [&ctx, &typeDesc](meChunker& stream)
	{
		return ChunkWithTypeDescriptor(typeDesc, stream, ctx.source.data, ctx.allocator, nullptr, nullptr, &ctx);
	};

	meSerializedHeader* header = meSerializeTryGetSerializedHeader(typeDesc, ctx.source);
	if (header)
	{
		header->magic = ME_BINARY_SERIALIZED_MAGIC;
		header->formatVersion = ME_BINARY_SERIALIZED_VERSION;
		header->typeVersion = typeDesc.version;
		header->typeNameHash = meSerializeTypeNameHash(typeDesc);
		DynArrayClear(header->dependencies);

		// Dependencies live in the header, but asset references are encountered after the
        // header during the type walk. Do one measure pass to collect dependencies, then
        // measure again with the completed header so allocation size is correct.
        // TODO: serialize an offset pointer for the dependencies list in the header and then fill in the actual dependencies later so we don't need to do this twice.
		meChunker collect(meChunker::Pass::Measure);
		if (!serialize(collect))
        {
            LOG_ERROR(Serialize, "failed to collect asset dependencies during serialization");
			return meSerializeResult::SER_FAILURE;
        }
	}

	meChunker payloadSize(meChunker::Pass::Measure);
	meChunker size(meChunker::Pass::Measure, {}, &payloadSize);
    bool serialized = serialize(size);
	if (!serialized || !size.BytesProcessed() || payloadSize.BytesProcessed() > UINT32_MAX)
    {
        LOG_ERROR(Serialize, "failed to measure asset type size during serialization");
		return meSerializeResult::SER_FAILURE;
    }
	if (header)
    {
		header->payloadSize = (u32)payloadSize.BytesProcessed();
    }

	ctx.dest = MEALLOC(ctx.allocator, size.BytesProcessed());

	if (payloadSize.BytesProcessed())
	{
		ctx.payload = MEALLOC(ctx.allocator, payloadSize.BytesProcessed());
	}

	meChunker payload(meChunker::Pass::Write, ctx.payload);
	meChunker write(meChunker::Pass::Write, ctx.dest, &payload);
	serialized = serialize(write);
	if (!serialized)
    {
        LOG_ERROR(Serialize, "failed to serialize asset");
		goto fail;
    }
	if (!write.IsWriteMode() || write.Remaining())
    {
        LOG_ERROR(Serialize, "serialization failed, the chunker caught an error at some point in the main asset");
		goto fail;
    }
	if (!payload.IsWriteMode() || payload.Remaining())
    {
        LOG_ERROR(Serialize, "serialization failed, the chunker caught an error at some point in the asset payload");
		goto fail;
    }

	return meSerializeResult::SER_SUCCESS;
fail:
    if (ctx.dest) MEFREE(ctx.allocator, ctx.dest.data);
    if (ctx.payload) MEFREE(ctx.allocator, ctx.payload.data);
    ctx.dest = {};
    ctx.payload = {};
    return meSerializeResult::SER_FAILURE;
}

static void DeserializeChunkedBlocking(SerializationContext& ctx, StringView filepath = {})
{
	const meTypeDescriptor& typeDesc = *ctx.typeDesc;
	meSerializeResult& outResult = *ctx.outResult;
	outResult.result = meSerializeResult::SER_FAILURE;
	meMemoryMappedFile payloadFileMapping = {};
	meSpan payloadData = ctx.payload;
	if (TypeHasSerializedHeader(typeDesc))
	{
		meSerializedHeader header = {};
		auto status = meSerializeTryReadHeader(ctx.source, typeDesc, GetTLScratch(), header);
		if (status != meSerializeResult::SER_SUCCESS)
		{
			outResult.result = status;
            LOG_ERROR(Serialize, "Failed to read asset header during deserialization");
			return;
		}

		if (header.payloadSize && filepath)
		{
			StringView path = StringFormatTmp(STRING_FMT ".payload", STRING_VAARGS(filepath));
			if (!meOSMapFile(payloadFileMapping, path, OSFileFlags_OnlyIfExists | OSFileFlags_ReadOnly | OSFileFlags_ScopedFile))
            {
                LOG_ERROR(Serialize, "Failed to map asset payload during deserialization");
				return;
            }
			payloadData = meSpan(payloadFileMapping.ptr, payloadFileMapping.size);
		}
		if (payloadData.size != header.payloadSize)
        {
            LOG_ERROR(Serialize, "Payload size is different from what the header's payload size said");
			return;
        }
	}

	if (typeDesc.setToDefaultsFn)
    {
		typeDesc.ConstructDefault(ctx.dest.data);
    }

	meChunker payload(meChunker::Pass::Read, payloadData);
	meChunker read(meChunker::Pass::Read, ctx.source, &payload);
    bool result = ChunkWithTypeDescriptor(typeDesc, read, ctx.dest.data, ctx.allocator, nullptr, &outResult);
	if (!result || !read.IsReadMode() || read.Remaining() || !payload.IsReadMode() || payload.Remaining())
    {
        LOG_ERROR(Serialize, "Failed to deserialize asset payload");
		return;
    }

	outResult.serializedUniqueIdentifier = HashBytesL((u8*)ctx.source.data, ctx.source.size);
	outResult.result = meSerializeResult::SER_SUCCESS;
}

bool sizedBufferSerializer(
	const meTypeDescriptor& typedescriptor,
	SerializationContext& ctx)
{
	ME_ASSERT(ctx.chunker);
	meSpan& span = *(meSpan*)ctx.source.data;
	ctx.chunker->DoBytes(span);
	return true;
}

bool sizedBufferDeserializer(
	const meTypeDescriptor& typedescriptor,
	SerializationContext& ctx)
{
	meSpan* outputSpan = (meSpan*)ctx.dest.data;
	ME_ASSERT(ctx.chunker);
	if (ctx.chunker->IsReadMode() && outputSpan->data)
	{
		ME_ASSERT(ctx.allocator);
		MEFREE(ctx.allocator, outputSpan->data);
		*outputSpan = {};
	}
	ctx.chunker->DoBytes(*outputSpan, ctx.allocator);
	return true;
}

static meAllocator* meStringDeserializerAllocatorOrDefault(const SerializationContext& ctx)
{
	return ctx.allocator ? ctx.allocator : GetStringAllocator();
}

bool stringSerializer(
	const meTypeDescriptor& typedescriptor,
	SerializationContext& ctx)
{
	String& str = *(String*)ctx.source.data;
	ME_ASSERT(ctx.chunker);
	ctx.chunker->DoString(str);
	return true;
}

bool stringDeserializer(
	const meTypeDescriptor& typedescriptor,
	SerializationContext& ctx)
{
	meAllocator* allocator = meStringDeserializerAllocatorOrDefault(ctx);
	String* ownedStr = (String*)ctx.dest.data;
	ME_ASSERT(ctx.chunker);
	ctx.chunker->DoString(*ownedStr, allocator);
	return true;
}

static bool ChunkPrimitiveWithTypeDescriptor(
	const meTypeDescriptor& td,
	meChunker& chunker,
	void* data)
{
	if (&td == &TD_INT)                  { chunker.Do(*(s32*)data); return true; }
	else if (&td == &TD_UNSIGNED_INT)    { chunker.Do(*(u32*)data); return true; }
	else if (&td == &TD_LONG_LONG)       { chunker.Do(*(s64*)data); return true; }
	else if (&td == &TD_UNSIGNED_LONG_LONG) { chunker.Do(*(u64*)data); return true; }
	else if (&td == &TD_LONG)            { chunker.Do(*(long*)data); return true; }
	else if (&td == &TD_UNSIGNED_LONG)   { chunker.Do(*(unsigned long*)data); return true; }
	else if (&td == &TD_SHORT)           { chunker.Do(*(s16*)data); return true; }
	else if (&td == &TD_UNSIGNED_SHORT)  { chunker.Do(*(u16*)data); return true; }
	else if (&td == &TD_CHAR)            { chunker.Do(*(s8*)data); return true; }
	else if (&td == &TD_UNSIGNED_CHAR)   { chunker.Do(*(u8*)data); return true; }
	else if (&td == &TD_WCHAR_T)         { chunker.Do(*(wchar_t*)data); return true; }
	else if (&td == &TD_FLOAT)           { chunker.Do(*(float*)data); return true; }
	else if (&td == &TD_DOUBLE)          { chunker.Do(*(double*)data); return true; }
	else if (&td == &TD_BOOL)            { chunker.Do(*(bool*)data); return true; }
	else if (&td == &TD_VEC3)            { chunker.DoArray((float*)data, 3); return true; }
	else if (&td == &TD_QUAT)            { chunker.DoArray((float*)data, 4); return true; }
	ME_ASSERT(!"Unhandled primitive serializer type");
	return false;
}

bool primitiveSerializer(
	const meTypeDescriptor& td,
	SerializationContext& ctx)
{
	ME_ASSERT(ctx.chunker);
	return ChunkPrimitiveWithTypeDescriptor(td, *ctx.chunker, ctx.source.data);
}

bool primitiveDeserializer(
	const meTypeDescriptor& td,
	SerializationContext& ctx)
{
	ME_ASSERT(ctx.chunker);
	return ChunkPrimitiveWithTypeDescriptor(td, *ctx.chunker, ctx.dest.data);
}

bool serializationDisallowed(
	const meTypeDescriptor& td,
	SerializationContext& ctx)
{
	LOG_ERROR(Serialize, "Serialization is disallowed for type {}", LogSV(td.name));
	ME_ASSERT(!"Serialization is disallowed for this type descriptor");
	return false;
}

bool deserializationDisallowed(
	const meTypeDescriptor& td,
	SerializationContext& ctx)
{
	LOG_ERROR(Serialize, "Deserialization is disallowed for type {}", LogSV(td.name));
	ME_ASSERT(!"Deserialization is disallowed for this type descriptor");
	return false;
}

void DeserializeFromFileBlocking(
	StringView filepath,
	SerializationContext& ctx)
{
	ctx.outResult->result = meSerializeResult::SER_FAILURE;
	OSFileReference file;
	if (!meOSOpenFile(file, filepath, OSFileFlags_OnlyIfExists | OSFileFlags_ScopedFile | OSFileFlags_ReadOnly))
    {
        LOG_ERROR(Serialize, "Failed to open file while deserializing {}", LogSV(filepath));
		return;
    }
	u64 size = meOSGetFileSize(file);
	if (!size)
    {
        LOG_ERROR(Serialize, "File size reported 0 for {}", LogSV(filepath));
		return;
    }
	ctx.source = MEALLOC(GetTLScratch(), size);
	if (!meOSReadFileContents(file, ctx.source.data, size))
    {
        LOG_ERROR(Serialize, "failed to read file {}", LogSV(filepath));
		return;
    }

	DeserializePrologue(ctx);
	DeserializeChunkedBlocking(ctx, filepath);
}

meSerializeResult SerializeBlocking(SerializationContext& ctx)
{
	SerializePrologue(ctx);
	return SerializeChunkedBlocking(ctx);
}

void DeserializeBlocking(SerializationContext& ctx)
{
	DeserializePrologue(ctx);
	DeserializeChunkedBlocking(ctx);
}



// =========================================================



bool DynArraySerializerFn(
	const meTypeDescriptor& typeDescriptor,
	SerializationContext& ctx)
{
	const meTypeDescriptor* parentType = ctx.parentType;
	// DynArray is templated, and so requires the parent type to understand the template args, see comment in meTypeDescriptor struct
	ME_ASSERT(parentType);
	ME_ASSERT(ctx.chunker);
	return ChunkDynArray(typeDescriptor, *ctx.chunker, ctx.source.data, ctx.allocator, parentType, nullptr, ctx.rootContext);
}

bool DynArrayDeserializerFn(
	const meTypeDescriptor& typeDescriptor,
	SerializationContext& ctx)
{
	const meTypeDescriptor* parentType = ctx.parentType;
	// DynArray is templated, and so requires the parent type to understand the template args, see comment in meTypeDescriptor struct
	ME_ASSERT(parentType);
	ME_ASSERT(ctx.chunker);
	return ChunkDynArray(typeDescriptor, *ctx.chunker, ctx.dest.data, ctx.allocator, parentType, ctx.outResult);
}

static void AddAssetDependency(DynArray<MAID>* dependencies, MAID maid, meAllocator* allocator)
{
	if (!dependencies || !maid)
	{
		return;
	}
	if (!*dependencies)
	{
		*dependencies = DynArrayCreate<MAID>(allocator);
	}
	for (DynArray_Foreach(*dependencies, i))
	{
		if ((*dependencies)[i] == maid)
		{
			return;
		}
	}
	DynArrayPush(*dependencies, maid);
}

bool meAssetSerializerFn(const meTypeDescriptor&, SerializationContext& ctx)
{
	const meAsset* asset = (const meAsset*)ctx.source.data;
	ME_ASSERT(ctx.chunker);
	ME_ASSERT(ctx.rootContext);

	MAID assetId = asset->id;
	const SerializationContext& root = *ctx.rootContext;
	meSerializedHeader* serializedHeader = meSerializeTryGetSerializedHeader(*root.typeDesc, root.source);
	if (!serializedHeader)
	{
		return false;
	}
	AddAssetDependency(&serializedHeader->dependencies, assetId, ctx.allocator);
	return ChunkWithTypeDescriptor(TD_MAID, *ctx.chunker, &assetId, ctx.allocator, nullptr, nullptr, ctx.rootContext);
}

bool meAssetDeserializerFn(const meTypeDescriptor& td, SerializationContext& ctx)
{
    meAsset* outAsset = (meAsset*)ctx.dest.data;
    ME_ASSERT(ctx.chunker);
    *outAsset = meAsset();

    MAID templateMaid = {};
	if (!ChunkWithTypeDescriptor(TD_MAID, *ctx.chunker, &templateMaid, ctx.allocator, nullptr, ctx.outResult))
	{
		LOG_ERROR(Serialize, "meAsset reference malformed");
		return false;
	}

    outAsset->id = templateMaid;
    outAsset->runtimeHandle = ME_RESOURCE_INVALID;
    outAsset->loadStage = Unloaded;
    if (ctx.outResult)
    {
        meAssetIndexRecordDependency(ctx.outResult->ownerMaid, templateMaid);
    }
    return true;
}

bool meAssetEqualsFn(const meTypeDescriptor& td, const void* a, const void* b)
{
    const meAsset* assetA = (const meAsset*)a;
    const meAsset* assetB = (const meAsset*)b;

    if (assetA->id != assetB->id)
    {
        return false;
    }

    // Determine whether each side is a loaded instance (vs. a plain template ref).
    // Mirrors the isInstance check in meAssetSerializerFn.
    bool aIsInstance = assetA->runtimeHandle
                    && assetA->runtimeHandle.type == meResourceType_InstanceAsset
                    && assetA->loadStage == Loaded;
    bool bIsInstance = assetB->runtimeHandle
                    && assetB->runtimeHandle.type == meResourceType_InstanceAsset
                    && assetB->loadStage == Loaded;

    if (aIsInstance != bIsInstance)
    {
        return false;
    }

    if (!aIsInstance)
    {
        return true;
    }

    // Both are loaded instances of the same template.
    // The same meResource means the same resource-pool slot, so identical data.
    // Alternative is to do more depthy comparison, but in practice i don't think that's necessary.
    // NOTE: that does also mean two separate loaded runtime handles with identical content will compare false. That's fine though.
    return assetA->runtimeHandle == assetB->runtimeHandle;
}
