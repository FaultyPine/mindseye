#pragma once

#include "asset/me_asset.h"

struct meSerializeResult
{
	enum ResultType
	{
		SER_FAILURE,
		SER_VERSION_MISMATCH,
		SER_SUCCESS,
	};
	ResultType result = SER_FAILURE;
	// The MAID of the asset currently being deserialized.
	// Zeroed / meaningless for Serialize* calls and deserializations with no owner.
	MAID ownerMaid = {};

	meSerializeResult() = default;
	meSerializeResult(ResultType type) : result(type)
	{}
	operator ResultType() const { return result; }
	operator bool() const { return result == SER_SUCCESS; }
};

meSerializeResult::ResultType meSerializeTryReadHeader(
	meSpan serializedBuffer,
	const meTypeDescriptor& typeDesc,
	meAllocator* allocator,
	meSerializedHeader& header);

meSerializeResult SerializeBlocking(SerializationContext& ctx);

bool SerializeToFileBlocking(StringView path, meSpan source, meTypeDescriptor* type);

// deserialization funcs expect a constructed destination object
void DeserializeBlocking(SerializationContext& ctx);

void DeserializeFromFileBlocking(
	StringView file,
	SerializationContext& ctx);

using FieldPredicate = bool (*)(const meTypeDescriptorMember&);

bool ChunkWithTypeDescriptor(
	const meTypeDescriptor& td,
	meChunker& chunker,
	void* data,
	meAllocator* allocator,
	const meTypeDescriptor* parentType,
	meSerializeResult* outResult,
	const SerializationContext* rootContext = nullptr,
	FieldPredicate predicate = nullptr);
