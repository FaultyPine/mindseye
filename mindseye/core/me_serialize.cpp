#include "core/me_log.h"
#include "me_serialize.h"

#include "reflector/reflection_types.h"
#include "platform/me_os.h"
#include "core/me_math.h"
#include "core/containers/dynarray.h"
#include "asset/me_asset.h"
#include "asset/me_asset_index.h"
#include "core/me_chunker.h"

ME_DEFINE_LOG_CATEGORY(Serialize);

using FieldPredicate = bool (*)(const meTypeDescriptorMember&);

static bool ChunkWithTypeDescriptor(
	const meTypeDescriptor& td,
	meChunker& chunker,
	void* data,
	meAllocator* allocator,
	const meTypeDescriptor* parentType,
	meSerializeResult* outResult,
	const SerializationContext* rootContext = nullptr,
	FieldPredicate predicate = nullptr);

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

// Only plain structs can mix payload and non-payload fields.
// Arrays and custom serializers are handled as a single unit
// Example: in a root serialized type, you can have a struct field. In that struct you can have 1/3 fields be payload fields
// But, in a root serialized type, if you have an array of that same struct, it will either be entirely payload or entirely not payload depending on the tag of the array field.
static bool HasChunkableMembers(const meTypeDescriptor& field, bool reading)
{
	if (TEST_BIT(field.flags, meTypeDescriptorFlag_ConstantArray))
	{
		return false;
	}

	auto& type = field.thisType ? *field.thisType : field;
	auto callback = reading ? type.deserializerFn : type.serializerFn;
	return type.fields.size && !callback;
}

static bool ChunkWithTypeDescriptor(
	const meTypeDescriptor& td,
	meChunker& chunker,
	void* data,
	meAllocator* allocator,
	const meTypeDescriptor* parentType,
	meSerializeResult* outResult,
	const SerializationContext* rootContext,
	FieldPredicate predicate)
{
	if (!data || !td.ShouldSerialize())
	{
		return true;
	}

	bool isRead = chunker.IsReadMode();
	auto callback = isRead ? td.deserializerFn : td.serializerFn;
	if (callback)
	{
		SerializationContext ctx = {};
		ctx.typeDesc = &td;
		ctx.chunker = &chunker;
		ctx.rootContext = rootContext;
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
		return ChunkWithTypeDescriptor(*td.thisType, chunker, data, allocator, &td, outResult, rootContext, predicate);
	}
	if (td.fields.size > 0)
	{
		return meTypeDescriptorWalkMembers(td, data, [&](const meTypeDescriptorMember& member)
		{
			bool selected = !predicate || predicate(member);
			if (!selected && !HasChunkableMembers(member.field, isRead))
			{
				return true;
			}
			bool ok = ChunkWithTypeDescriptor(member.field, chunker, member.data, allocator, &td, outResult, rootContext, predicate);
			return ok && chunker.IsValid();
		});
	}
	ME_ASSERT(!"No serializer for type descriptor");
	return false;
}

static bool ChunkBinary(SerializationContext& ctx, meChunker::Pass pass, meSpan bytes, u64& size, u64& payloadSize)
{
	bool reading = pass == meChunker::Pass::Read;
	void* data = reading ? ctx.dest.data : ctx.source.data;
	auto chunk = [&](meChunker& stream, FieldPredicate predicate)
	{
		bool ok = ChunkWithTypeDescriptor(*ctx.typeDesc, stream, data, ctx.allocator, nullptr,
			reading ? ctx.outResult : nullptr, &ctx, predicate);
		return ok && stream.IsValid();
	};

	meChunker metadata(pass, bytes);
	bool metadataOk = chunk(metadata, [](const meTypeDescriptorMember& member)
	{
		return !member.field.isPayload;
	});
	if (!metadataOk)
	{
		return false;
	}

	u64 offset = metadata.BytesProcessed();
    // in case we're serializing a primitive, array, or custom serialized type as the root serialized thing, dont accidentally serialize it twice from the below payload pass
	if (!HasChunkableMembers(*ctx.typeDesc, reading))
	{
		size = offset;
		payloadSize = 0;
		return pass == meChunker::Pass::Measure || size == bytes.size;
	}

	meSpan remaining = bytes.data ? bytes.Subspan(offset) : meSpan{};
	meChunker payload(pass, remaining);
	bool payloadOk = chunk(payload, [](const meTypeDescriptorMember& member)
	{
		return member.field.isPayload;
	});
	if (!payloadOk)
	{
		return false;
	}

	payloadSize = payload.BytesProcessed();
	size = offset + payloadSize;
	return pass == meChunker::Pass::Measure || size == bytes.size;
}

static meSerializeResult SerializeChunkedBlocking(SerializationContext& ctx)
{
	auto& typeDesc = *ctx.typeDesc;
	u64 payloadSize = 0;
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
		bool collected = ChunkWithTypeDescriptor(typeDesc, collect, ctx.source.data, ctx.allocator, nullptr, nullptr, &ctx);
		if (!collected)
		{
			LOG_ERROR(Serialize, "Failed to collect asset dependencies during serialization");
			return meSerializeResult::SER_FAILURE;
		}
	}

	u64 size = 0;
	bool measured = ChunkBinary(ctx, meChunker::Pass::Measure, {}, size, payloadSize);
	if (!measured || !size || payloadSize > UINT32_MAX)
	{
		return meSerializeResult::SER_FAILURE;
	}
	if (header)
	{
		header->payloadSize = (u32)payloadSize;
	}

	ctx.dest = MEALLOC(ctx.allocator, size);

	u64 writtenPayloadSize = 0;
	bool written = ChunkBinary(ctx, meChunker::Pass::Write, ctx.dest, size, writtenPayloadSize);
	if (!written || writtenPayloadSize != payloadSize)
	{
		LOG_ERROR(Serialize, "Failed to serialize asset");
		MEFREE(ctx.allocator, ctx.dest.data);
		ctx.dest = {};
		return meSerializeResult::SER_FAILURE;
	}
	return meSerializeResult::SER_SUCCESS;
}

