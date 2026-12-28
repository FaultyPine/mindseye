#include "core/me_defines.h"
#include "core/me_log.h"
#include "core/me_app.h"
#include "core/me_arena.h"
#include "me_memory.h"
#include "platform/me_os.h"
#include "external/mimalloc/include/mimalloc.h"

ME_DEFINE_LOG_CATEGORY(Memory);

ScopedAllocation::ScopedAllocation(u64 size, meAllocator* allocator) : Allocation(MEALLOC(allocator, size))
{
    this->allocator = allocator;
}

ScopedAllocation::~ScopedAllocation()
{
    MEFREE(allocator, data);
}

#define HEAP_SIZE GIGABYTES_BYTES(16)
#define HEAP_METADATA_SIZE MEGABYTES_BYTES(256)

struct meMimallocAllocator : meAllocator
{
    mi_heap_t* heap;

    void meFree(void* ptr) override
    {
        mi_free(ptr);
    }

    meMimallocAllocator() : meAllocator(STRING_LIT("mimalloc"))
    {
        u64 total = HEAP_SIZE + HEAP_METADATA_SIZE;
        u64 alignment = mi_arena_min_alignment();
        char* base = (char*)meOSReserveVirtualMemory(total + alignment);

        // mimalloc 3 allocates heap and thread metadata from its main heap, so allocate enough space for all of it
        u64 address = (u64)base;
        char* storage = (char*)((address + alignment - 1) & ~(alignment - 1));
        char* metadata = storage + HEAP_SIZE;
        mi_option_enable(mi_option_disallow_os_alloc);
        mi_option_enable(mi_option_purge_decommits);
        mi_option_set(mi_option_arena_max_object_size, HEAP_SIZE / 1024); // KiB
        mi_manage_os_memory_ex(metadata, HEAP_METADATA_SIZE, false, false, true, -1, false, nullptr);
        mi_arena_id_t id;
        mi_manage_os_memory_ex(storage, HEAP_SIZE, false, false, true, -1, true, &id);
        heap = mi_heap_new_in_arena(id);
    }

    Allocation meAlloc(u64 size) override
    {
        void* data = mi_heap_malloc(heap, size);
        return Allocation(data, data ? size : 0);
    }

    Allocation meRealloc(const Allocation& allocation, u64 newSize) override
    {
        if (newSize == 0)
        {
            meFree(allocation.data);
            return {};
        }
        void* data = mi_heap_realloc(heap, allocation.data, newSize);
        return Allocation(data, data ? newSize : 0);
    }

};

static meMimallocAllocator* GetDefaultHeap()
{
    static meMimallocAllocator allocator;
    return &allocator;
}

meAllocator* GetDefaultAllocator()
{
    return GetDefaultHeap();
}

void* meDefaultReallocAligned(void* ptr, u64 size, u64 alignment)
{
    meMimallocAllocator* allocator = GetDefaultHeap();
    if (size == 0)
    {
        allocator->meFree(ptr);
        return nullptr;
    }
    if (alignment == 0)
    {
        return mi_heap_realloc(allocator->heap, ptr, size);
    }
    return mi_heap_realloc_aligned(allocator->heap, ptr, size, alignment);
}

thread_local ArenaTLScratch scratchWork;

// NOTE: use with caution
// lifetime of allocations here is high-level concept in that
// it isn't controlled by allocat-er/allocatee, but by the engine main loop
// TODO: implement scratch allocator "locking" I.E. someone wants to do some threadlocal scratch work across time, they can hold a lock which prevents that scratch allocator from freeing itself, then maybe have it get freed every X seconds or something
// OR ^ don't use a thread_local. Use an array of arenas indexed by thread id/idx. Then each thread is responsible for having a "Sync point" every so often that clears it's scratch arena
MEAPI meAllocator* GetTLScratch()
{
	if (!scratchWork.backingAllocator)
	{
		ArenaInit(scratchWork, KILOBYTES_BYTES(256), "Threadlocal Scratch", GetDefaultAllocator());
	}
	return &scratchWork;
}


meOwningSpan ReallocateBuffer(
	meAllocator* allocator,
	void* existingBuffer,
	u64 existingBufferSize)
{
	void* newBuffer = MEALLOC(allocator, existingBufferSize);
	ME_MEMCPY(newBuffer, existingBuffer, existingBufferSize);
	return { newBuffer, existingBufferSize };
}

bool BufferCopy(meSpan dst, meSpan src)
{
	if (src.size > dst.size)
    {
        LOG_ERROR(Memory, "Source buffer smaller than dst buffer!");
        return false;
    }
    // source length will always be less than or equal to dst len
    ME_MEMCPY((void*)dst.data, src.data, src.size);
    return true;
}

#ifndef ME_CORE_ONLY

void InitializeAllocatorSystem(EngineContext* engine)
{
    u64 chunkSize = MEGABYTES_BYTES(1);
    ArenaInit(engine->engineArena, chunkSize, "Engine");
    ArenaInit(engine->engineFrameAllocator, chunkSize, "Engine Frame");
    ArenaInit(engine->engineSceneAllocator, chunkSize, "Engine Scene");
    ArenaInit(engine->gameArena, chunkSize, "Game");
}

#endif
