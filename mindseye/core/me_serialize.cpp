#include "me_serialize.h"

#include "reflector/reflection_types.h"
#include "platform/me_os.h"
#include "core/me_math.h"
#include "core/containers/dynarray.h"
#include "asset/me_asset.h"
#include "asset/me_asset_index.h"
#include "core/me_chunker.h"
#include "core/me_scope_exit.h"

ME_DEFINE_LOG_CATEGORY(Serialize);

static bool ChunkWithTypeDescriptor(
	const meTypeDescriptor& td,
	meChunker& chunker,
	void* data,
	meAllocator* allocator,
	const meTypeDescriptor* parentType,
	meSerializeResult* outResult,
	const SerializationContext* rootContext = nullptr,
	bool resetPresentFieldsBeforeRead = false);

static bool TryReadSerializedHeaderField(
	meSerializationMode mode,
	meSpan sourceData,
	meAllocator* allocator,
	meSerializedHeader& header);

static bool ValidateSerializedHeader(
	const meSerializedHeader& header,
	const meTypeDescriptor& typeDesc,
	meSerializeResult& outResult);

static u32 meSerializeTypeNameHash(const meTypeDescriptor& typeDesc)
{
	return HashBytes((u8*)typeDesc.name.data, (u32)typeDesc.name.len);
}

static bool SerializedBufferStartsWithBinaryHeader(meSpan serializedBuffer)
{
	if (serializedBuffer.size < offsetof(meSerializedHeader, typeVersion))
	{
		return false;
	}

	const meSerializedHeader* header = (const meSerializedHeader*)serializedBuffer.data;
	return header->magic == ME_BINARY_SERIALIZED_MAGIC &&
		header->formatVersion == ME_BINARY_SERIALIZED_VERSION;
}

bool meSerializeTryReadBinaryHeader(
	meSpan serializedBuffer,
	meSerializedHeader* outHeader)
{
	if (!SerializedBufferStartsWithBinaryHeader(serializedBuffer))
	{
		return false;
	}

	meSerializedHeader header = {};
	meAllocator* allocator = GetTLScratch();
	if (!TryReadSerializedHeaderField(meSerializationMode_Binary, serializedBuffer, allocator, header))
	{
		return false;
	}
	if (header.magic != ME_BINARY_SERIALIZED_MAGIC ||
		header.formatVersion != ME_BINARY_SERIALIZED_VERSION)
	{
		return false;
	}
	if (outHeader)
	{
		*outHeader = header;
	}
	return true;
}

static bool PrepareSerializedHeaderInAssetData(
	const meTypeDescriptor& typeDesc,
	meSpan assetData,
	bool resetDependencies)
{
	meSerializedHeader* serializedHeader = meSerializeTryGetSerializedHeader(typeDesc, assetData);
	if (!serializedHeader)
	{
		return false;
	}

	meSerializedHeader& header = *serializedHeader;
	MAID assetHeader = header.assetHeader;
	header.magic = ME_BINARY_SERIALIZED_MAGIC;
	header.formatVersion = ME_BINARY_SERIALIZED_VERSION;
	header.typeVersion = typeDesc.version;
	header.typeNameHash = meSerializeTypeNameHash(typeDesc);
	header.payloadSize = 0;
	header.assetHeader = assetHeader;
	if (resetDependencies)
	{
		DynArrayClear(header.dependencies);
	}
	return true;
}

bool meSerializeTryReadHeader(
	meSerializationMode mode,
	meSpan serializedBuffer,
	const meTypeDescriptor& typeDesc,
	meAllocator* allocator,
	meSerializedHeader* outHeader)
{
	meSerializedHeader header = {};
	if (mode == meSerializationMode_Binary && !SerializedBufferStartsWithBinaryHeader(serializedBuffer))
	{
		return false;
	}

	meAllocator* readAllocator = allocator ? allocator : GetTLScratch();
	meSerializeResult result = {};
	if (!TryReadSerializedHeaderField(mode, serializedBuffer, readAllocator, header) ||
		!ValidateSerializedHeader(header, typeDesc, result))
	{
		return false;
	}
	if (outHeader)
	{
		*outHeader = header;
	}
	return true;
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
		[&](const meTypeDescriptorMember& member)
		{
			result = IsSerializedHeaderField(member.field);
			return !result;
		},
		false);
	return result;
}