static void DeserializeChunkedBlocking(SerializationContext& ctx)
{
	auto& typeDesc = *ctx.typeDesc;
	meSerializeResult& outResult = *ctx.outResult;
	outResult.result = meSerializeResult::SER_FAILURE;
	bool hasHeader = TypeHasSerializedHeader(typeDesc);
	meSerializedHeader header = {};
	if (hasHeader)
	{
		auto status = meSerializeTryReadHeader(ctx.source, typeDesc, GetTLScratch(), header);
		if (status != meSerializeResult::SER_SUCCESS)
		{
			outResult.result = status;
			LOG_ERROR(Serialize, "Failed to read asset header during deserialization");
			return;
		}
	}

	if (typeDesc.setToDefaultsFn)
	{
		typeDesc.ConstructDefault(ctx.dest.data);
	}

	u64 size = 0;
	u64 payloadSize = 0;
	bool read = ChunkBinary(ctx, meChunker::Pass::Read, ctx.source, size, payloadSize);
	if (!read)
	{
		LOG_ERROR(Serialize, "Failed to deserialize asset");
		return;
	}
	if (hasHeader && payloadSize != header.payloadSize)
	{
		LOG_ERROR(Serialize, "Asset payload size does not match header");
		return;
	}

	outResult.result = meSerializeResult::SER_SUCCESS;
}

bool sizedBufferSerializer(
	const meTypeDescriptor& typedescriptor,
	SerializationContext& ctx)
{
	ME_ASSERT(ctx.chunker);
	meSpan& span = *(meSpan*)ctx.source.data;
	ctx.chunker->DoBytes(span, ctx.allocator);
	return true;
}

bool sizedBufferDeserializer(
	const meTypeDescriptor& typedescriptor,
	SerializationContext& ctx)
{
	meSpan* outputSpan = (meSpan*)ctx.dest.data;
	ME_ASSERT(ctx.chunker);
	ME_ASSERT(!*outputSpan); // we should be deserializing into a default-initialized buffer
	ctx.chunker->DoBytes(*outputSpan, ctx.allocator);
	return ctx.chunker->IsValid();
}

void spanSharedDestroy(const meTypeDescriptor&, DestroyContext& ctx)
{
    // just releasing the refcount
    *(meSpanShared*)ctx.data = meSpanShared{};
}

bool spanSharedDeepCopy(const meTypeDescriptor&, SerializationContext& ctx)
{
    // we dont actually deep copy the content (just bump ref), since that's the whole point of the shared ptr
    new (ctx.dest.data) meSpanShared(*(meSpanShared*)ctx.source.data);
    return true;
}

bool spanSharedDeserializer(
    const meTypeDescriptor& typeDesc,
    SerializationContext& ctx)
{
    meSpanShared& destSpan = *(meSpanShared*)ctx.dest.data;
    ME_ASSERT(!destSpan); // we should be deserializing into a default-initialized buffer
    // DoBytes normally copies the content, but we can avoid doing that here
    // nullptr for the read allocator indicates that we just get a non-owning span deserialized into destSpan
    ctx.chunker->DoBytes(destSpan, nullptr);
    if (!ctx.chunker->IsValid())
    {
        return false;
    }
    if (!destSpan.size)
    {
        destSpan = {};
        return true;
    }
    // individual fields don't get their "source" set during deserialization (aka reads)
    // the actual allocated buffer we care about lives at the root-level call to the deserialize function
    // since it's shared, we can just refcount it here to persist that memory for the lifetime of this object
    // so we don't need to re-copy it
    if (ctx.rootContext && ctx.rootContext->source.owner)
    {
        destSpan.owner = ctx.rootContext->source.owner;
        return true;
    }
    // if there was no owning memory, we need to start ownership here
    meAllocator* allocator = ctx.allocator;
    Allocation copy = MEALLOC(allocator, destSpan.size);
    BufferCopy(copy, destSpan);
    destSpan = meSpanShared(copy, meSharedPtr<void>(copy.data, [allocator](void* ptr){
        MEFREE(allocator, ptr);
    }));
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

bool SerializeToFileBlocking(StringView path, meSpan source, meTypeDescriptor* type)
{
    SerializationContext ctx = {};
    ctx.allocator = GetTLScratch();
    ctx.source = source;
    ctx.typeDesc = type;
    meSerializeResult result = SerializeBlocking(ctx);
    if (result != meSerializeResult::SER_SUCCESS)
    {
        LOG_ERROR(Serialize, "Failed to serialize data for {}", LogSV(path));
        return false;
    }
    if (!meOSWriteFileContentAtomic(path, ctx.dest.data, ctx.dest.size))
    {
        LOG_ERROR(Serialize, "Failed to write file {}", LogSV(path));
        return false;
    }
    return true;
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
	DeserializeChunkedBlocking(ctx);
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
	return ChunkDynArray(typeDescriptor, *ctx.chunker, ctx.dest.data, ctx.allocator, parentType, ctx.outResult, ctx.rootContext);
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
	return ChunkWithTypeDescriptor(TD_MAID, *ctx.chunker, &assetId, ctx.allocator, ctx.parentType, ctx.outResult, ctx.rootContext);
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
    // we load assets lazily on access, so during deserialization, this is just a reference to the asset id and nothing is loaded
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
