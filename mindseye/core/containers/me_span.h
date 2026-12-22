#pragma once

#include "mindseye/core/me_defines.h"
#include "core/me_ptrs.h"

#define SPAN_FROM(var) meSpan(&var, sizeof(var))
#define SPAN_FROM_TYPED(var) meSpanTyped<decltype(var)>(&var, sizeof(var))

#define SPAN_FROM_SINGLE(var) meSpan(&var, 1)
#define SPAN_FROM_TYPED_SINGLE(var) meSpanTyped<decltype(var)>(&var, 1)

struct MEREFLECT(type, Serializer=sizedBufferSerializer, Deserializer=sizedBufferDeserializer, Equals=sizedBufferEquals, Destroy=sizedBufferDestroy, DeepCopy=sizedBufferDeepCopy)
meSpan
{
    char* data;
    u64 size;

    meSpan() : data(0), size(0) {}
    template<typename T>
    meSpan(T* data, u64 size) : data((char*)data), size(size) {}
	template<typename T, unsigned int N>
	meSpan(T (&arr)[N]) : data((char*)arr), size(N) {}
    meSpan Subspan(u64 offset)
    {
        ME_ASSERT(size >= offset);
        return meSpan(((u8*)data)+offset, size - offset);
    }
	meSpan Subspan(u64 offset, u64 len)
    {
        ME_ASSERT(size >= offset);
		ME_ASSERT(size - offset >= len);
        return meSpan(((u8*)data)+offset, len);
    }

    template<typename T>
    operator const T*() const
    {
        return (const T*)data;
    }
    template<typename T>
    operator T*()
    {
        return (T*)data;
    }
	operator bool() const
	{
		return data && size;
	}

	bool isValid() const { return data != nullptr && size > 0; }
};

// for extra markup
typedef meSpan meOwningSpan;
typedef meSpan meNoOwnSpan;

template <typename T>
struct meSpanTyped : public meSpan
{
	using meSpan::meSpan;
    T& operator[](size_t idx)
	{
		ME_ASSERT(idx < size);
		return ((T*)data)[idx];
	}
	const T& operator[](size_t idx) const
	{
		ME_ASSERT(idx < size);
		return ((T*)data)[idx];
	}
    operator T*() { return (T*)data; }
};

// a null owner indicates borrowed/non-owning memory
struct MEREFLECT(type, Deserializer=spanSharedDeserializer, Destroy=spanSharedDestroy, DeepCopy=spanSharedDeepCopy)
meSpanShared : public meSpan
{
    MEREFLECT(exclude)
    meSharedPtr<void> owner;

    meSpanShared() = default;
    meSpanShared(meSpan bytes, meSharedPtr<void> backing = {})
        : meSpan(bytes), owner(backing) {}

    meSpanShared Subspan(u64 offset, u64 len)
    {
        return { meSpan::Subspan(offset, len), owner };
    }

    meSpanShared Subspan(u64 offset)
    {
        return { meSpan::Subspan(offset), owner };
    }
};