static bool ValidateSerializedHeader(
	const meSerializedHeader& header,
	const meTypeDescriptor& typeDesc,
	meSerializeResult& outResult)
{
	if (header.magic != ME_BINARY_SERIALIZED_MAGIC ||
		header.formatVersion != ME_BINARY_SERIALIZED_VERSION)
	{
		outResult.result = meSerializeResult::SER_FAILURE;
		return false;
	}
	if (header.typeNameHash != meSerializeTypeNameHash(typeDesc))
	{
		LOG_ERROR(Serialize, "Type mismatch deserializing. Expected {}", LogSV(typeDesc.name));
		outResult.result = meSerializeResult::SER_FAILURE;
		return false;
	}
	if (header.typeVersion != typeDesc.version)
	{
		LOG_ERROR(Serialize, "Version mismatch deserializing type {}. Expected version {} but got version {}",
			LogSV(typeDesc.name), typeDesc.version, header.typeVersion);
		outResult.result = meSerializeResult::SER_VERSION_MISMATCH;
		return false;
	}
	return true;
}

static bool DeepCopyParentAssetIfNeeded(
	const meSerializedHeader& header,
	const meTypeDescriptor& typeDesc,
	SerializationContext& ctx)
{
	if (!header.parentAsset)
	{
		return false;
	}
	if (header.parentAsset.GetType() != header.assetHeader.GetType())
	{
		LOG_ERROR(Serialize, "Parent asset type does not match child asset type");
		ctx.outResult->result = meSerializeResult::SER_FAILURE;
		return false;
	}

	MAID parentMaid = header.parentAsset;
	meAssetRequestLoadTemplate(&parentMaid, 1);
	if (!meAssetWaitUntilLoadstage({ &parentMaid, 1 }, Loaded))
	{
		LOG_ERROR(Serialize, "Failed to load parent asset while deserializing inherited asset");
		ctx.outResult->result = meSerializeResult::SER_FAILURE;
		return false;
	}

	meAsset* parentAsset = meAssetTryGetTemplate(parentMaid);
	if (!parentAsset || !parentAsset->runtimeHandle)
	{
		LOG_ERROR(Serialize, "Parent asset was not available after load");
		ctx.outResult->result = meSerializeResult::SER_FAILURE;
		return false;
	}

	meAssetLoader* loader = meAssetSystemGet().assetLoaders[parentMaid.GetType()];
	if (!loader || loader->assetTypeDesc != &typeDesc)
	{
		LOG_ERROR(Serialize, "Parent asset loader does not match deserialized asset type");
		ctx.outResult->result = meSerializeResult::SER_FAILURE;
		return false;
	}

    ScopedAssetOpaqueLockR parentData(*parentAsset);
	SerializationContext copyCtx = {};
	copyCtx.source = meSpan(parentData.Get().get(), typeDesc.size);
	copyCtx.dest = ctx.dest;
	copyCtx.allocator = ctx.allocator;
	return meTypeDescriptorDeepCopy(typeDesc, copyCtx);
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
	const SerializationContext* rootContext = nullptr,
	bool resetPresentFieldsBeforeRead = false)
{
	const meTypeDescriptor* fieldDesc = parentType ? parentType : &td;
	ME_ASSERT(fieldDesc->templatedTypes && fieldDesc->templatedTypes.size == 1);
	const meTypeDescriptor& elemType = *fieldDesc->templatedTypes[0];
	DynArrayAny& arr = *(DynArrayAny*)data;
	u32 count = DynArrayGetSize(arr);
	if (!chunker.BeginArray(count))
	{
		return false;
	}
	ME_ON_SCOPE_EXIT([&chunker]() { chunker.EndArray(); });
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
		if (!chunker.Element(i))
		{
			return false;
		}
		ME_ON_SCOPE_EXIT([&chunker]() { chunker.EndElement(); });
		if (!ChunkWithTypeDescriptor(elemType, chunker, elemData, allocator, fieldDesc, outResult, rootContext, resetPresentFieldsBeforeRead))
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
	const SerializationContext* rootContext,
	bool resetPresentFieldsBeforeRead)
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
		ctx.mode = chunker.GetSerializationMode();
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
		u32 count = fixedCount;
		if (!chunker.BeginFixedArray(count))
		{
			return false;
		}
		ME_ON_SCOPE_EXIT([&chunker]() { chunker.EndArray(); });
		if (count != fixedCount)
		{
			return false;
		}
		for (u32 i = 0; i < fixedCount; i++)
		{
			if (!chunker.Element(i))
			{
				return false;
			}
			ME_ON_SCOPE_EXIT([&chunker]() { chunker.EndElement(); });
			void* elementData = data ? (u8*)data + (td.thisType->size * i) : nullptr;
			if (!ChunkWithTypeDescriptor(*td.thisType, chunker, elementData, allocator, &td, outResult, rootContext, resetPresentFieldsBeforeRead))
			{
				return false;
			}
		}
		return true;
	}
	if (td.thisType && td.fields.size == 0)
	{
		return ChunkWithTypeDescriptor(*td.thisType, chunker, data, allocator, &td, outResult, rootContext, resetPresentFieldsBeforeRead);
	}
	if (td.fields.size > 0)
	{
		if (!chunker.BeginObject())
		{
			return false;
		}
		ME_ON_SCOPE_EXIT([&chunker]() { chunker.EndObject(); });
		bool result = meTypeDescriptorWalkMembers(td, data,
			[&](const meTypeDescriptorMember& member)
			{
				if (!chunker.Field(member))
				{
					// In text mode, field presence is the "set" bit. Missing fields keep
					// either the copied parent value or the type default.
					return true;
				}
				ME_ON_SCOPE_EXIT([&chunker, &member]() { chunker.EndField(member); });
				if (resetPresentFieldsBeforeRead && isRead)
				{
					DestroyContext destroy = { .data = member.data, .allocator = allocator, .parentType = &td };
					meTypeDescriptorDestroy(member.field, destroy);
				}
				return ChunkWithTypeDescriptor(member.field, chunker, member.data, allocator, &td, outResult, rootContext);
			});
		return result;
	}
	ME_ASSERT(!"No serializer for type descriptor");
	return false;
}

