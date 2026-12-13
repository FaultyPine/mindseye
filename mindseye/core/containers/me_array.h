#pragma once

#include "core/me_defines.h"
#include "core/containers/me_span.h"

template <typename T, u32 N>
struct meArray
{
    meArray()
    {
        size = N;
    }
	const T& operator[](u32 idx) const
	{
		ME_ASSERT(idx < N);
		return data[idx];
	}

	T& operator[](u32 idx)
	{
		ME_ASSERT(idx < N);
		return data[idx];
	}

	operator meSpan()
	{
	    return meSpan(&data[0], size * sizeof(T));
	}

	u32 size;
	T data[N];
};
