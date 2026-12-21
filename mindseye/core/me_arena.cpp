//#include "pch.h"
#include "me_arena.h"
#include "core/me_defines.h"
#include "core/me_log.h"
#include "core/me_string.h"
#include "core/me_memory.h"
#include "core/me_scope_exit.h"

ME_DEFINE_LOG_CATEGORY(Arena);

void ArenaTLScratch::meClear(bool deleteMemory)
{
	Arena::meClear(deleteMemory);
}

Allocation Arena::meAlloc(u64 size)
{
	return {ArenaAlloc(this, size), size};
}

void Arena::meFree(void* allocation)
{
	// TODO: check the allocation if it's the most recent one, if so, we can pop it
	#if defined(ME_ASSERTIONS_ENABLED)
	for (Arena* arena = this; arena; arena = arena->next)
	{
    	bool isValidAllocForThisArena = arena->backing_mem <= allocation && allocation <= (arena->backing_mem + arena->backing_mem_size);
    	if (isValidAllocForThisArena)
        {
            return;
        }
	}
	ME_ASSERT(false && "Allocation being freed does not belong to this arena");
	#endif
}

void Arena::meClear(bool deleteMemory)
{
	if (deleteMemory && backingAllocator && backing_mem)
	{
		MEFREE(backingAllocator, backing_mem);
		backing_mem_size = 0;
	}
	ArenaClear(this);
}

Arena::Arena(u64 size, const char* name, meAllocator* backingAllocator)
{
	*this = ArenaInit(size, name, backingAllocator);
}

Arena ArenaInit(
	size_t arenaSize,
	const char* name,
	meAllocator* backingAllocator)
{
    Arena a;
	ArenaInit(a, arenaSize, name, backingAllocator);
    return a;
}

void ArenaInit(
	Arena& a,
	size_t arenaSize,
	const char* name,
	meAllocator* backingAllocator)
{
	meAllocator* allocator = backingAllocator != nullptr ? backingAllocator : GetDefaultAllocator();
    a.backingAllocator = allocator;
    a.backing_mem = (unsigned char*)MEALLOC(allocator, arenaSize).data;
    a.backing_mem_size = arenaSize;
	#if ME_MEM_DEBUG
    ME_MEMCLEAR(a.backing_mem, a.backing_mem_size);
	#endif
    a.offset = 0;
    a.prev_offset = 0;
	a.name = StringFromCString(name);
}

void ArenaInitFromMemory(Arena& a, void* mem, size_t size, const char* name)
{
    a.backingAllocator = nullptr; // caller owns this memory
    a.backing_mem      = (unsigned char*)mem;
    a.backing_mem_size = size;
    a.offset           = 0;
    a.prev_offset      = 0;
    a.name             = name ? StringFromCString(name) : STRING_LIT("Arena");
}

const char* ArenaGetName(Arena* arena)
{
    const char* possible_string = (const char*)arena->backing_mem;
    if (possible_string)
    {
        for (int i = 0; i < ARENA_MAX_NAME_LEN; i++) {
            if (possible_string[i] == '\0') {
                return possible_string;
            }
        }
    }
    return "UNNAMED_ARENA";
}

void* ArenaAlloc(Arena* arena, size_t alloc_size)
{
    // BOOKMARK: TODO: Make threadsafe
    if (!arena)
    {
        return nullptr;
    }
    size_t& offset = arena->offset;
    bool is_out_of_mem = alloc_size > ArenaGetFreeSpace(arena);
    if (is_out_of_mem)
    {
        if (arena->backingAllocator)
        {
            // arenas are chained by default. Running out of mem in one will allocate from the "next" one and it will grow each time by the same capacity
            // ideally, you'd clean up your arena at some point which will free the linked overflow arenas
            if (!arena->next)
            {
                //LOG_DEBUG(Arena, "Out of memory in arena {}, growing it automatically\n", ArenaGetName(arena));
                Arena* newArena = MENEW(GetDefaultAllocator(), Arena);
                size_t capacity = MEMAX(arena->backing_mem_size, alloc_size);
                // NOTE: overflow arenas are meant to be temporary, and are cleaned up when we call ArenaClear
                // this means it's possible to leak memory when we free an overflow arena in this sort of situaiton
                // parent Arena(100), then allocate 10 into a child arena. parent offset = 10. overflow the child. then arenaclear the child.
                // now child calls meFree on the parent arena, which is a no-op, meaning the parent Arena's offset is never bumped back, so it "leaks" that memory.
                // this is expected though - it's the behavior of this Arena implementation. One way to help this is to pop the most recent allocation if the pointer passed
                // to meFree is the most recent one, but we could still leak if there was an allocation in between. Generally, i dont feel like this is something we should solve.
                // arena is mostly for temp scratch stuff or per-frame scratch, where this is a non issue since its cleared frequently.
                ArenaInit(*newArena, capacity, "Overflow Arena", arena->backingAllocator);
                arena->next = newArena;
            }
            return ArenaAlloc(arena->next, alloc_size);
        }
        LOG_FATAL(Arena, "Out of memory in arena {}\n", ArenaGetName(arena));
        ME_ASSERT(false);
        return nullptr;
    }
    // TODO: enforce alignment
    void* new_alloc = arena->backing_mem + offset;
    arena->prev_offset = offset;
    offset += alloc_size;
	#if ME_MEM_DEBUG
	ME_MEMCLEAR(new_alloc, alloc_size);
	#endif
    return new_alloc;
}

void ArenaClear(Arena* arena)
{
    if (arena->next)
    {
        // linked overflow arenas get fulled deallocated
        ArenaFreeAll(arena->next);
        MEFREE(GetDefaultAllocator(), arena->next);
    }
    arena->offset = 0;
    arena->prev_offset = 0;
	#if ME_MEM_DEBUG
    ME_MEMCLEAR(arena->backing_mem, arena->backing_mem_size);
	#endif
}


void ArenaFreeAll(Arena* arena)
{
    ArenaClear(arena);
    arena->backing_mem_size = 0;
    if (arena->backingAllocator)
    {
        MEFREE(arena->backingAllocator, arena->backing_mem);
    }
	#if ME_MEM_DEBUG
    ME_MEMCLEAR(arena->backing_mem, arena->backing_mem_size);
	#endif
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
    ME_ASSERT(arena.offset == 0);
    void* reused = ArenaAlloc(&arena, 64);
    ME_ASSERT(reused == first);
}