static bool TryReadSerializedHeaderField(
	meSerializationMode mode,
	meSpan sourceData,
	meAllocator* allocator,
	meSerializedHeader& header)
{
	meChunker chunker(mode, meChunker::Pass::Read, allocator, sourceData);
	if (!chunker.IsValid() || !chunker.BeginObject())
	{
		return false;
	}
	ME_ON_SCOPE_EXIT([&chunker]() { chunker.EndObject(); });
    meTypeDescriptorMember assetHeaderMember = {.field = TD_MEBASEASSET.fields[0] };
	if (!chunker.Field(assetHeaderMember))
	{
		return false;
	}
	ME_ON_SCOPE_EXIT([&chunker, &assetHeaderMember]() { chunker.EndField(assetHeaderMember); });
	bool success = ChunkWithTypeDescriptor(TD_MESERIALIZEDHEADER, chunker, &header, allocator, nullptr, nullptr);
	success &= chunker.IsReadMode();
    return success;
}

static u64 SerializeChunkerPass(
	SerializationContext& ctx,
    meChunker& chunker,
	bool resetDependencies = false)
{
	const meTypeDescriptor& typeDesc = *ctx.typeDesc;
	if (!PrepareSerializedHeaderInAssetData(typeDesc, ctx.source, resetDependencies))
	{
		return 0;
	}
	if (!ChunkWithTypeDescriptor(typeDesc, chunker, ctx.source.data, ctx.allocator, nullptr, nullptr, &ctx))
	{
		return 0;
	}
	if (!chunker.IsValid())
	{
		return 0;
	}
    meOwningSpan finalizedBuffer = chunker.Finalize(ctx.allocator);
	return finalizedBuffer.size;
}

