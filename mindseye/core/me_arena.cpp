//#include "pch.h"
#include "me_arena.h"
#include "core/me_defines.h"
#include "core/me_log.h"
#include "core/me_string.h"
#include "core/me_memory.h"
#include "core/me_scope_exit.h"

ME_DEFINE_LOG_CATEGORY(Arena);

ArenaTLScratch::~ArenaTLScratch()
{
    if (backingAllocator)
    {
        ArenaFreeAll(this);
    }
}

Allocation Arena::meAlloc(u64 size)
{
	void* data = ArenaAlloc(this, size);
    return {data, data ? size : 0};
}

void Arena::meFree(void* allocation)
{
#if defined(ME_ASSERTIONS_ENABLED)
    ArenaChunk* chunk = &first;
    while (chunk)
    {
        char* start = chunk->memory.data;
        if (allocation >= start && allocation < start + chunk->offset)
        {
            return;
        }
        chunk = chunk == &first ? overflow : chunk->previous;
    }
    ME_ASSERT(false && "Allocation being freed does not belong to this arena");
#endif
}

void Arena::meClear(bool deleteMemory)
{
	if (deleteMemory)
    {
        ArenaFreeAll(this);
        return;
    }
    ArenaClear(this);
}

Arena::Arena(u64 size, const char* name, meAllocator* backingAllocator)
    : meAllocator(name ? StringFromCString(name) : STRING_LIT("Arena")),
      backingAllocator(backingAllocator), pendingCapacity(size)
{
}

Arena ArenaInit(
	size_t arenaSize,
	const char* name,
	meAllocator* backingAllocator)
{
    return Arena(arenaSize, name, backingAllocator);
}

void ArenaInit(
	Arena& a,
	size_t arenaSize,
	const char* name,
	meAllocator* backingAllocator)
{
    a = Arena(arenaSize, name, backingAllocator);
}

void ArenaInitFromMemory(Arena& a, void* mem, size_t size, const char* name)
{
    a = Arena(size, name);
    a.pendingCapacity = 0;
    a.first.memory = {mem, size};
}

const char* ArenaGetName(Arena* arena)
{
    return arena->name.data;
}

void* ArenaAlloc(Arena* arena, size_t size)
{
    if (!arena)
    {
        return nullptr;
    }

    if (arena->pendingCapacity)
    {
        meAllocator* allocator = arena->backingAllocator;
        if (!allocator)
        {
            allocator = GetDefaultAllocator();
        }
        u64 capacity = MEMAX(arena->pendingCapacity, size);
        Allocation memory = allocator->meAlloc(capacity);
        if (!memory.data)
        {
            return nullptr;
        }
        arena->first.memory = memory;
        arena->backingAllocator = allocator;
        arena->pendingCapacity = 0;
    }

    ArenaChunk* chunk = arena->overflow ? arena->overflow : &arena->first;
    size_t alignment = alignof(ArenaChunk);
    // round up to nearest multiple of alignment
    size_t offset = (chunk->offset + alignment - 1) & ~(alignment - 1);
    // will this allocation overflow us?
    if (offset > chunk->memory.size || size > chunk->memory.size - offset)
    {
        if (!arena->backingAllocator)
        {
            return nullptr;
        }

        // Store the header and payload together
        // grow by whichever is biggest: first arena chunk size, or requested allocation size
        // (maybe we should *2 the arena chunk size for each overflow?)
        size_t capacity = MEMAX(arena->first.memory.size, size);
        if (capacity > SIZE_MAX - sizeof(ArenaChunk))
        {
            return nullptr;
        }
        Allocation block = arena->backingAllocator->meAlloc(sizeof(ArenaChunk) + capacity);
        if (!block.data)
        {
            return nullptr;
        }

        ArenaChunk* next = new (block.data) ArenaChunk();
        next->memory = {next + 1, capacity};
        next->previous = arena->overflow;
        arena->overflow = next;
        chunk = next;
        offset = 0;
    }

    chunk->offset = offset + size;
    return chunk->memory.data + offset;
}

void ArenaClear(Arena* arena)
{
    ArenaChunk* chunk = arena->overflow;
    while (chunk)
    {
        ArenaChunk* previous = chunk->previous;
        arena->backingAllocator->meFree(chunk);
        chunk = previous;
    }
    arena->overflow = nullptr;
    arena->first.offset = 0;
}

void ArenaFreeAll(Arena* arena)
{
    ArenaClear(arena);
    if (arena->backingAllocator && arena->first.memory.data)
    {
        arena->backingAllocator->meFree(arena->first.memory.data);
    }
    *arena = Arena();
}

void TestArenaOverflow()
{
    struct CountingAllocator : meAllocator
    {
        int live = 0;

        Allocation meAlloc(u64 size) override
        {
            Allocation memory = GetDefaultAllocator()->meAlloc(size);
            if (memory.data)
            {
                ++live;
            }
            return memory;
        }

        void meFree(void* memory) override
        {
            GetDefaultAllocator()->meFree(memory);
            --live;
        }
    };

    CountingAllocator allocator;
    Arena arena = ArenaInit(64, "Overflow Test", &allocator);
    ME_ASSERT(allocator.live == 0);
    ME_ASSERT(ArenaGetFreeSpace(&arena) == 64);
    ME_ON_SCOPE_EXIT([&]()
    {
        ArenaFreeAll(&arena);
        ME_ASSERT(allocator.live == 0);
    });

    u8* first = (u8*)ArenaAlloc(&arena, 64);
    ME_MEMCPY(first, "Overflow Test", sizeof("Overflow Test"));
    first[63] = 42;
    ME_ASSERT(allocator.live == 1);

    u8* second = (u8*)ArenaAlloc(&arena, 32);
    ME_ASSERT(second);
    if (!second)
    {
        return;
    }
    second[0] = 123;
    ME_ASSERT(allocator.live > 1);

    u8* oversized = (u8*)ArenaAlloc(&arena, 1024);
    ME_ASSERT(oversized);
    if (!oversized)
    {
        return;
    }
    oversized[0] = 7;
    oversized[1023] = 9;
    ME_ASSERT(first[63] == 42);
    ME_ASSERT(second[0] == 123);

    ArenaClear(&arena);
    ME_ASSERT(allocator.live == 1);
    ME_ASSERT(arena.first.offset == 0);
    void* reused = ArenaAlloc(&arena, 64);
    ME_ASSERT(reused == first);
}
