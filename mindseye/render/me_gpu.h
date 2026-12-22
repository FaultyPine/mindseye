#pragma once

#include "core/containers/me_span.h"

struct MEREFLECT(type) meGPUBuffer
{
    MEREFLECT(exclude)
	u32 bufferHandle = U32_INVALID_ID;
	MEREFLECT(payload)
    meSpanShared cpuData = {};

	bool IsValid() const { return bufferHandle != U32_INVALID_ID && cpuData; }
};

#ifndef ME_REFLECTING
#include "generatedtypes/me_gpu.generated.h"
#endif