static meSerializeResult SerializeChunkedBlocking(SerializationContext& ctx)
{
	auto isPayloadFieldPredicate = +[](meChunker* chunker, const meTypeDescriptorMember& member) -> bool
	{
		return member.field.isPayload;
	};
	auto isNotPayloadFieldPredicate = +[](meChunker* chunker, const meTypeDescriptorMember& member) -> bool
	{
		return !member.field.isPayload;
	};
	// Dependencies live in the header, but asset references are encountered after the
	// header during the type walk. Do one measure pass to collect dependencies, then
	// measure again with the completed header so allocation size is correct.
    // TODO: serialize an offset pointer for the dependencies list in the header and then fill in the actual dependencies later so we don't need to do this twice.
	meChunker measurePassForAssetDeps(ctx.mode, meChunker::Pass::Measure, ctx.allocator, ctx.dest);
	if (!SerializeChunkerPass(ctx, measurePassForAssetDeps, true))
	{
        return meSerializeResult::SER_FAILURE;
	}

    meChunker measurePass(ctx.mode, meChunker::Pass::Measure, ctx.allocator, ctx.dest, isNotPayloadFieldPredicate);
    u64 measuredSize = SerializeChunkerPass(ctx, measurePass);
	if (measuredSize == 0)
	{
        return meSerializeResult::SER_FAILURE;
	}

	// serialize the object into the destination buffer, ignoring payload fields
	ctx.dest = MEALLOC(ctx.allocator, measuredSize);
    meChunker writePass(ctx.mode, meChunker::Pass::Write, ctx.allocator, ctx.dest, isNotPayloadFieldPredicate);
	if (!ctx.dest || SerializeChunkerPass(ctx, writePass) != measuredSize)
	{
		MEFREE(ctx.allocator, ctx.dest.data);
		ctx.dest = {};
		return meSerializeResult::SER_FAILURE;
	}

	meSerializationMode prevMode = ctx.mode;
	ctx.mode = meSerializationMode_Binary;
	ME_ON_SCOPE_EXIT([&ctx, prevMode](){ ctx.mode = prevMode; });

	// serialize the payload fields into the separate destination buffer
	meChunker measurePassPayload(meSerializationMode_Binary, meChunker::Pass::Measure, ctx.allocator, ctx.payload, isPayloadFieldPredicate);
    u64 measuredPayloadSize = SerializeChunkerPass(ctx, measurePassPayload);

	ctx.payload = MEALLOC(ctx.allocator, measuredPayloadSize);
	// TODO: allow passing separate allocator for the payload data
	meChunker writePassPayload(meSerializationMode_Binary, meChunker::Pass::Write, ctx.allocator, ctx.payload, isPayloadFieldPredicate);
	auto serializedPayloadSize = SerializeChunkerPass(ctx, writePassPayload);
	if (serializedPayloadSize != measuredPayloadSize)
	{
	    LOG_ERROR(Serialize, "Serialized payload size did not match measured payload size. measured={}, serialized={}", measuredSize, serializedPayloadSize);
		MEFREE(ctx.allocator, ctx.payload.data);
		ctx.payload = {};
		return meSerializeResult::SER_FAILURE;
	}

	ctx.dest.size = measuredSize;
	ctx.payload.size = measuredPayloadSize;
	return meSerializeResult::SER_SUCCESS;
}

