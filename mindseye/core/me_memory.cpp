#include "core/me_defines.h"
#include "core/me_log.h"
#include "core/me_app.h"
#include "core/me_arena.h"
#include "me_memory.h"
#include "core/containers/me_stack.h"
#include "core/me_core.h"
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

Allocation meSystemAllocator::meAlloc(u64 size)
{
	Allocation reservation = Allocation(meOSReserveVirtualMemory(size), size);
	meOSCommitVirtualMemory(reservation.data, reservation.size);
	return reservation;
}

Allocation meSystemAllocator::meReserve(u64 size)
{
    return Allocation(meOSReserveVirtualMemory(size), size);
}

void meSystemAllocator::meFree(void* allocation)
{
    meOSFreeVirtualMemory(allocation);
}

void meSystemAllocator::meClear(bool deleteMemory)
{
    // noop, can't really "clear" the system allocations
    UNIMPLEMENTED();
}

meAllocator* GetSystemAllocator()
{
    static meSystemAllocator system = meSystemAllocator();
    return &system;
}

struct meMimallocAllocator : meAllocator
{
    meMimallocAllocator() : meAllocator(STRING_LIT("mimalloc")) {}

    Allocation meAlloc(u64 size) override
    {
        void* data = mi_malloc(size);
        return Allocation(data, data ? size : 0);
    }

    Allocation meRealloc(const Allocation& allocation, u64 newSize) override
    {
        if (newSize == 0)
        {
            mi_free(allocation.data);
            return {};
        }
        void* data = mi_realloc(allocation.data, newSize);
        return Allocation(data, data ? newSize : 0);
    }

    void meFree(void* allocation) override
    {
        mi_free(allocation);
    }
};

meAllocator* GetDefaultAllocator()
{
    static meMimallocAllocator allocator;
    return &allocator;
}

// TODO: for some reason this isn't being initialized right
// i'm passing it by ref into ArenaInit but the actual scratchWork isn't being updated???
// idk what's going on.
thread_local ArenaTLScratch scratchWork; // individual systems are in charge of handling their own allocations here.

// NOTE: use with caution
// lifetime of allocations here is high-level concept in that
// it isn't controlled by allocat-er/allocatee, but by the engine main loop
// TODO: implement scratch allocator "locking" I.E. someone wants to do some threadlocal scratch work across time, they can hold a lock which prevents that scratch allocator from freeing itself, then maybe have it get freed every X seconds or something
// OR ^ don't use a thread_local. Use an array of arenas indexed by thread id/idx. Then each thread is responsible for having a "Sync point" every so often that clears it's scratch arena
MEAPI meAllocator* GetTLScratch()
{
	if (!scratchWork.backing_mem)
	{
		new(&scratchWork) ArenaTLScratch();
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

#define ROOT_ARENA_SIZE              GIGABYTES_BYTES(2)
#define ENGINE_ARENA_SIZE            MEGABYTES_BYTES(1024)
#define ENGINE_FRAME_ARENA_SIZE      MEGABYTES_BYTES(64)
#define ENGINE_SCENE_ARENA_SIZE      MEGABYTES_BYTES(128)
#define GAME_ARENA_SIZE              MEGABYTES_BYTES(512)

void InitializeAllocatorSystem(EngineContext* engine)
{
    // One large write-watch-tracked virtual allocation (reserved + committed).
    // Dirty pages can be queried each frame for the rewind/delta-savestate system.
    void* mem = meOSAllocWriteTracked(ROOT_ARENA_SIZE);
    ME_ASSERT(mem);
    ArenaInitFromMemory(engine->rootArena, mem, ROOT_ARENA_SIZE, "Root");

    ArenaInit(engine->engineArena,          ENGINE_ARENA_SIZE,       "Engine",       &engine->rootArena);
    ArenaInit(engine->engineFrameAllocator, ENGINE_FRAME_ARENA_SIZE, "Engine Frame", &engine->rootArena);
    ArenaInit(engine->engineSceneAllocator, ENGINE_SCENE_ARENA_SIZE, "Engine Scene", &engine->rootArena);
    ArenaInit(engine->gameArena,            GAME_ARENA_SIZE,         "Game",         &engine->rootArena);
}

#endif
