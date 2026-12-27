#pragma once

#include "core/me_memory.h"
#include <type_traits>

MEAPI void LogHybridArrayError(const char* message);

template<typename T>
static void ResetHybridArrayElements(T* elements, u32 count)
{
    if constexpr (!std::is_trivially_destructible_v<T>)
    {
        for (u32 i = 0; i < count; ++i)
        {
            elements[i].~T();
            new (elements + i) T{};
        }
    }
}

constexpr u32 FIXEDGROWABLE_GROWTH_FACTOR = 2;
template <typename T, u32 fixedSize>
static bool CheckArrayResize(HybridArray<T, fixedSize>& array)
{
    ME_ASSERT(array.internalSize <= array.capacity);
    meAllocator* allocator = array.allocator;
    if (array.internalSize >= array.capacity)
    {
        if (!allocator)
        {
            // if we tried to resize without an allocator, that's no good
            LogHybridArrayError("Tried to resize HybridArray with no allocator assigned!");
            return false;
        }
        u32 prevCapacity = array.capacity;
        array.capacity = array.internalSize * FIXEDGROWABLE_GROWTH_FACTOR;
        // moving old buffer (could be our fixed mem or a dyn alloc) to a new allocation
        //T* prevAlloc = array.elements == &array.fixedMem[0] ? nullptr : array.elements;
        T* prevElements = array.elements;
        array.elements = (T*)allocator->meAlloc(sizeof(T) * array.capacity);
        for (u32 i = 0; i < array.capacity; ++i)
            new (array.elements + i) T{};
        for (u32 i = 0; i < array.internalSize; ++i)
            array.elements[i] = prevElements[i];
        if (prevElements != &array.fixedMem[0])
        {
            for (u32 i = 0; i < prevCapacity; ++i)
                prevElements[i].~T();
            allocator->meFree(prevElements);
        }
        else
        {
            ResetHybridArrayElements(prevElements, prevCapacity);
        }
        // move elements from prev buffer to new one
        // notably... this will invalidate pointers to these elements. use indices or blocklist if that matters
    }
    return true;
}

template <typename T, u32 fixedSize>
HybridArray<T, fixedSize>::HybridArray(meAllocator* inAllocator)
{
    elements = &fixedMem[0];
    capacity = fixedSize;
    internalSize = 0;
    allocator = inAllocator ? inAllocator : GetDefaultAllocator();
}

template <typename T, u32 fixedSize>
HybridArray<T, fixedSize>::~HybridArray()
{
    if (!IsUsingInPlaceMemory())
    {
        for (u32 i = 0; i < capacity; ++i)
            elements[i].~T();
        allocator->meFree(elements);
    }
}

template <typename T, u32 fixedSize>
void HybridArray<T, fixedSize>::push_back(const T& element)
{
    if (!CheckArrayResize(*this))
    {
        return;
    }
    u32 idx = internalSize;
    internalSize++;
    at(idx) = element;
}

template <typename T, u32 fixedSize>
void HybridArray<T, fixedSize>::insert(const T& element, u32 index)
{
    if (!CheckArrayResize(*this))
    {
        return;
    }
    if (index >= internalSize)
    {
        LogHybridArrayError("Attempted to insert into HybridArray at invalid index");
        return;
    }
    u64 prevSize = internalSize++;
    if (index == prevSize)
    {
        at(prevSize) = element;
    }
    else
    {
        for (u32 i = prevSize; i > index; --i)
            at(i) = at(i - 1);
        at(index) = element;
    }
}

template <typename T, u32 fixedSize>
T HybridArray<T, fixedSize>::erase_and_fill(u32 index)
{
    if (index >= internalSize)
    {
        LogHybridArrayError("attempted to erase invalid index");
        return {};
    }
    T tmp = at(index); // copy
    // swap element to erase with last element
    at(index) = at(internalSize-1);
    internalSize--;
    return tmp;
}

template <typename T, u32 fixedSize>
T HybridArray<T, fixedSize>::erase(u32 index)
{
    if (index >= internalSize)
    {
        LogHybridArrayError("attempted to erase invalid index");
        return {};
    }
    T tmp = at(index); // copy
    // move everything from the right of this index to the left
    for (u32 i = index; i + 1 < internalSize; ++i)
        at(i) = at(i + 1);
    internalSize--;
    return tmp;
}

template <typename T, u32 fixedSize>
T HybridArray<T, fixedSize>::pop()
{
    ME_ASSERT(internalSize > 0 && "Cannot pop from empty array");
    T value = at(internalSize - 1);
    --internalSize;
    return value;
}

template <typename T, u32 fixedSize>
T& HybridArray<T, fixedSize>::at(u32 index)
{
    ME_ASSERT(index < internalSize);
    return elements[index];
}
template <typename T, u32 fixedSize>
const T& HybridArray<T, fixedSize>::at(u32 index) const
{
    ME_ASSERT(index < internalSize);
    return elements[index];
}

template <typename T, u32 fixedSize>
u32 HybridArray<T, fixedSize>::size() const
{
    return internalSize;
}

template <typename T, u32 fixedSize>
void HybridArray<T, fixedSize>::clear()
{
    ResetHybridArrayElements(elements, internalSize);
    internalSize = 0;
}