static bool DeserializeChunkedBlocking(SerializationContext& ctx)
{
    // BOOKMARK: deserialize the payload too
    // BOOKMARK: when serializing, we need a way for the text serialization to point to the payload files
    // BOOKMARK: should support N payload files somehow...
    // IDEA: instead of something complicated with N payload files and the metadata pointing to those files....
    // lets just constraint each asset to having a single payload file. Makes things a LOT simpler
    // In the engine I work on at work, a single asset can have metadata, multiple payloads, and multiple "shared child files"
    // this ends up being complicated...
    // but it supports stuff like having a "music" sound asset, where multiple sound payload files are attached to a single "sound" asset
    // and those payloads can be deduplicated.
    // but in reality, maybe the simpler design there is to have a single "music" asset that references multiple "music track" assets.
    // so the composition of multiple binary payloads sort of "rises" up a level, to the asset level as opposed to being percolated lower down the stack
    //
    //
    // plan
    // create a "payload ident" which is a hash of the payload content, and a byte range
    // serialize: write the payload content from tagged fields into a single separate payload binary file. the file name is the hash.
    // deserialize: metadata skips payload fields, read payload & register with payload hash registry,
    //              deserialize on payload skips metadata fields and would inherently patch any spans to have correct pointers to the newly allocated payload data
    // payloads automatically deduplicate since they're content-addressed. and payloads should be stored in memory in a dedicated registry that is also content-addressed.
    //  (and on-disk payloads should also deduplicate via filename hash too)
	const meTypeDescriptor& typeDesc = *ctx.typeDesc;
	meSerializeResult& outResult = *ctx.outResult;
	outResult.result = meSerializeResult::SER_FAILURE;
	ME_ASSERT(ctx.dest.size == typeDesc.size);

	meAllocator* chunkerAllocator = ctx.allocator ? ctx.allocator : GetTLScratch();
	meSerializedHeader header = {};
	bool typeHasSerializedHeader = TypeHasSerializedHeader(typeDesc);
	bool sourceCanContainHeader = ctx.mode == meSerializationMode_Text || SerializedBufferStartsWithBinaryHeader(ctx.source);
	bool sourceHasSerializedHeader = false;
	if (sourceCanContainHeader)
	{
		sourceHasSerializedHeader = TryReadSerializedHeaderField(ctx.mode, ctx.source, chunkerAllocator, header);
		if (sourceHasSerializedHeader && !ValidateSerializedHeader(header, typeDesc, outResult))
		{
			return false;
		}
	}
	if (typeHasSerializedHeader && !sourceHasSerializedHeader)
	{
		return false;
	}

	bool copiedParent = false;
	if (sourceHasSerializedHeader && header.parentAsset)
	{
		copiedParent = DeepCopyParentAssetIfNeeded(header, typeDesc, ctx);
		if (!copiedParent)
		{
			return false;
		}
	}
	if (!copiedParent && typeDesc.setToDefaultsFn)
	{
		typeDesc.ConstructDefault(ctx.dest.data);
	}

	auto isPayloadFieldPredicate = +[](meChunker* chunker, const meTypeDescriptorMember& member) -> bool
	{
		return member.field.isPayload;
	};
	auto isNotPayloadFieldPredicate = +[](meChunker* chunker, const meTypeDescriptorMember& member) -> bool
	{
		return !member.field.isPayload;
	};

	meChunker chunker(ctx.mode, meChunker::Pass::Read, chunkerAllocator, ctx.source, isNotPayloadFieldPredicate);
	bool ok = ChunkWithTypeDescriptor(typeDesc, chunker, ctx.dest.data, ctx.allocator, nullptr, &outResult, nullptr, copiedParent);
	ok &= chunker.IsReadMode();

	// now payload
	meChunker chunkerPayload(meSerializationMode_Binary, meChunker::Pass::Read, chunkerAllocator, ctx.payload, isPayloadFieldPredicate);
	ok &= ChunkWithTypeDescriptor(typeDesc, chunkerPayload, ctx.dest.data, ctx.allocator, nullptr, &outResult, nullptr, copiedParent);
	ok &= chunker.IsReadMode();


	// TODO: this is a bad place to hash i think, since it could include pointers n junk...
	outResult.serializedUniqueIdentifier = HashBytesL((u8*)ctx.source.data, ctx.source.size);
	if (ok)
	{
		outResult.result = meSerializeResult::SER_SUCCESS;
	}
	return ok;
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

static bool ChunkFloatArray(meChunker& chunker, float* values, u32 count)
{
	u32 arrayCount = count;
	if (!chunker.BeginFixedArray(arrayCount))
	{
		return false;
	}
	ME_ON_SCOPE_EXIT([&chunker]() { chunker.EndArray(); });
	if (arrayCount != count)
	{
		return false;
	}
	for (u32 i = 0; i < count; i++)
	{
		if (!chunker.Element(i))
		{
			return false;
		}
		ME_ON_SCOPE_EXIT([&chunker]() { chunker.EndElement(); });
		chunker.Do(values[i]);
	}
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
	else if (&td == &TD_VEC3)            { return ChunkFloatArray(chunker, (float*)data, 3); }
	else if (&td == &TD_QUAT)            { return ChunkFloatArray(chunker, (float*)data, 4); }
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
	Allocation tempFileContent = {};
    OSFileReference file;
    if (!meOSOpenFile(file, filepath, (OSFileFlags_OnlyIfExists | OSFileFlags_ScopedFile | OSFileFlags_ReadOnly))) // TODO: memmap the file instead
    {
        if (ctx.outResult) *ctx.outResult = meSerializeResult::SER_FAILURE;
        return;
    }
    tempFileContent = MEALLOC(GetTLScratch(), meOSGetFileSize(file));
    meOSReadFileContents(file, tempFileContent, tempFileContent.size);

	ctx.source = tempFileContent;
	DeserializeBlocking(ctx);
	// TODO: could/should be replaced with timestamp
	if (ctx.outResult)
	{
		ctx.outResult->serializedUniqueIdentifier = HashBytesL((u8*)tempFileContent.data, tempFileContent.size);
	}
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



bool DynArraySerializerToStringFn(
	const meTypeDescriptor& typeDescriptor,
	SerializationContext& ctx)
{
	const meTypeDescriptor* parentType = ctx.parentType;
	// DynArray is templated, and so requires the parent type to understand the template args, see comment in meTypeDescriptor struct
	ME_ASSERT(parentType);
	ME_ASSERT(ctx.chunker);
	return ChunkDynArray(typeDescriptor, *ctx.chunker, ctx.source.data, ctx.allocator, parentType, nullptr, ctx.rootContext);
}

bool DynArrayDeserializerFromStringFn(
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
